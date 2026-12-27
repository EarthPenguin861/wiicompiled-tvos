// Compares the translated-code accessors (MemoryInline::Flat*, ResolveRangeHost, paired singles) with
// the checked Memory::* path over every region, mirror, edge, size and alignment. Built for each
// layout of the tvOS guest memory backend (cmake/GuestWindowTests.cmake); runs on Linux.
//
// With a file name it also writes what every access did, so two builds can be compared byte by byte.
// Expected difference between a window build and one without: accesses that straddle 0x81800000. The
// window makes MEM1 and the overlay adjacent, so they succeed there and throw otherwise.
#include "guest_abi/guest_abi.h"
#include "guest_flat_memory.h"
#include "memory.h"
#include "platform/address_space_probe.h"
#include "ppc_runtime.h"
#include "recomp_mod_loader.h"
#include "system_bridge.h"

#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

#include <sys/mman.h>
#include <sys/resource.h>

#if defined(MKW_GUEST_WINDOW_MB)
constexpr bool kWindow = true;
#else
constexpr bool kWindow = false;
#endif

namespace {
sigjmp_buf g_jump;
CpuContext g_cpu{};
uint64_t g_fifo = 0;  // digest of everything pushed to GX

enum Outcome : uint8_t { kOk, kThrow, kFault, kForbidden, kVisit };  // kVisit marks an address in the trace
struct Result {
    Outcome outcome;
    uint64_t value;
    bool operator==(const Result& o) const { return outcome == o.outcome && value == o.value; }
};

void OnFault(int, siginfo_t* info, void*) {
    if (GuestFlat::HandleAccessViolation(info->si_addr, false)) return;
    siglongjmp(g_jump, kFault);
}

template <typename F>
Result Run(F&& access) {
    volatile uint64_t value = 0;
    if (const int code = sigsetjmp(g_jump, 1)) return {static_cast<Outcome>(code), 0};
    try {
        value = access();
    } catch (const Memory::AccessViolation& e) {
        return {kThrow, e.address()};
    }
    return {kOk, value};
}

long g_checks = 0;
long g_failures = 0;
void Check(bool ok, const char* what, uint32_t address) {
    ++g_checks;
    if (ok) return;
    if (++g_failures <= 40) std::printf("FAIL %s at 0x%08X\n", what, address);
}

FILE* g_trace = nullptr;
void Trace(const Result& r) {
    if (g_trace == nullptr) return;
    std::fwrite(&r.outcome, 1, 1, g_trace);
    std::fwrite(&r.value, 1, 8, g_trace);
}

template <typename T> uint64_t Bits(T value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(value));
    return bits;
}

// A load the checked path rejects may fault or, for an address that folds onto RAM, read that RAM.
// Either is contained; anything the checked path accepts must be identical.
void CheckRead(const char* what, uint32_t address, const Result& checked, const Result& flat) {
    Trace(checked.outcome == kOk ? flat : checked);
    if (checked.outcome == kOk || !kWindow) Check(checked == flat, what, address);
    else Check(flat.outcome == kFault || flat.outcome == kThrow || flat.outcome == kOk, what, address);
}

