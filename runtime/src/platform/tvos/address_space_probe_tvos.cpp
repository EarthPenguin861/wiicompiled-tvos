#include "platform/address_space_probe.h"

#include "platform/apple_target.h"

#if MKW_HOST_TVOS

#include <mach/mach.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <chrono>
#include <cstdio>
#include <thread>

namespace AddressSpaceProbe {
namespace {

constexpr double kMiB = 1024.0 * 1024.0;

// Same calls as the tvOS guest memory backend, so the answer is the one a window build would get.
int TryReserve(size_t megabytes) {
    const size_t size = (megabytes << 20) + 0x110000;
    void* base = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (base == MAP_FAILED) return errno;
    munmap(base, size);
    return 0;
}

} // namespace

void Log(const char* when) {
    const auto started = std::chrono::steady_clock::now();

    task_vm_info_data_t info{};
    mach_msg_type_number_t infoCount = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &infoCount) != KERN_SUCCESS ||
        info.max_address <= info.min_address) {
        std::fprintf(stderr, "[vm-probe] %s: the address space limits are not available\n", when);
        return;
    }

    GapStats gaps(info.min_address);
    vm_address_t address = info.min_address;
    kern_return_t status = KERN_SUCCESS;
    while (address < info.max_address) {
        vm_size_t size = 0;
        natural_t depth = 0;  // the shared cache submap counts as one region
        vm_region_submap_info_data_64_t region{};
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        status = vm_region_recurse_64(mach_task_self(), &address, &size, &depth,
                                      reinterpret_cast<vm_region_recurse_info_t>(&region), &count);
        if (status != KERN_SUCCESS || size == 0 || address >= info.max_address) break;
        gaps.AddRegion(address, size);
        address += size;
    }
    // KERN_INVALID_ADDRESS is the normal end: nothing is mapped above.
    if (status == KERN_SUCCESS || status == KERN_INVALID_ADDRESS) gaps.AddGapUntil(info.max_address);

    const int small = TryReserve(514);
    const int full = TryReserve(1024);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    std::fprintf(stderr,
                 "[vm-probe] %s: largest free range %.0f MiB at 0x%" PRIx64 ", free in total %.0f MiB, "
                 "space 0x%" PRIx64 "-0x%" PRIx64 ", %u regions (walk ended with %d), reserve 514 MiB: %s (%d), "
                 "reserve 1024 MiB: %s (%d), footprint %.0f MiB, took %.1f ms\n",
                 when, static_cast<double>(gaps.largest) / kMiB, gaps.largestStart,
                 static_cast<double>(gaps.total) / kMiB, static_cast<uint64_t>(info.min_address),
                 static_cast<uint64_t>(info.max_address), gaps.regions, static_cast<int>(status),
                 small == 0 ? "yes" : "NO", small, full == 0 ? "yes" : "NO", full,
                 static_cast<double>(info.phys_footprint) / kMiB, ms);
    std::fflush(stderr);
}

void LogDuringFirstRace() {
    static bool done = false;  // game thread only
    if (done) return;
    done = true;
    std::thread([] {
        std::this_thread::sleep_for(std::chrono::seconds(20));  // past the intro, everything loaded
        Log("race");
    }).detach();
}

} // namespace AddressSpaceProbe

#endif // MKW_HOST_TVOS
