// math_natives.cpp - native versions of the SDK's hottest paired-single matrix routines.
//
// PSMTXConcat and PSMTXMultVec are called from the game thread several thousand times a frame
// (build 59 2P race profile: about 1.3% of the game thread's time between them). Their
// translations keep every paired register in the CpuContext and save/restore f14, f15 and f31
// through the guest stack. These natives perform the same instruction sequence (disassembled
// from RMCP01 main.dol at 0x80199D64 and 0x8019A91C) through the inline bodies of the runtime
// helpers the translator emits for each instruction (PPC_PsMuls0, PPC_PsMadds0/1, PPC_PsMul,
// PPC_PsMadd, PPC_PsSum0 and the quantized float load/store helpers), in the same order, with the
// values in host registers. Each matrix and vector is resolved to host memory once per call (the
// checked range resolver: one bias lookup instead of one per access); a range that does not
// resolve (MMIO, a deferred or executable page) takes the per-access fallback, as before. The file is compiled with the translated code's floating-point policy
// (MKW_PPC_SEMANTIC_RUNTIME_SOURCES), so each operation rounds exactly as it does there.
//
// Differences from the translation, all ABI-invisible: the volatile FPRs f0-f13 are not written
// back (no caller may read them after the call) and the dead guest stack slots are not written.
// Concat loads every input before the first output store. MultVec interleaves
// loads and stores in the original order to preserve matrix aliasing.
//
// Safety: the first kVerifyCalls calls of each routine also run the translation and compare the
// guest memory it wrote with the native results; any mismatch turns that native off for the rest
// of the run and logs it. GQR0 other than plain float falls back to the translation.
// MKW_MATH_NATIVES=0 turns both off; MKW_MATH_NATIVES=verify verifies every call.

#include "abi_bridge.h"
#include "guest_abi/guest_region.h"
#include "guest_function_imports.h"
#include "isa/ppc_isa_float.h"
#include "isa/ppc_isa_quantized.h"
#include "memory.h"
#include "runtime_log.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace {

constexpr uint64_t kVerifyCalls = 4096;
const uint32_t kConcatUnit01 = MKW_GADDR(80385A08);  // psq_l f31 in PSMTXConcat: the pair (0, 1)

enum class Mode { Off, Native, VerifyAll };

Mode GetMode() {
    static const Mode mode = [] {
        const char* value = std::getenv("MKW_MATH_NATIVES");
        if (value != nullptr && std::strcmp(value, "0") == 0) {
            return Mode::Off;
        }
        if (value != nullptr && std::strcmp(value, "verify") == 0) {
            return Mode::VerifyAll;
        }
        return Mode::Native;
    }();
    return mode;
}

struct NativeState {
    const char* name;
    std::atomic<bool> disabled{false};
    // Set once every check below has passed for good (native mode, no overlay, verification done), so
    // later calls test one plain flag instead of two guarded function statics and two counters.
    std::atomic<bool> trusted{false};
    std::atomic<uint64_t> verified{0};
};

NativeState g_concat{"PSMTXConcat"};
NativeState g_multVec{"PSMTXMultVec"};

// True while this call should also run the translation and compare.
bool ShouldVerify(const NativeState& state) {
    return GetMode() == Mode::VerifyAll || state.verified.load(std::memory_order_relaxed) < kVerifyCalls;
}

void RecordVerification(NativeState& state, bool same, uint32_t outAddress) {
    if (!same) {
        state.trusted.store(false, std::memory_order_relaxed);
        if (!state.disabled.exchange(true, std::memory_order_relaxed)) {
            RT_LOGF("math-native", "%s: native result differs from the translation (out 0x%08X); "
                                   "using the translation from now on\n",
                    state.name, outAddress);
        }
        return;
    }
    const uint64_t n = state.verified.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n == kVerifyCalls) {
        RT_LOGF("math-native", "%s: %llu calls matched the translation; native from now on\n", state.name,
                static_cast<unsigned long long>(n));
    }
}

