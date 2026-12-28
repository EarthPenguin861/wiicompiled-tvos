#include "gx_worker.h"

#include "perf_stats.h"
#include "platform/apple_target.h"
#include "runtime_config.h"
#include "runtime_log.h"
#include "thread_priority.h"

#include <dolphin/gx/GXAurora.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif
#if defined(__APPLE__)
#include <pthread.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

void GxWorkerReplayFifoWrite(uint32_t value, uint32_t sizeBytes);
void GxWorkerReplayFifoBurst(const uint8_t* data, uint32_t sizeBytes);

namespace GxWorker {
namespace detail {
std::atomic<bool> g_active{false};
constinit thread_local bool t_onWorker = false;
constinit thread_local int t_inlineDepth = 0;
bool g_fifoPending = false;
} // namespace detail

namespace {
struct Header {
    void (*run)(void* payload);
    uint32_t size;
    uint32_t reserved;
};
constexpr size_t kHeaderSize = 16;
static_assert(sizeof(Header) == kHeaderSize);

constexpr size_t kCapacity = size_t{8} << 20;
// How long the worker keeps polling before it sleeps; recording arrives in bursts and each wake-up
// costs the game thread a lock and notify.
constexpr auto kIdleSpin = std::chrono::microseconds{50};
constexpr size_t kFifoFlushBytes = 8 * 1024;
constexpr uint8_t kFifoBurstTag = 0xB0;

// The producer's position, each thread's published position and the wait flags sit on separate cache
// lines: next to each other, every record made the two cores trade the line the other one was
// working from. (Upstream WiiCompiled #462, patchzyy.)
constexpr size_t kCacheLine = 64;

alignas(kCacheLine) uint8_t* g_ring = nullptr;
struct alignas(kCacheLine) Producer {  // game thread only
    uint64_t write = 0;
    // The last write position handed to the worker. Publishing every record kept the head cache line
    // bouncing between the game thread and the polling worker.
    uint64_t published = 0;
    // Copy of a tail already observed; avoids reading the worker-written line per record.
    uint64_t tailSeen = 0;
    // How much new work is batched before it is handed to the worker. Set once in Start();
    // MKW_GX_PUBLISH_BYTES=<256..65536> overrides it for benchmarking (fewer hand-offs vs fresher work).
    uint64_t publishBytes = 2048;
};
Producer g_producer;
alignas(kCacheLine) std::atomic<uint64_t> g_head{0};
alignas(kCacheLine) std::atomic<uint64_t> g_tail{0};
alignas(kCacheLine) std::atomic<bool> g_consumerWaiting{false};
// The tail the game thread is blocked waiting for, kNotWaiting while it is not blocked. The worker
// wakes it once that tail is reached. Waking it after every record instead made both threads
// spend most of a Sync in the kernel (MKW_GX_WAKE_EACH=1 restores that, for benchmarking).
constexpr uint64_t kNotWaiting = ~uint64_t{0};
std::atomic<uint64_t> g_waitTarget{kNotWaiting};
bool g_wakeEachRecord = false;
std::mutex g_headMutex;
std::condition_variable g_headCv;
std::mutex g_tailMutex;
std::condition_variable g_tailCv;
void (*g_waitCallback)() = nullptr;
void (*g_inlineListener)(void* caller) noexcept = nullptr;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_abandon{false};
std::atomic<bool> g_exited{false};
std::thread* g_thread = nullptr;
std::vector<uint8_t> g_fifoBytes;

constexpr size_t AlignUp(size_t value) { return (value + detail::kAlign - 1) & ~(detail::kAlign - 1); }

inline void CpuRelax() {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#endif
}

// libc++ on Windows truncates sub-millisecond condvar timeouts to zero (a spin), so the bounded
// wait goes straight to the OS there.
void WaitTailBriefly(std::unique_lock<std::mutex>& lock) {
#if defined(_WIN32) && defined(_LIBCPP_VERSION)
    SleepConditionVariableSRW(reinterpret_cast<PCONDITION_VARIABLE>(g_tailCv.native_handle()),
                              reinterpret_cast<PSRWLOCK>(lock.mutex()->native_handle()), 1, 0);
#else
    g_tailCv.wait_for(lock, std::chrono::milliseconds{1});
#endif
}

void Publish() {
    if (g_producer.published == g_producer.write) {
        return;
    }
    g_producer.published = g_producer.write;
    g_head.store(g_producer.write, std::memory_order_seq_cst);
    if (g_consumerWaiting.load(std::memory_order_seq_cst)) {
        std::lock_guard lock{g_headMutex};
        g_headCv.notify_one();
    }
}

void WaitForTail(uint64_t minTail, bool service, PerfStats::Wait kind) {
    if (g_tail.load(std::memory_order_acquire) >= minTail) {
        return;
    }
    Publish();
    {
        PerfStats::WaitScope wait{kind};
        for (int spin = 0; spin < 256 && g_tail.load(std::memory_order_acquire) < minTail; ++spin) {
            CpuRelax();
        }
    }
    while (g_tail.load(std::memory_order_acquire) < minTail) {
        {
            PerfStats::WaitScope wait{kind};
            std::unique_lock lock{g_tailMutex};
            g_waitTarget.store(g_wakeEachRecord ? 0 : minTail, std::memory_order_seq_cst);
            if (g_tail.load(std::memory_order_seq_cst) < minTail) {
                WaitTailBriefly(lock);
            }
            g_waitTarget.store(kNotWaiting, std::memory_order_relaxed);
        }
        if (service && g_waitCallback != nullptr && g_tail.load(std::memory_order_acquire) < minTail) {
            g_waitCallback();
        }
    }
}

void WaitForSpace(size_t bytes) {
    if (g_producer.write + bytes > kCapacity) {
        const uint64_t minTail = g_producer.write + bytes - kCapacity;
        if (g_producer.tailSeen >= minTail) {
            return;
        }
        g_producer.tailSeen = g_tail.load(std::memory_order_acquire);
        if (g_producer.tailSeen < minTail) {
            WaitForTail(minTail, false, PerfStats::Wait::GxRingFull);
        }
    }
}

void ReplayFifo(void* payload) {
    uint32_t size = 0;
    std::memcpy(&size, payload, sizeof(size));
    const uint8_t* data = static_cast<const uint8_t*>(payload) + sizeof(size);
    const uint8_t* end = data + size;
    while (data < end) {
        const uint8_t tag = *data++;
        if (tag == kFifoBurstTag) {
            uint32_t length = 0;
            std::memcpy(&length, data, sizeof(length));
            data += sizeof(length);
            try {
                GxWorkerReplayFifoBurst(data, length);
            } catch (...) {
                RT_LOGF(RT_TAG_GX, "GX worker FIFO burst failed\n");
            }
            data += length;
        } else {
            uint32_t value = 0;
            std::memcpy(&value, data, sizeof(value));
            data += sizeof(value);
            try {
                GxWorkerReplayFifoWrite(value, tag);
            } catch (...) {
                RT_LOGF(RT_TAG_GX, "GX worker FIFO write failed\n");
            }
        }
    }
}

void WorkerMain() {
    detail::t_onWorker = true;
    struct SignalExit {
        ~SignalExit() {
            std::lock_guard lock{g_tailMutex};
            g_exited.store(true, std::memory_order_release);
            g_tailCv.notify_all();
        }
    } signalExit;
    AuroraSetGxProducerThread();
#if defined(_WIN32)
    SetThreadDescription(GetCurrentThread(), L"GX worker");
#elif defined(__APPLE__)
    pthread_setname_np("GX worker");
    // A std::thread starts in the default QoS class, below the game thread and Aurora's FIFO
    // processor and render worker (user-initiated). On a 2-core Apple TV HD the worker then ran
    // only when the game thread blocked on it in Sync, which serialized the two. It sits on the
    // critical path between them, so it gets the class above both.
    // MKW_GX_WORKER_QOS=initiated drops it to the game thread's class, for benchmarking.
    const char* qosName = std::getenv("MKW_GX_WORKER_QOS");
    pthread_set_qos_class_self_np(
        qosName != nullptr && std::strcmp(qosName, "initiated") == 0 ? QOS_CLASS_USER_INITIATED
                                                                     : QOS_CLASS_USER_INTERACTIVE,
        0);
    // MKW_GX_WORKER_PRIO=<15..47>[rr] replaces the class with an explicit priority ("off" keeps the
    // class). On tvOS the default is 45: just below the game thread (47), so on a 2-core Apple TV
    // HD the worker preempts the game thread less often. Measured there (build 59, CPU races):
    // 1P 31-33 -> 30 ms/frame, 2P 37.5 -> 35.7 ms/frame; 43 measured the same as 45.
    // An explicit MKW_GX_WORKER_QOS keeps that class unless MKW_GX_WORKER_PRIO is also set.
    ThreadPriority::ApplyToCurrentThread("GX worker", "MKW_GX_WORKER_PRIO",
                                         MKW_HOST_TVOS && qosName == nullptr ? "45" : "");
#endif
    uint64_t tail = g_tail.load(std::memory_order_relaxed);
    for (;;) {
        uint64_t head = g_head.load(std::memory_order_acquire);
        if (head == tail) {
            const auto spinUntil = std::chrono::steady_clock::now() + kIdleSpin;
            while (head == tail) {
                for (int spin = 0; spin < 64 && head == tail; ++spin) {
                    CpuRelax();
                    head = g_head.load(std::memory_order_acquire);
                }
                if (head == tail && std::chrono::steady_clock::now() >= spinUntil) {
                    break;
                }
            }
        }
        if (head == tail) {
            if (g_stop.load(std::memory_order_acquire)) {
                return;
            }
            {
                std::unique_lock lock{g_headMutex};
                g_consumerWaiting.store(true, std::memory_order_seq_cst);
                while (g_head.load(std::memory_order_seq_cst) == tail && !g_stop.load(std::memory_order_acquire)) {
                    g_headCv.wait(lock);
                }
                g_consumerWaiting.store(false, std::memory_order_relaxed);
            }
            continue;
        }
        while (tail != head) {
            if (g_abandon.load(std::memory_order_acquire)) {
                return;
            }
            uint8_t* record = g_ring + tail % kCapacity;
            const Header* header = reinterpret_cast<const Header*>(record);
            if (header->run != nullptr) {
                try {
                    header->run(record + kHeaderSize);
                } catch (const std::exception& error) {
                    RT_LOGF(RT_TAG_GX, "GX worker command failed: %s\n", error.what());
                } catch (...) {
                    RT_LOGF(RT_TAG_GX, "GX worker command failed\n");
                }
            }
            tail += header->size;
            g_tail.store(tail, std::memory_order_seq_cst);
            if (tail >= g_waitTarget.load(std::memory_order_seq_cst)) {
                std::lock_guard lock{g_tailMutex};
                g_tailCv.notify_all();
            }
        }
    }
}
} // namespace

namespace detail {
void* Reserve(size_t payloadSize, void (*run)(void*)) {
    const size_t total = kHeaderSize + AlignUp(payloadSize);
    if (total > kCapacity) {
        RT_LOGF(RT_TAG_GX, "GX worker command of %zu bytes exceeds the ring\n", total);
        std::abort();
    }
    size_t offset = static_cast<size_t>(g_producer.write % kCapacity);
    const size_t remaining = kCapacity - offset;
    if (total > remaining) {
        WaitForSpace(remaining);
        auto* wrap = reinterpret_cast<Header*>(g_ring + offset);
        wrap->run = nullptr;
        wrap->size = static_cast<uint32_t>(remaining);
        g_producer.write += remaining;
        // Publish the skip so the worker can drain past it while we wait for the front.
        Commit();
        offset = 0;
    }
    WaitForSpace(total);
    auto* header = reinterpret_cast<Header*>(g_ring + offset);
    header->run = run;
    header->size = static_cast<uint32_t>(total);
    g_producer.write += total;
    return g_ring + offset + kHeaderSize;
}

// Anything that waits on the worker publishes first (WaitForTail), so batching here only delays it.
void Commit() {
    if (g_producer.write - g_producer.published >= g_producer.publishBytes) {
        Publish();
    }
}

void FlushFifo() {
    g_fifoPending = false;
    if (g_fifoBytes.empty()) {
        return;
    }
    const uint32_t size = static_cast<uint32_t>(g_fifoBytes.size());
    void* payload = Reserve(sizeof(size) + size, &ReplayFifo);
    std::memcpy(payload, &size, sizeof(size));
    std::memcpy(static_cast<uint8_t*>(payload) + sizeof(size), g_fifoBytes.data(), size);
    g_fifoBytes.clear();
    Commit();
}
} // namespace detail

void FifoWrite(uint32_t value, uint32_t sizeBytes) {
    const size_t at = g_fifoBytes.size();
    g_fifoBytes.resize(at + 1 + sizeof(value));
    g_fifoBytes[at] = static_cast<uint8_t>(sizeBytes);
    std::memcpy(g_fifoBytes.data() + at + 1, &value, sizeof(value));
    detail::g_fifoPending = true;
    if (g_fifoBytes.size() >= kFifoFlushBytes) {
        detail::FlushFifo();
    }
}

void FifoBurst(const uint8_t* data, uint32_t sizeBytes) {
    const size_t at = g_fifoBytes.size();
    g_fifoBytes.resize(at + 1 + sizeof(sizeBytes) + sizeBytes);
    g_fifoBytes[at] = kFifoBurstTag;
    std::memcpy(g_fifoBytes.data() + at + 1, &sizeBytes, sizeof(sizeBytes));
    std::memcpy(g_fifoBytes.data() + at + 1 + sizeof(sizeBytes), data, sizeBytes);
    detail::g_fifoPending = true;
    if (g_fifoBytes.size() >= kFifoFlushBytes) {
        detail::FlushFifo();
    }
}

void Sync() {
    if (!Active() || detail::t_onWorker) {
        return;
    }
    // Guest callbacks serviced while waiting can record more work.
    do {
        if (detail::g_fifoPending) {
            detail::FlushFifo();
        }
        WaitForTail(g_producer.write, true, PerfStats::Wait::GxSync);
    } while (detail::g_fifoPending || g_tail.load(std::memory_order_acquire) != g_producer.write);
}

bool OverlapFrames() {
    static const bool enabled = [] {
        // [video] gx_overlap in the config file, on by default on the two-core Apple TV HD;
        // MKW_GX_OVERLAP=0/1 overrides the file.
        const char* value = std::getenv("MKW_GX_OVERLAP");
        const bool on = value != nullptr ? std::strcmp(value, "0") != 0
                                         : RuntimeConfigFile::GxOverlapEnabled(MKW_HOST_TVOS != 0);
        RT_LOGF(RT_TAG_GX, "GX worker frame overlap %s\n", on ? "on" : "off");
        return on;
    }();
    return enabled;
}

namespace {
// Game thread only.
uint64_t g_frameEndMark = 0;
} // namespace

void MarkFrameEnd() {
    if (!Active() || detail::t_onWorker) {
        return;
    }
    if (detail::g_fifoPending) {
        detail::FlushFifo();
    }
    Publish();
    g_frameEndMark = g_producer.write;
}

void WaitForMarkedFrameEnd() {
    if (!Active() || detail::t_onWorker || g_tail.load(std::memory_order_acquire) >= g_frameEndMark) {
        return;
    }
    WaitForTail(g_frameEndMark, true, PerfStats::Wait::GxFrameMark);
}

void SetWaitCallback(void (*callback)()) { g_waitCallback = callback; }

void SetInlineListener(void (*listener)(void* caller) noexcept) { g_inlineListener = listener; }

void BeginInline(bool changesGxState) {
    if (detail::t_inlineDepth == 0 && !detail::t_onWorker) {
        if (changesGxState && g_inlineListener != nullptr) {
            g_inlineListener(__builtin_return_address(0));
        }
        if (Active()) {
            Sync();
        }
    }
    ++detail::t_inlineDepth;
}

void EndInline() { --detail::t_inlineDepth; }

void Start() {
    if (Active()) {
        return;
    }
    if (!RuntimeConfigFile::GxWorkerEnabled(true)) {
        RT_LOGF(RT_TAG_GX, "GX worker disabled\n");
        return;
    }
    if (g_ring == nullptr) {
        g_ring = static_cast<uint8_t*>(::operator new(kCapacity, std::align_val_t{64}));
    }
    g_fifoBytes.reserve(kFifoFlushBytes + 4096);
    const char* wakeEach = std::getenv("MKW_GX_WAKE_EACH");
    g_wakeEachRecord = wakeEach != nullptr && std::strcmp(wakeEach, "0") != 0;
    if (const char* publish = std::getenv("MKW_GX_PUBLISH_BYTES"); publish != nullptr) {
        char* end = nullptr;
        const unsigned long bytes = std::strtoul(publish, &end, 10);
        // Digits only: strtoul would also take a sign and wrap a negative value.
        const bool digits = publish[0] >= '0' && publish[0] <= '9';
        if (digits && end != publish && *end == '\0' && bytes >= 256 && bytes <= 65536) {
            g_producer.publishBytes = bytes;
            RT_LOGF(RT_TAG_GX, "GX worker publishes every %lu bytes\n", bytes);
        } else {
            RT_LOGF(RT_TAG_GX, "ignoring MKW_GX_PUBLISH_BYTES=%s (want 256..65536)\n", publish);
        }
    }
    g_stop.store(false, std::memory_order_relaxed);
    g_abandon.store(false, std::memory_order_relaxed);
    g_exited.store(false, std::memory_order_relaxed);
    if (g_inlineListener != nullptr) {
        g_inlineListener(nullptr);
    }
    g_thread = new std::thread(WorkerMain);
    detail::g_active.store(true, std::memory_order_release);
    RT_LOGF(RT_TAG_GX, "GX worker started\n");
}

void Stop() {
    if (!Active()) {
        return;
    }
    // Guest state may already be torn down; don't service it while draining.
    g_waitCallback = nullptr;
    Sync();
    detail::g_active.store(false, std::memory_order_release);
    g_stop.store(true, std::memory_order_release);
    Submit([] {});
    Publish();
    if (g_thread != nullptr) {
        g_thread->join();
        delete g_thread;
        g_thread = nullptr;
    }
}

void Abandon() {
    if (!Active() || detail::t_onWorker) {
        return;
    }
    detail::g_active.store(false, std::memory_order_release);
    g_abandon.store(true, std::memory_order_release);
    g_stop.store(true, std::memory_order_release);
    {
        std::lock_guard lock{g_headMutex};
        g_headCv.notify_one();
    }
    bool exited = false;
    {
        std::unique_lock lock{g_tailMutex};
        exited = g_tailCv.wait_for(lock, std::chrono::seconds{2},
                                   [] { return g_exited.load(std::memory_order_acquire); });
    }
    if (g_thread != nullptr) {
        if (exited) {
            g_thread->join();
            delete g_thread;
        } else {
            g_thread->detach();
        }
        g_thread = nullptr;
    }
}

} // namespace GxWorker