void Reads(uint32_t a) {
    const Result r8 = Run([&] { return Memory::Read8(a); });
    const Result r16 = Run([&] { return Memory::Read16(a); });
    const Result r32 = Run([&] { return Memory::Read32(a); });
    const Result r64 = Run([&] { return Memory::Read64(a); });
    Trace(r8); Trace(r16); Trace(r32); Trace(r64);
    CheckRead("read8", a, r8, Run([&] { return MemoryInline::FlatRead8(a); }));
    CheckRead("read16", a, r16, Run([&] { return MemoryInline::FlatRead16(a); }));
    if (a != 0xCD0000C0u) // the translator sends constant MMIO loads to Memory::Read32
        CheckRead("read32", a, r32, Run([&] { return MemoryInline::FlatRead32(a); }));
    CheckRead("readf64", a, r64, Run([&] { return Bits(MemoryInline::FlatReadFloat64(a)); }));
    const Result pair = Run([&] { return Bits(PpcLoadPairPsqFloatFastInline(a)); });
    const Result pairBits = Run([&] { return Bits(PpcBitCastToDoubleInline(
        PpcLoadPairPsqFloatBitsPackedInline(Memory::Read64(a)))); });
    CheckRead("psq pair", a, pairBits, pair);
    if (a != 0xCD0000C0u) CheckRead("psq u16", a,
              Run([&] { const uint32_t v = Memory::Read32(a); return uint64_t((v >> 16) ^ (v & 0xFFFF)); }),
              Run([&] { const auto p = PpcReadPairPsqInline<uint16_t>(a); return uint64_t(p.first ^ p.second); }));
    for (const uint32_t length : {4u, 28u, 96u, 4096u, 5000u, 0x100000u}) {
        const Result first = Run([&] { return Memory::Read8(a); });
        const uint32_t last = a + length - 1;
        const Result end = Run([&] { return Memory::Read8(last); });
        uint8_t* host = MemoryInline::ResolveRangeHost(a, 0, length, true, false);
        Check(host == nullptr || last >= a, "range wraps", a);
        CheckRead("range first", a, first, Run([&] { return MemoryInline::ReadResolved8(host, 0, a); }));
        // A range that starts outside RAM is a wild pointer; only its contained failure matters.
        if (kWindow && first.outcome != kOk) { Trace(end); continue; }
        CheckRead("range last", a, end, Run([&] { return MemoryInline::ReadResolved8(host, length - 1, last); }));
    }
}

// Runs a store twice from the same memory: through the checked path, then through `flat`.
template <typename T, typename C, typename F>
void Store(const char* what, uint32_t a, bool ramOnly, C&& checked, F&& flat) {
    alignas(8) uint8_t before[24] = {}, after[24] = {}, got[24] = {};
    const bool ram = Memory::Contains(a, sizeof(T));
    const uint32_t lo = ram && Memory::Contains(a - 8, 24) ? a - 8 : a;
    const size_t span = lo == a ? sizeof(T) : 24;
    if (ramOnly && !ram) return;
    uint8_t* host = ram ? Memory::GetPointer(lo, span) : nullptr;
    if (ram) std::memcpy(before, host, span);
    g_fifo = 0;
    const Result want = Run(checked);
    const uint64_t wantFifo = g_fifo;
    if (ram) { std::memcpy(after, host, span); std::memcpy(host, before, span); }
    g_fifo = 0;
    const Result have = Run(flat);
    if (ram) std::memcpy(got, host, span);
    // The stack stores never apply the executable-write guard in the window (memory_access.h).
    if (!(kWindow && ramOnly && want.outcome == kForbidden)) {
        Check(want == have && wantFifo == g_fifo, what, a);
        if (ram) Check(std::memcmp(after, got, span) == 0, what, a);
    } else {
        std::memcpy(host, before, span);
    }
    Trace(want);
    Trace({kOk, wantFifo});
    const bool unguarded = kWindow && ramOnly && want.outcome == kForbidden;
    if (ram) Trace({kOk, Bits(*reinterpret_cast<uint64_t*>(unguarded ? before : got))});
}