bool UsesFloatGqr0(const CpuContext* ctx) {
    return ctx->gqr[0] == 0;  // psq_l/psq_st with qr0: plain big-endian floats
}

// A guest range resolved to host memory once; null when it must take the per-access fallback.
struct Range {
    uint8_t* host;
    uint32_t base;
};

Range ReadRange(uint32_t base, uint32_t length) {
    return {MemoryInline::ResolveRangeHost(base, 0, length, true, false), base};
}
Range WriteRange(uint32_t base, uint32_t length) {
    return {MemoryInline::ResolveRangeHost(base, 0, length, false, true), base};
}

double LoadPair(const Range& r, uint32_t offset) {
    return PpcLoadPairPsqFloatResolvedInline(r.host, offset, r.base + offset);
}
double LoadSingle(const Range& r, uint32_t offset) {
    return PpcLoadSinglePsqFloatResolvedInline(r.host, offset, r.base + offset);
}
void StorePair(const Range& r, uint32_t offset, double value) {
    PpcStorePairPsqFloatResolvedInline(r.host, offset, r.base + offset, value);
}
void StoreSingle(const Range& r, uint32_t offset, double value) {
    PpcStoreSinglePsqFloatResolvedInline(r.host, offset, r.base + offset, value);
}

// The helpers' inline bodies: this file has the translated code's floating-point options, so
// they round exactly as the out-of-line PPC_Ps* functions do.
inline double PsMuls0(double a, double c) { return PPC_PsMuls0Inline(a, c); }
inline double PsMadds0(double a, double c, double b) { return PPC_PsMadds0Inline(a, c, b); }
inline double PsMadds1(double a, double c, double b) { return PPC_PsMadds1Inline(a, c, b); }
inline double PsMul(double a, double c) { return PPC_PsMulInline(a, c); }
inline double PsMadd(double a, double c, double b) { return PPC_PsMaddInline(a, c, b); }
inline double PsSum0(double a, double b, double c) { return PPC_PsSum0Inline(a, b, c); }

