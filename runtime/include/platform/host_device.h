#pragma once

// Which Apple TV the app runs on, for per-device defaults. Every default it picks is only a
// fallback: a value saved in Config.toml (or chosen in the settings bar) wins, and the launch
// overrides (MKW_RACE_30FPS, MKW_NO_SHADOWS, MKW_NO_PARTICLES, MKW_MAX_ANISOTROPY) win over both.
//
// The Apple TV HD (A8, 2 cores, hw.machine "AppleTV5,3") is the slowest model and the one the
// tvOS defaults were tuned on. Every Apple TV 4K (A10X "AppleTV6,2", A12 "AppleTV11,1", A15
// "AppleTV14,1" and later) has at least twice its CPU and GPU speed, so it gets the console's own
// 60 fps races, shadows, particle effects, a sharper picture and full texture filtering.
// MKW_DEVICE_TIER=hd or =4k forces the choice (for testing the other tier's defaults).

#include "platform/apple_target.h"

#if MKW_HOST_TVOS
#include <sys/sysctl.h>
#include <cstdlib>
#include <cstring>
#endif

namespace HostDevice {

#if MKW_HOST_TVOS
inline bool IsAppleTv4K() noexcept {
    static const bool is4K = [] {
        if (const char* forced = std::getenv("MKW_DEVICE_TIER"); forced != nullptr) {
            if (std::strcmp(forced, "hd") == 0) return false;
            if (std::strcmp(forced, "4k") == 0) return true;
        }
        char machine[64] = {};
        size_t size = sizeof(machine) - 1;
        if (sysctlbyname("hw.machine", machine, &size, nullptr, 0) != 0) {
            return false; // unknown: keep the safe Apple TV HD defaults
        }
        // "AppleTV<major>,<minor>": the HD is major 5; every 4K is 6 or later. The Simulator
        // reports the Mac's machine name and keeps the HD defaults.
        if (std::strncmp(machine, "AppleTV", 7) != 0) return false;
        return std::atoi(machine + 7) >= 6;
    }();
    return is4K;
}
#else
constexpr bool IsAppleTv4K() noexcept { return false; }
#endif

// The tvOS-only cuts below apply on the Apple TV HD; the 4K and other hosts keep the console's
// behaviour.
inline bool IsSlowAppleTv() noexcept { return MKW_HOST_TVOS && !IsAppleTv4K(); }

// Default [video] resolution_multiplier: the Wii's 640x528 on the HD, 1.5x (960x792) on the 4K.
// Not 2x: the 4K also draws twice as many race frames (60 fps), so 1.5x keeps headroom.
inline float DefaultResolutionMultiplier() noexcept { return IsAppleTv4K() ? 1.5f : 1.0f; }

} // namespace HostDevice
