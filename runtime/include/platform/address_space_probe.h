#pragma once

// How much address space the app has left, for deciding on the compact guest window
// (guest_abi/flat_memory.h). Logs lines tagged [vm-probe]; does nothing off tvOS.
#include <cstdint>

#include "platform/apple_target.h"

namespace AddressSpaceProbe {

// Adds up the gaps between mapped regions given in ascending address order.
struct GapStats {
    uint64_t cursor = 0;
    uint64_t total = 0;
    uint64_t largest = 0;
    uint64_t largestStart = 0;
    uint32_t regions = 0;

    explicit GapStats(uint64_t minimum) : cursor(minimum) {}

    void AddRegion(uint64_t start, uint64_t size) {
        ++regions;
        AddGapUntil(start);
        if (start + size > cursor) cursor = start + size;
    }

    void AddGapUntil(uint64_t end) {
        if (end <= cursor) return;
        const uint64_t gap = end - cursor;
        total += gap;
        if (gap > largest) {
            largest = gap;
            largestStart = cursor;
        }
        cursor = end;
    }
};

#if MKW_HOST_TVOS
// Walks the address space and tries both window sizes, releasing them at once. A few milliseconds.
void Log(const char* when);

// Once per run: logs from a background thread 20 seconds after the first race was set up.
void LogDuringFirstRace();
#else
inline void Log(const char*) {}
inline void LogDuringFirstRace() {}
#endif

} // namespace AddressSpaceProbe
