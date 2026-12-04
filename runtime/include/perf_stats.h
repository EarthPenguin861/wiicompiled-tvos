#pragma once

#include <chrono>
#include <cstdint>

// MKW_PERF_STATS=1: logs the game thread's busy time per presented frame, i.e. wall time minus the
// time it spends blocked on VI pacing, the GX worker or the audio mixer.
//
// MKW_PERF_STATS=2 also logs, per window of frames, where the game thread's wall time went: its own
// CPU time (and how much of that was spent spinning inside waits), the time it spent off the CPU
// inside each kind of wait (blocked, or preempted while spinning), and what is left (runnable but
// not running outside waits, or blocked somewhere not timed). Waits then also read the thread's CPU
// clock, so use it for measuring, not for play. Not available on Windows.
namespace PerfStats {

enum class Wait : uint8_t {
    Other,
    ViPacing,     // sleeping to the next retrace (vi.cpp)
    GxSync,       // GxWorker::Sync: draining the worker for an inline scope, DrawDone, frame begin
    GxRingFull,   // GxWorker::WaitForSpace: the command ring is full
    GxFrameMark,  // GxWorker::WaitForMarkedFrameEnd: the previous frame is still being drawn
    AxJoin,       // waiting for the AX mix worker
    Window,       // aurora_begin_frame_window
    Count
};

// Event counters reported per window (per presented frame) under MKW_PERF_STATS=2.
// Frequent events are counted thread-locally and added here in batches.
enum class Counter : uint8_t {
    DlScanFrontHit,    // display-list scan cache: found by the direct-mapped front cache
    DlScanMapHit,      // found in the map behind it
    DlScanMiss,        // not cached
    DlScanCacheClear,  // the map was full and was cleared
    DispatchMemoMiss,  // indirect-call memo misses (FindRawByAddressPtr)
    AudioUpdatePump,   // audio DMA blocks delivered between race update steps (race_audio_pump.cpp)
    Count
};

bool Enabled() noexcept;
bool Detailed() noexcept;
void AddCount(Counter counter, uint64_t count) noexcept;
// Thread CPU time of the calling thread; zero where unsupported.
std::chrono::nanoseconds ThreadCpuNow() noexcept;
void AddWait(std::chrono::steady_clock::duration wait, Wait kind = Wait::Other,
             std::chrono::nanoseconds cpu = {}) noexcept;
void OnFramePresented() noexcept;

class WaitScope {
public:
    explicit WaitScope(Wait kind = Wait::Other) noexcept : m_kind(kind) {
        if (Enabled()) {
            m_start = std::chrono::steady_clock::now();
            if (Detailed()) {
                m_cpuStart = ThreadCpuNow();
            }
        }
    }
    ~WaitScope() {
        if (m_start != std::chrono::steady_clock::time_point{}) {
            const auto cpu = Detailed() ? ThreadCpuNow() - m_cpuStart : std::chrono::nanoseconds{};
            AddWait(std::chrono::steady_clock::now() - m_start, m_kind, cpu);
        }
    }
    WaitScope(const WaitScope&) = delete;
    WaitScope& operator=(const WaitScope&) = delete;

private:
    std::chrono::steady_clock::time_point m_start{};
    std::chrono::nanoseconds m_cpuStart{};
    Wait m_kind;
};

} // namespace PerfStats