uint64_t Bits(double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// --- PSMTXConcat(a = r3, b = r4, ab = r5) --------------------------------------------------------

struct ConcatResult {
    std::array<double, 6> pairs;  // stored at ab + 0x00, 0x08, 0x10, 0x18, 0x20, 0x28
};

ConcatResult ComputeConcat(uint32_t aAddr, uint32_t bAddr) {
    const Range a = ReadRange(aAddr, 0x30);
    const Range b = ReadRange(bAddr, 0x30);
    // Loads, in the original's order (all of them precede the first store).
    const double f0 = LoadPair(a, 0x00);
    const double f6 = LoadPair(b, 0x00);
    const double f7 = LoadPair(b, 0x08);
    const double f8 = LoadPair(b, 0x10);
    double f12 = PsMuls0(f6, f0);
    const double f2a = LoadPair(a, 0x10);
    double f13 = PsMuls0(f7, f0);
    const double f31 = LoadPair(ReadRange(kConcatUnit01, 8), 0);
    double f14 = PsMuls0(f6, f2a);
    const double f9 = LoadPair(b, 0x18);
    double f15 = PsMuls0(f7, f2a);
    const double f1 = LoadPair(a, 0x08);
    f12 = PsMadds1(f8, f0, f12);
    const double f3 = LoadPair(a, 0x18);
    f14 = PsMadds1(f8, f2a, f14);
    const double f10 = LoadPair(b, 0x20);
    f13 = PsMadds1(f9, f0, f13);
    const double f11 = LoadPair(b, 0x28);
    f15 = PsMadds1(f9, f2a, f15);
    const double f4 = LoadPair(a, 0x20);
    const double f5 = LoadPair(a, 0x28);
    f12 = PsMadds0(f10, f1, f12);
    f13 = PsMadds0(f11, f1, f13);
    f14 = PsMadds0(f10, f3, f14);
    f15 = PsMadds0(f11, f3, f15);
    double f2 = PsMuls0(f6, f4);
    f13 = PsMadds1(f31, f1, f13);
    double f0b = PsMuls0(f7, f4);
    f15 = PsMadds1(f31, f3, f15);
    f2 = PsMadds1(f8, f4, f2);
    f0b = PsMadds1(f9, f4, f0b);
    f2 = PsMadds0(f10, f5, f2);
    f0b = PsMadds0(f11, f5, f0b);
    f0b = PsMadds1(f31, f5, f0b);
    return ConcatResult{{f12, f13, f14, f15, f2, f0b}};
}

void StoreConcat(uint32_t abAddr, const ConcatResult& r) {
    // Store order of the original: 0x00, 0x10, 0x08, 0x18, 0x20, 0x28.
    const Range ab = WriteRange(abAddr, 0x30);
    StorePair(ab, 0x00, r.pairs[0]);
    StorePair(ab, 0x10, r.pairs[2]);
    StorePair(ab, 0x08, r.pairs[1]);
    StorePair(ab, 0x18, r.pairs[3]);
    StorePair(ab, 0x20, r.pairs[4]);
    StorePair(ab, 0x28, r.pairs[5]);
}

// The 8 bytes psq_st (qr0, pair) writes for a value: the same packing PpcStorePairPsqFloatFastInline
// uses on its Memory::Write64 path.
uint64_t PairStoreBits(double value) { return PpcStorePairPsqFloatBitsPackedInline(Bits(value)); }

// The 4 bytes psq_st (qr0, single) writes: ps0 as a single, as PpcStoreSinglePsqFloatFastInline does.
uint32_t SingleStoreBits(double value) {
    return PpcStoreSinglePsqFloatBitsInline(value);
}

bool ConcatMatches(uint32_t ab, const ConcatResult& r) {
    for (size_t i = 0; i < r.pairs.size(); ++i) {
        if (Memory::Read64(ab + static_cast<uint32_t>(i * 8)) != PairStoreBits(r.pairs[i])) {
            return false;
        }
    }
    return true;
}

template <uint32_t PalAddress>
bool HasTranslationOverlay() {
    // The guest registry is finalized before translated code starts running.
    static const bool hasOverlay =
        GuestFunctions::NextTranslation(GuestRegion::Address<PalAddress>()) !=
        GuestFunctions::BaseTranslation(GuestRegion::Address<PalAddress>());
    return hasOverlay;
}

// --- PSMTXMultVec(m = r3, src = r4, dst = r5) ----------------------------------------------------

struct MultVecResult {
    std::array<double, 3> values;  // ps0 stored as singles at dst + 0, 4, 8
};

// Computes and, when `store` is set, stores in the original's order. The last
// matrix row is loaded after the first store and can observe it through an alias.
MultVecResult RunMultVec(const CpuContext* ctx, uint32_t mAddr, uint32_t srcAddr, uint32_t dstAddr, bool store) {
    const Range m = ReadRange(mAddr, 0x30);
    const Range src = ReadRange(srcAddr, 0x0C);
    // Resolved even when not storing (unused then): keeps one code path.
    const Range dst = WriteRange(dstAddr, 0x0C);
    const double f0 = LoadPair(src, 0x00);
    const double f2 = LoadPair(m, 0x00);
    const double f1 = LoadSingle(src, 0x08);
    const double f4 = PsMul(f2, f0);
    const double f3 = LoadPair(m, 0x08);
    const double f5 = PsMadd(f3, f1, f4);
    const double f8 = LoadPair(m, 0x10);
    // ps_sum0 f6, f5, f6, f5: ps0 = f5.ps0 + f5.ps1; ps1 = the caller's f6.ps1 (never stored).
    const double f6 = PsSum0(f5, f5, ctx->fpr[6].d);
    const double f9 = LoadPair(m, 0x18);
    const double f10 = PsMul(f8, f0);
    if (store) {
        StoreSingle(dst, 0x00, f6);
    }
    const double f11 = PsMadd(f9, f1, f10);
    const double f2b = LoadPair(m, 0x20);
    const double f12 = PsSum0(f11, f11, ctx->fpr[12].d);
    const double f3b = LoadPair(m, 0x28);
    const double f4b = PsMul(f2b, f0);
    if (store) {
        StoreSingle(dst, 0x04, f12);
    }
    const double f5b = PsMadd(f3b, f1, f4b);
    const double f6b = PsSum0(f5b, f5b, f6);
    if (store) {
        StoreSingle(dst, 0x08, f6b);
    }
    return MultVecResult{{f6, f12, f6b}};
}

bool MultVecMatches(uint32_t dst, const MultVecResult& r) {
    for (size_t i = 0; i < r.values.size(); ++i) {
        if (Memory::Read32(dst + static_cast<uint32_t>(i * 4)) != SingleStoreBits(r.values[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

extern "C" void MTX_PSMTXConcat_80199d64(CpuContext* ctx) {
    if (g_concat.trusted.load(std::memory_order_relaxed) && UsesFloatGqr0(ctx)) [[likely]] {
        StoreConcat(ctx->gpr[5], ComputeConcat(ctx->gpr[3], ctx->gpr[4]));
        return;
    }
    if (GetMode() == Mode::Off || g_concat.disabled.load(std::memory_order_relaxed) ||
        !UsesFloatGqr0(ctx) || HasTranslationOverlay<0x80199D64>()) {
        MKW_GUEST_NEXT(80199D64)(ctx);
        return;
    }
    const uint32_t a = ctx->gpr[3];
    const uint32_t b = ctx->gpr[4];
    const uint32_t ab = ctx->gpr[5];
    const ConcatResult result = ComputeConcat(a, b);
    if (ShouldVerify(g_concat)) {
        MKW_GUEST_NEXT(80199D64)(ctx);
        RecordVerification(g_concat, ConcatMatches(ab, result), ab);
        return;
    }
    StoreConcat(ab, result);
    g_concat.trusted.store(true, std::memory_order_relaxed);
}
REGISTER_NATIVE_WRAPPER_AS(0x80199D64, MTX_PSMTXConcat_80199d64, "MTX_PSMTXConcat_80199d64");

extern "C" void MTX_PSMTXMultVec_8019a91c(CpuContext* ctx) {
    const bool trusted = g_multVec.trusted.load(std::memory_order_relaxed) && UsesFloatGqr0(ctx);
    if (!trusted && (GetMode() == Mode::Off || g_multVec.disabled.load(std::memory_order_relaxed) ||
                     !UsesFloatGqr0(ctx) || HasTranslationOverlay<0x8019A91C>())) {
        MKW_GUEST_NEXT(8019A91C)(ctx);
        return;
    }
    const uint32_t m = ctx->gpr[3];
    const uint32_t src = ctx->gpr[4];
    const uint32_t dst = ctx->gpr[5];
    // The first store can affect the final row's loads. That case is never verified, so it always
    // uses the translation. Physical addresses, so cached and uncached aliases count too.
    constexpr uint32_t kPhysicalAddressMask = 0x3FFFFFFFu;
    const uint32_t firstStore = dst & kPhysicalAddressMask;
    const uint32_t lastRow = (m + 0x20u) & kPhysicalAddressMask;
    if (firstStore < lastRow + 16u && lastRow < firstStore + 4u) [[unlikely]] {
        MKW_GUEST_NEXT(8019A91C)(ctx);
        return;
    }
    if (!trusted && ShouldVerify(g_multVec)) {
        const MultVecResult result = RunMultVec(ctx, m, src, dst, false);
        MKW_GUEST_NEXT(8019A91C)(ctx);
        RecordVerification(g_multVec, MultVecMatches(dst, result), dst);
        return;
    }
    RunMultVec(ctx, m, src, dst, true);
    if (!trusted) {
        g_multVec.trusted.store(true, std::memory_order_relaxed);
    }
}
REGISTER_NATIVE_WRAPPER_AS(0x8019A91C, MTX_PSMTXMultVec_8019a91c, "MTX_PSMTXMultVec_8019a91c");