void Writes(uint32_t a, uint32_t seed) {
    const uint32_t v = seed * 2654435761u;
    const uint64_t v64 = (uint64_t(v) << 32) | ~v;
    const double f = static_cast<double>(static_cast<int32_t>(v)) * 0.37;
    using namespace MemoryInline;
    Store<uint8_t>("write8", a, false, [&] { Memory::Write8(a, uint8_t(v)); return 0; }, [&] { FlatWrite8(a, uint8_t(v)); return 0; });
    Store<uint16_t>("write16", a, false, [&] { Memory::Write16(a, uint16_t(v)); return 0; }, [&] { FlatWrite16(a, uint16_t(v)); return 0; });
    Store<uint32_t>("write32", a, false, [&] { Memory::Write32(a, v); return 0; }, [&] { FlatWrite32(a, v); return 0; });
    Store<uint32_t>("writef32", a, false, [&] { Memory::WriteFloat32(a, f); return 0; }, [&] { FlatWriteFloat32(a, f); return 0; });
    Store<uint64_t>("writef64", a, false, [&] { Memory::WriteFloat64(a, f); return 0; }, [&] { FlatWriteFloat64(a, f); return 0; });
    Store<uint64_t>("psq pair", a, false,
        [&] { Memory::Write64(a, PpcStorePairPsqFloatBitsPackedInline(v64)); return 0; },
        [&] { PpcStorePairPsqFloatFastInline(a, PpcBitCastToDoubleInline(v64)); return 0; });
    Store<uint16_t>("psq u8", a, false, [&] { PpcStorePairPsqU8Scale61Fallback(a, 1.5); return 0; },
        [&] { PpcStorePairPsqU8Scale61FastInline(a, 1.5); return 0; });
    Store<uint32_t>("psq s16", a, false,
        [&] { Memory::Write32(a, (uint32_t(uint16_t(v)) << 16) | uint16_t(~v)); return 0; },
        [&] { PpcWritePairPsqInline<uint16_t>(a, uint16_t(v), uint16_t(~v)); return 0; });
    Store<uint8_t>("ram8", a, true, [&] { Memory::Write8(a, uint8_t(v)); return 0; }, [&] { FlatWriteRam8(a, uint8_t(v)); return 0; });
    Store<uint16_t>("ram16", a, true, [&] { Memory::Write16(a, uint16_t(v)); return 0; }, [&] { FlatWriteRam16(a, uint16_t(v)); return 0; });
    Store<uint32_t>("ram32", a, true, [&] { Memory::Write32(a, v); return 0; }, [&] { FlatWriteRam32(a, v); return 0; });
    Store<uint32_t>("ramf32", a, true, [&] { Memory::WriteFloat32(a, f); return 0; }, [&] { FlatWriteRamFloat32(a, f); return 0; });
    Store<uint64_t>("ramf64", a, true, [&] { Memory::WriteFloat64(a, f); return 0; }, [&] { FlatWriteRamFloat64(a, f); return 0; });
    for (const uint32_t length : {4u, 28u, 96u, 4096u, 5000u}) {
        const uint32_t last = a + length - 1;
        uint8_t* host = ResolveRangeHost(a, 0, length, (seed & 1) != 0, true);
        // A resolved store range must be entirely plain RAM; without one the accesses take the checked path.
        bool plain = host == nullptr || (last >= a && Memory::Contains(a, length) && Memory::GetPointer(a, length) == host);
        for (uint32_t page = a >> 12; host != nullptr && plain && page <= last >> 12; ++page)
            plain = RecompMod::g_executableWriteGuardPages[page].load() == 0;
        Check(plain, "store range", a);
        Store<uint32_t>("range store", last - 3, false, [&] { Memory::Write32(last - 3, v); return 0; },
                        [&] { WriteResolved32(host, length - 4, last - 3, v); return 0; });
    }
}

void Mirrors() {
    for (const uint32_t offset : {0x00001234u, 0x00345678u, 0x017FFFF0u, 0x10000000u, 0x12345670u, 0x17FFFFF8u}) {
        MemoryInline::FlatWrite32(0x80000000u + offset, offset ^ 0xA5A5A5A5u);
        for (const uint32_t base : {0x00000000u, 0x80000000u, 0xC0000000u}) {
            Check(MemoryInline::FlatRead32(base + offset) == (offset ^ 0xA5A5A5A5u), "mirror", base + offset);
            Check(Memory::Read32(base + offset) == (offset ^ 0xA5A5A5A5u), "mirror (checked)", base + offset);
        }
    }
}
} // namespace

