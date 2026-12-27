#pragma once

// Flat 4 GiB guest address space constants used by translated accesses; see guest_flat_memory.h.
#include <cstddef>
#include <cstdint>

// Relative so translated shards, tests and the runtime resolve it without
// depending on which include roots their target happens to carry.
#include "../platform/apple_target.h"

// tvOS has no flat guest view. An Apple TV app cannot reserve a contiguous
// 4 GiB range: arm64 Darwin maps a mandatory 4 GiB __PAGEZERO, and without the
// extended-virtual-addressing entitlement a tvOS process on a 2 GiB Apple TV HD
// gets only a few GiB of user address space in total, part of which is taken by
// the dyld shared cache. Every guest access - including the translator's
// check-free FlatWriteRam* stores - therefore takes the checked page-table path
// (Memory::*), which needs only the per-region backing stores. See
// src/platform/tvos/guest_flat_memory_tvos.cpp.
#if MKW_HOST_TVOS || defined(MKW_GUEST_WINDOW_HOST_TEST)
#define MKW_GUEST_FLAT_VIEW_UNAVAILABLE 1
#endif

// Optional compact guest window for hosts without the flat view (CMake: MKW_TVOS_GUEST_WINDOW_MB,
// off by default). Its value is the size of the window in MiB: 1024 or 514. See "Compact window" below.
#if defined(MKW_GUEST_WINDOW_MB)
#if !defined(MKW_GUEST_FLAT_VIEW_UNAVAILABLE)
#error "MKW_GUEST_WINDOW_MB is only for hosts without the 4 GiB flat guest view"
#endif
#if MKW_GUEST_WINDOW_MB != 1024 && MKW_GUEST_WINDOW_MB != 514
#error "MKW_GUEST_WINDOW_MB must be 1024 or 514"
#endif
#endif

namespace GuestFlat {

// Fixed base so the emitted access is `[reg + imm64-in-register]` with no load
// of a global.
inline constexpr uint64_t kGuestSpaceSize = 0x1'0000'0000ull;
inline constexpr size_t kGuestPageSize = 0x1000;
#if defined(__x86_64__)
// 16 TiB: clear of the Windows ASan shadow (32 TiB) and of the usual image/heap
// placement.
inline constexpr uintptr_t kFixedFlatGuestBase = 0x0000'1000'0000'0000ull;
#elif defined(__aarch64__) && defined(__APPLE__)
// Keep this well above the low address ranges that Darwin's ASLR may use for
// a PIE executable and its shared cache. Apple Silicon's user VA is wider
// than Linux's 39-bit minimum, so this 512 GiB region is available while the
// Linux AArch64 target retains its 64 GiB placement below.
inline constexpr uintptr_t kFixedFlatGuestBase = 0x0000'0080'0000'0000ull;
#elif defined(__aarch64__)
// 16 TiB (this arch's x86_64 sibling value) is unreachable on any AArch64
// kernel configured for 39-bit virtual addresses (512 GiB ceiling) - common on
// older/embedded targets (e.g. this project's own tested Jetson/L4T board, kernel
// 4.9). There mmap() silently ignores a hint above the ceiling and hands back an
// address near the top of the real range instead, which this module's caller
// then rejects as "already occupied". 64 GiB is reachable on every AArch64 VA
// width in real use (39-bit minimum and up) and was confirmed via direct mmap
// probing to sit far below where the PIE image, heap, shared libraries and
// stack actually land (all clustered above ~340 GiB on a 39-bit/512 GiB system).
inline constexpr uintptr_t kFixedFlatGuestBase = 0x0000'0010'0000'0000ull;
#else
#error "guest_abi/flat_memory.h has no fixed flat guest base chosen for this architecture"
#endif

#define MKW_FLAT_GUEST_BASE (reinterpret_cast<uint8_t*>(GuestFlat::kFixedFlatGuestBase))

// True when a host VM page covers more than one 4 KiB Wii page. In that
// configuration, guest-view page protection cannot safely represent per-Wii-
// page MMIO, deferred-read, or executable-write state, so general translated
// accesses must use the checked Memory::* path.
// Windows user mode and x86-64 always use a 4 KiB base page, so those builds
// fold this to a compile-time false: it appears in every flat access and must
// not become a hot-path load. Only AArch64, where the page size is a kernel
// configuration (4/16/64 KiB), has to probe it at runtime.
#if defined(_WIN32) || defined(__x86_64__)
#define MKW_GUEST_FLAT_FIXED_PAGE_SIZE 1
#endif

#if defined(MKW_GUEST_FLAT_VIEW_UNAVAILABLE)
// No flat view exists, so the answer is fixed at compile time and the flat
// branches of every access helper fold away.
inline constexpr bool RequiresCheckedAccess() noexcept { return true; }
#elif defined(MKW_GUEST_FLAT_FIXED_PAGE_SIZE)
inline constexpr bool RequiresCheckedAccess() noexcept { return false; }
#else
extern bool g_requiresCheckedAccess;
inline bool RequiresCheckedAccess() noexcept { return g_requiresCheckedAccess; }
#endif

// Compact window. Masking a guest address with 0x3FFFFFFF folds the physical, cached and uncached
// mirrors of MEM1 (0x00000000) and MEM2 (0x10000000), the overlay above MEM1 (0x01800000) and the
// locked cache (0xE0000000 -> 0x20000000) into one range, so translated code reaches guest RAM at
// g_windowBase + (address & kWindowMask) without a table lookup. Everything in the range that is not
// guest RAM, the folded MMIO window (0x0C000000..0x0DFFFFFF) included, is PROT_NONE.
//
//   - 1024: the range covers every folded address, so a load needs no check at all; a wild pointer
//     either faults (and is reported) or lands in guest RAM, never in host memory.
//   - 514: covers the mapped part only, for a device without 1 GiB of contiguous address space. Loads
//     then compare the folded address with the end of the window first.
//
// Stores other than the translator's proven stack stores test g_windowPlainPages (one byte per 4 KiB
// guest page, by unfolded address), which is set only for pages the checked path would store to
// directly. MMIO, executable, unmapped and region-edge pages take the checked path unchanged.
//
// Memory::Read*/Write* themselves stay on the page tables: the native HLE code catches the
// Memory::AccessViolation they throw for a bad address, which a page fault cannot provide.
#if defined(MKW_GUEST_WINDOW_MB)
inline constexpr bool kHasWindow = true;
inline constexpr uint32_t kWindowSpan = static_cast<uint32_t>(MKW_GUEST_WINDOW_MB) << 20;
#else
inline constexpr bool kHasWindow = false;
inline constexpr uint32_t kWindowSpan = 1u << 30;
#endif
inline constexpr uint32_t kWindowMask = 0x3FFFFFFFu;
inline constexpr bool kWindowCoversMask = kWindowSpan == kWindowMask + 1u;
inline constexpr uint32_t kWindowPageShift = 12;

// Reserved during static initialization and never changed afterwards; null when that failed, in which
// case Initialize() throws before any guest code runs. `const` matters: it lets the compiler load the
// base once per function instead of after every store and call.
extern uint8_t* const g_windowBase;
extern uint8_t g_windowPlainPages[1u << (32 - kWindowPageShift)];

} // namespace GuestFlat
