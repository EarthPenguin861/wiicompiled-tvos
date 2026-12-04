#include "perf_stats.h"

#include "runtime_log.h"

#include <aurora/gfx.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if !defined(_WIN32)
#include <time.h>
#endif

namespace PerfStats {
namespace {

using Clock = std::chrono::steady_clock;

constexpr size_t kWindow = 240;
constexpr size_t kWaitKinds = static_cast<size_t>(Wait::Count);
constexpr const char* kWaitNames[kWaitKinds] = {"other", "vi", "gx-sync", "gx-ring", "gx-mark", "ax", "window"};
constexpr size_t kCounters = static_cast<size_t>(Counter::Count);

std::array<std::atomic<uint64_t>, kCounters> g_counters{};

// Waits of the game thread (the thread that presents frames) since the last presented frame.
thread_local Clock::duration t_wait{};
thread_local std::array<Clock::duration, kWaitKinds> t_waitWall{};
thread_local std::array<std::chrono::nanoseconds, kWaitKinds> t_waitCpu{};

struct FrameWindow {
    Clock::time_point last{};
    std::chrono::nanoseconds lastCpu{};
    std::array<double, kWindow> busyMs{};
    size_t count = 0;
    // MKW_PERF_STATS=2
    std::array<double, kWindow> wallMs{};
    std::array<double, kWindow> cpuMs{};
    std::array<double, kWindow> unaccountedMs{};
    // Wall time inside each kind of wait without the CPU (blocked, or preempted while spinning).
    std::array<double, kWaitKinds> blockedMs{};  // sums over the window
    double spinMs = 0;                            // CPU time spent inside waits, summed
    // Aurora's counters at the start of the window.
    uint32_t createdPipelinesAtStart = 0;
#if defined(AURORA_HAS_RECORDING_TOTALS)
    AuroraRecordingTotals recordedAtStart{};
#endif
    std::array<uint64_t, kCounters> countersAtStart{};
};

FrameWindow g_window;

uint32_t ReadCreatedPipelines() noexcept {
    const auto& count = aurora_get_stats()->createdPipelines;
    // The accessor returns a const view of mutable storage. Match Aurora's atomic writer.
#if defined(__cpp_lib_atomic_ref)
    return std::atomic_ref<uint32_t>{const_cast<uint32_t&>(count)}.load(std::memory_order_relaxed);
#else
    return __atomic_load_n(&count, __ATOMIC_RELAXED);
#endif
}

double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

double Percentile(std::array<double, kWindow> values, size_t numerator) {
    std::sort(values.begin(), values.end());
    return values[std::min(kWindow - 1, kWindow * numerator / 100)];
}

double Average(const std::array<double, kWindow>& values) {
    double sum = 0;
    for (const double v : values) {
        sum += v;
    }
    return sum / kWindow;
}

#if defined(AURORA_HAS_RECORDING_TOTALS)
void ReportRecordingTotals(const AuroraRecordingTotals& now) {
    const AuroraRecordingTotals& then = g_window.recordedAtStart;
    const uint64_t frames = now.frames - then.frames;
    if (frames == 0) {
        RT_LOGF("perf", "aurora: no completed recordings in this window\n");
        return;
    }
    const double perFrame = static_cast<double>(frames);
    const auto kib = [perFrame](uint64_t to, uint64_t from) { return (to - from) / 1024.0 / perFrame; };
    RT_LOGF("perf", "aurora average over %llu recorded frames: %.1f draws, %.1f merged GX draws;"
                    " staging KiB/frame: vertex %.1f index %.1f uniform %.1f storage %.1f texture %.1f\n",
            static_cast<unsigned long long>(frames), (now.draws - then.draws) / perFrame,
            (now.mergedGxDraws - then.mergedGxDraws) / perFrame, kib(now.vertexBytes, then.vertexBytes),
            kib(now.indexBytes, then.indexBytes), kib(now.uniformBytes, then.uniformBytes),
            kib(now.storageBytes, then.storageBytes), kib(now.textureUploadBytes, then.textureUploadBytes));
    // Counted while encoding, so only roughly aligned with the recorded frames.
    RT_LOGF("perf", "aurora texture binds per recorded frame: issued %.1f, skipped as already bound %.1f\n",
            (now.textureBindsIssued - then.textureBindsIssued) / perFrame,
            (now.textureBindsSkipped - then.textureBindsSkipped) / perFrame);
}
#endif

std::array<uint64_t, kCounters> ReadCounters() noexcept {
    std::array<uint64_t, kCounters> values{};
    for (size_t i = 0; i < kCounters; ++i) {
        values[i] = g_counters[i].load(std::memory_order_relaxed);
    }
    return values;
}

void ReportCounters(const std::array<uint64_t, kCounters>& now) {
    const auto perFrame = [&now](Counter counter) {
        const size_t i = static_cast<size_t>(counter);
        return static_cast<double>(now[i] - g_window.countersAtStart[i]) / kWindow;
    };
    RT_LOGF("perf", "per frame: dl scan cache front hits %.1f, map hits %.1f, misses %.1f, clears %.2f;"
                    " indirect-call memo misses %.1f; audio blocks between updates %.2f\n",
            perFrame(Counter::DlScanFrontHit), perFrame(Counter::DlScanMapHit), perFrame(Counter::DlScanMiss),
            perFrame(Counter::DlScanCacheClear), perFrame(Counter::DispatchMemoMiss),
            perFrame(Counter::AudioUpdatePump));
}

void ReportDetailed() {
    size_t over30 = 0;
    size_t over40 = 0;
    for (const double ms : g_window.wallMs) {
        over30 += ms > 33.334 ? 1 : 0;
        over40 += ms > 25.0 ? 1 : 0;
    }
    RT_LOGF("perf", "frame ms over %zu frames: median %.2f p95 %.2f max %.2f; over 33.3 ms %.1f%%, over 25 ms %.1f%%\n",
            kWindow, Percentile(g_window.wallMs, 50), Percentile(g_window.wallMs, 95),
            Percentile(g_window.wallMs, 100), 100.0 * over30 / kWindow, 100.0 * over40 / kWindow);
    char blocked[256];
    size_t used = 0;
    for (size_t i = 0; i < kWaitKinds && used < sizeof(blocked); ++i) {
        used += static_cast<size_t>(std::snprintf(blocked + used, sizeof(blocked) - used, " %s %.2f", kWaitNames[i],
                                                  g_window.blockedMs[i] / kWindow));
    }
    blocked[std::min(used, sizeof(blocked) - 1)] = '\0';
    RT_LOGF("perf", "game thread ms/frame (avg): wall %.2f = cpu %.2f (spinning in waits %.2f) + off-cpu in waits:%s"
                    " + unaccounted %.2f (p95 %.2f)\n",
            Average(g_window.wallMs), Average(g_window.cpuMs), g_window.spinMs / kWindow, blocked,
            Average(g_window.unaccountedMs), Percentile(g_window.unaccountedMs, 95));
    g_window.blockedMs = {};
    g_window.spinMs = 0;
}

} // namespace

bool Enabled() noexcept {
    static const bool enabled = [] {
        const char* value = std::getenv("MKW_PERF_STATS");
        return value != nullptr && std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

bool Detailed() noexcept {
    static const bool detailed = [] {
#if defined(_WIN32)
        return false;  // no thread CPU clock here (ThreadCpuNow)
#else
        const char* value = std::getenv("MKW_PERF_STATS");
        return value != nullptr && std::strcmp(value, "2") == 0;
#endif
    }();
    return detailed;
}

void AddCount(Counter counter, uint64_t count) noexcept {
    if (count != 0) {
        g_counters[static_cast<size_t>(counter)].fetch_add(count, std::memory_order_relaxed);
    }
}

std::chrono::nanoseconds ThreadCpuNow() noexcept {
#if !defined(_WIN32)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
        return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
    }
#endif
    return {};
}

void AddWait(Clock::duration wait, Wait kind, std::chrono::nanoseconds cpu) noexcept {
    t_wait += wait;
    const size_t index = static_cast<size_t>(kind) < kWaitKinds ? static_cast<size_t>(kind) : 0;
    t_waitWall[index] += wait;
    t_waitCpu[index] += cpu;
}

void OnFramePresented() noexcept {
    if (!Enabled()) {
        return;
    }
    const auto now = Clock::now();
    const bool detailed = Detailed();
    const auto cpuNow = detailed ? ThreadCpuNow() : std::chrono::nanoseconds{};
    const Clock::duration wait = t_wait;
    const auto waitWall = t_waitWall;
    const auto waitCpu = t_waitCpu;
    t_wait = {};
    t_waitWall = {};
    t_waitCpu = {};
    if (g_window.last == Clock::time_point{}) {
        g_window.last = now;
        g_window.lastCpu = cpuNow;
        if (detailed) {
            g_window.createdPipelinesAtStart = ReadCreatedPipelines();
            g_window.countersAtStart = ReadCounters();
#if defined(AURORA_HAS_RECORDING_TOTALS)
            aurora_enable_recording_totals();
            aurora_get_recording_totals(&g_window.recordedAtStart);
#endif
        }
        return;
    }
    const auto wall = now - g_window.last;
    const auto busy = wall - wait;
    g_window.last = now;
    g_window.busyMs[g_window.count] = Ms(busy);
    if (detailed) {
        const double cpuMs = std::chrono::duration<double, std::milli>(cpuNow - g_window.lastCpu).count();
        g_window.lastCpu = cpuNow;
        double blockedTotal = 0;
        for (size_t i = 0; i < kWaitKinds; ++i) {
            const double waitMs = Ms(waitWall[i]);
            const double spinMs = std::chrono::duration<double, std::milli>(waitCpu[i]).count();
            const double blockedMs = std::max(0.0, waitMs - spinMs);
            g_window.blockedMs[i] += blockedMs;
            g_window.spinMs += spinMs;
            blockedTotal += blockedMs;
        }
        g_window.wallMs[g_window.count] = Ms(wall);
        g_window.cpuMs[g_window.count] = cpuMs;
        g_window.unaccountedMs[g_window.count] = Ms(wall) - cpuMs - blockedTotal;
    }
    if (++g_window.count < kWindow) {
        return;
    }
    const uint32_t createdPipelines = detailed ? ReadCreatedPipelines() : 0;
    const auto counters = detailed ? ReadCounters() : std::array<uint64_t, kCounters>{};
#if defined(AURORA_HAS_RECORDING_TOTALS)
    AuroraRecordingTotals recorded{};
    if (detailed) {
        aurora_get_recording_totals(&recorded);
    }
#endif
    std::array<double, kWindow> sorted = g_window.busyMs;
    std::sort(sorted.begin(), sorted.end());
    double sum = 0;
    for (const double ms : sorted) {
        sum += ms;
    }
    RT_LOGF("perf", "busy ms/frame over %zu frames: avg %.3f median %.3f p95 %.3f max %.3f\n", kWindow,
            sum / kWindow, sorted[kWindow / 2], sorted[kWindow * 95 / 100], sorted[kWindow - 1]);
    if (detailed) {
        ReportDetailed();
#if defined(AURORA_HAS_RECORDING_TOTALS)
        ReportRecordingTotals(recorded);
        g_window.recordedAtStart = recorded;
#endif
        RT_LOGF("perf", "aurora pipelines created this window: %u\n",
                createdPipelines - g_window.createdPipelinesAtStart);
        g_window.createdPipelinesAtStart = createdPipelines;
        ReportCounters(counters);
        g_window.countersAtStart = counters;
    }
    g_window.count = 0;
}

} // namespace PerfStats

void NoteIndirectDispatchMemoMisses(uint32_t count) noexcept {
    if (PerfStats::Detailed()) {
        PerfStats::AddCount(PerfStats::Counter::DispatchMemoMiss, count);
    }
}
