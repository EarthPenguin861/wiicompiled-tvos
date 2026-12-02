#include "perf_stats.h"

#include "runtime_log.h"

#include <aurora/gfx.h>

#include <algorithm>
#include <array>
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
    // Aurora's counters for the last frame it encoded, sampled once per presented frame and summed.
    uint64_t draws = 0;
    uint64_t mergedDraws = 0;
    std::array<uint64_t, 5> uploadBytes{};  // vertex, index, uniform, storage, texture
    uint32_t createdPipelinesAtStart = 0;
};

FrameWindow g_window;

// Aurora writes these on its render worker; a relaxed load is enough for a statistic.
uint32_t LoadStat(const uint32_t& value) noexcept {
#if defined(_WIN32)
    return value;
#else
    return __atomic_load_n(&value, __ATOMIC_RELAXED);
#endif
}

void SampleAurora() noexcept {
    const AuroraStats* stats = aurora_get_stats();
    if (stats == nullptr) {
        return;
    }
    g_window.draws += LoadStat(stats->drawCallCount);
    g_window.mergedDraws += LoadStat(stats->mergedDrawCallCount);
    const uint32_t bytes[] = {LoadStat(stats->lastVertSize), LoadStat(stats->lastIndexSize),
                              LoadStat(stats->lastUniformSize), LoadStat(stats->lastStorageSize),
                              LoadStat(stats->lastTextureUploadSize)};
    for (size_t i = 0; i < g_window.uploadBytes.size(); ++i) {
        g_window.uploadBytes[i] += bytes[i];
    }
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
    const AuroraStats* stats = aurora_get_stats();
    const uint32_t createdPipelines = stats != nullptr ? LoadStat(stats->createdPipelines) : 0;
    constexpr double kKiB = 1024.0 * kWindow;
    RT_LOGF("perf", "aurora per frame (avg): %.1f draws (+%.1f primitives merged into them); uploads KiB: vertex %.1f index %.1f"
                    " uniform %.1f storage %.1f texture %.1f; %u new pipelines over the window\n",
            static_cast<double>(g_window.draws) / kWindow, static_cast<double>(g_window.mergedDraws) / kWindow,
            g_window.uploadBytes[0] / kKiB, g_window.uploadBytes[1] / kKiB, g_window.uploadBytes[2] / kKiB,
            g_window.uploadBytes[3] / kKiB, g_window.uploadBytes[4] / kKiB,
            createdPipelines - g_window.createdPipelinesAtStart);
    g_window.blockedMs = {};
    g_window.spinMs = 0;
    g_window.draws = 0;
    g_window.mergedDraws = 0;
    g_window.uploadBytes = {};
    g_window.createdPipelinesAtStart = createdPipelines;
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
    const auto cpuNow = Detailed() ? ThreadCpuNow() : std::chrono::nanoseconds{};
    const Clock::duration wait = t_wait;
    const auto waitWall = t_waitWall;
    const auto waitCpu = t_waitCpu;
    t_wait = {};
    t_waitWall = {};
    t_waitCpu = {};
    if (g_window.last == Clock::time_point{}) {
        g_window.last = now;
        g_window.lastCpu = cpuNow;
        return;
    }
    const auto wall = now - g_window.last;
    const auto busy = wall - wait;
    g_window.last = now;
    g_window.busyMs[g_window.count] = Ms(busy);
    if (Detailed()) {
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
        SampleAurora();
    }
    if (++g_window.count < kWindow) {
        return;
    }
    std::array<double, kWindow> sorted = g_window.busyMs;
    std::sort(sorted.begin(), sorted.end());
    double sum = 0;
    for (const double ms : sorted) {
        sum += ms;
    }
    RT_LOGF("perf", "busy ms/frame over %zu frames: avg %.3f median %.3f p95 %.3f max %.3f\n", kWindow,
            sum / kWindow, sorted[kWindow / 2], sorted[kWindow * 95 / 100], sorted[kWindow - 1]);
    if (Detailed()) {
        ReportDetailed();
    }
    g_window.count = 0;
}

} // namespace PerfStats