extern "C" {
void GX_HLE_FIFO_WriteFloat(float v) { g_fifo = g_fifo * 31 + Bits(v) + 1; }
void GX_HLE_FIFO_Write32(uint32_t v) { g_fifo = g_fifo * 31 + v + 2; }
void GX_HLE_FIFO_Write16(uint16_t v) { g_fifo = g_fifo * 31 + v + 3; }
void GX_HLE_FIFO_Write8(uint8_t v) { g_fifo = g_fifo * 31 + v + 4; }
void GX_HLE_FIFO_WriteBurst(const uint8_t*, uint32_t) {}
}
extern "C" const uint8_t kMkwGuestRegion = 0;  // PAL
// Host seams of memory.cpp and recomp_mod_loader.cpp.

void SystemBridge::DumpCpuState(const CpuContext*) {}
void ShowRuntimeFatalPopup(std::string_view, std::string_view) noexcept { siglongjmp(g_jump, kForbidden); }

int main(int argc, char** argv) {
    if (argc > 1) g_trace = std::fopen(argv[1], "wb");
    // Bad accesses are expected by the thousand here; their reports are not interesting.
    std::freopen("/dev/null", "w", stderr);
    std::cerr.setstate(std::ios::failbit);

    if (argc > 2 && std::strcmp(argv[2], "no-space") == 0) {
        try {
            Memory::Init(Memory::Config::WiiDefaults());
        } catch (const std::exception& e) {
            std::printf("refused: %s\n", e.what());
            return 0;
        }
        std::printf("started\n");
        return 1;
    }

    CpuContextScope context(&g_cpu);
    AddressSpaceProbe::GapStats gaps(0x1000);
    gaps.AddRegion(0x1000, 0x1000);
    gaps.AddRegion(0x4000, 0x2000);
    gaps.AddRegion(0x5000, 0x800);  // inside the previous one
    gaps.AddGapUntil(0x9000);
    Check(gaps.total == 0x5000 && gaps.largest == 0x3000 && gaps.largestStart == 0x6000 && gaps.regions == 3,
          "address space gaps", 0);

    struct sigaction action{};
    action.sa_sigaction = OnFault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);

    // As in the game: code ranges exist before the memory does, and one arrives afterwards (a mod).
    RecompMod::RegisterExecutableRange(0x80004000u, 0x80006460u, ".init");
    RecompMod::RegisterExecutableRange(0x800072C0u, 0x80244DE0u, ".text");
    RecompMod::RegisterExecutableRange(0x805103B4u, 0x8088F400u, "StaticR.rel .text");
    Memory::Init(Memory::Config::WiiDefaults());
    RecompMod::RegisterExecutableRange(0x81801000u, 0x81803800u, "overlay code");

    std::vector<uint32_t> edges = {
        0x00000000u, 0x01800000u, 0x01A00000u, 0x10000000u, 0x18000000u, 0x20000000u, 0x20101000u,
        0x20200000u, 0x3FFFFFF8u, 0x40000000u, 0x7FFFFFF8u, 0x80000000u, 0x80004000u, 0x80006460u,
        0x80007000u, 0x800072C0u, 0x80244DE0u, 0x80245000u, 0x80300000u, 0x805103B4u, 0x80510000u,
        0x8088F400u, 0x80890000u, 0x80900000u, 0x81800000u, 0x81801000u, 0x81803800u, 0x81804000u,
        0x81A00000u, 0x90000000u, 0x90100000u, 0x98000000u, 0xA0000000u, 0xC0000000u, 0xC0004000u,
        0xC0245000u, 0xC1800000u, 0xCC000000u, 0xCC008000u, 0xCC008100u, 0xCD0000C0u, 0xCE000000u,
        0xD0000000u, 0xD8000000u, 0xE0000000u, 0xE0004000u, 0xE0100000u, 0xE0101000u, 0xE0104000u,
        0xFFFFFFF8u};
    // Give every region distinct contents first.
    for (const uint32_t base : {0x80000000u, 0x81800000u, 0x90000000u, 0xE0000000u}) {
        const size_t size = base == 0x80000000u ? Memory::kMem1Size : base == 0x81800000u ? 0x200000u
                          : base == 0x90000000u ? 0x400000u : 0x101000u;
        uint8_t* host = Memory::GetPointer(base, size);
        for (size_t i = 0; i < size; ++i) host[i] = uint8_t((i * 131) ^ (i >> 9) ^ (base >> 21));
    }
    uint32_t seed = 1;
    const auto visit = [&](uint32_t a) { Trace({kVisit, a}); Reads(a); Writes(a, ++seed); };
    for (const uint32_t edge : edges)
        for (int32_t d = -18; d <= 18; ++d) visit(edge + static_cast<uint32_t>(d));
    // Every 4 KiB page end near code, and random addresses in every region and in all 32 bits.
    for (uint32_t page = 0x80000000u; page < 0x80010000u; page += 0x1000u)
        for (uint32_t d = 0xFF8u; d < 0x1004u; ++d) visit(page + d);
    std::srand(7);
    const auto random = [] { return (uint32_t(std::rand()) << 16) ^ uint32_t(std::rand()); };
    for (int i = 0; i < 2000; ++i) {
        visit(random());
        visit(0x80000000u + random() % 0x01800000u);
        visit(0xC0000000u + random() % 0x01800000u);
        visit(0x90000000u + random() % 0x08000000u);
        visit(0xE0000000u + random() % 0x00104000u);
        visit(0xCC000000u + random() % 0x02000000u);
        visit(random() % 0x18000000u);
    }
    Mirrors();

    // The base REL's loader may write its own code; the same store must pass through the window build.
    g_cpu.lr = 0x801A6100u;
    Store<uint32_t>("REL loader store", 0x80520000u, false, [&] { Memory::Write32(0x80520000u, 0x4E800020u); return 0; },
                    [&] { MemoryInline::FlatWrite32(0x80520000u, 0x4E800020u); return 0; });
    Check(Memory::Read32(0x80520000u) == 0x4E800020u, "REL loader store landed", 0x80520000u);
    g_cpu.lr = 0;
    Check(Run([&] { MemoryInline::FlatWrite32(0x80520000u, 0); return 0; }).outcome == kForbidden, "code patch reported", 0x80520000u);
    Check(!Memory::TryWrite32(0x40000000u, 1), "TryWrite32 reports a bad address", 0x40000000u);
    uint32_t ignored = 0;
    Check(!Memory::TryRead32(0x40000000u, ignored), "TryRead32 reports a bad address", 0x40000000u);

    // Where wild loads must end: a fault, never host memory.
    if (kWindow) {
        for (const uint32_t wild : {0x0C003000u, 0xCC003000u, 0x3F800000u, 0x7F800000u, 0xBF800000u, 0xFFFFFFFCu, 0x18000000u, 0xE0200000u}) {
            const Outcome o = Run([&] { return MemoryInline::FlatRead32(wild); }).outcome;
            Check(o == kFault || o == kThrow, "wild load stopped", wild);
        }
    }
    uint64_t digest = 0;
    for (const uint32_t base : {0x80000000u, 0x81800000u, 0x90000000u, 0xE0000000u}) {
        const size_t size = base == 0x80000000u ? Memory::kMem1Size : base == 0x81800000u ? 0x200000u
                          : base == 0x90000000u ? Memory::kMem2Size : 0x101000u;
        const uint8_t* host = Memory::GetPointer(base, size);
        for (size_t i = 0; i < size; ++i) digest = digest * 1099511628211ull + host[i];
    }
    Trace({kOk, digest});
    if (g_trace) std::fclose(g_trace);
    std::printf("%ld checks, %ld failures, memory digest %016llx\n", g_checks, g_failures,
                static_cast<unsigned long long>(digest));
    return g_failures != 0;
}
