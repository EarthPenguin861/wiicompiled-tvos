// math_natives.cpp - native versions of the SDK's hottest paired-single matrix routines.
//
// PSMTXConcat and PSMTXMultVec are called from the game thread several thousand times a frame
// (build 59 2P race profile: about 1.3% of the game thread's time between them). Their
// translations keep every paired register in the CpuContext and save/restore f14, f15 and f31
// through the guest stack. These natives perform the same instruction sequence (disassembled
// from RMCP01 main.dol at 0x80199D64 and 0x8019A91C) through the same runtime helpers the
// translator emits for each instruction (PPC_PsMuls0, PPC_PsMadds0/1, PPC_PsMul, PPC_PsMadd,
// PPC_PsSum0 and the quantized float load/store helpers), in the same order, with the values in
// host registers. The file is compiled with the translated code's floating-point policy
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

double LoadPair(uint32_t address) { return PpcLoadPairPsqFloatFastInline(address); }
double LoadSingle(uint32_t address) { return PpcLoadSinglePsqFloatFastInline(address); }

uint64_t Bits(double value) {
    uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// --- PSMTXConcat(a = r3, b = r4, ab = r5) --------------------------------------------------------

struct ConcatResult {
    std::array<double, 6> pairs;  // stored at ab + 0x00, 0x08, 0x10, 0x18, 0x20, 0x28
};

ConcatResult ComputeConcat(uint32_t a, uint32_t b) {
    // Loads, in the original's order (all of them precede the first store).
    const double f0 = LoadPair(a + 0x00);
    const double f6 = LoadPair(b + 0x00);
    const double f7 = LoadPair(b + 0x08);
    const double f8 = LoadPair(b + 0x10);
    double f12 = PPC_PsMuls0(f6, f0);
    const double f2a = LoadPair(a + 0x10);
    double f13 = PPC_PsMuls0(f7, f0);
    const double f31 = LoadPair(kConcatUnit01);
    double f14 = PPC_PsMuls0(f6, f2a);
    const double f9 = LoadPair(b + 0x18);
    double f15 = PPC_PsMuls0(f7, f2a);
    const double f1 = LoadPair(a + 0x08);
    f12 = PPC_PsMadds1(f8, f0, f12);
    const double f3 = LoadPair(a + 0x18);
    f14 = PPC_PsMadds1(f8, f2a, f14);
    const double f10 = LoadPair(b + 0x20);
    f13 = PPC_PsMadds1(f9, f0, f13);
    const double f11 = LoadPair(b + 0x28);
    f15 = PPC_PsMadds1(f9, f2a, f15);
    const double f4 = LoadPair(a + 0x20);
    const double f5 = LoadPair(a + 0x28);
    f12 = PPC_PsMadds0(f10, f1, f12);
    f13 = PPC_PsMadds0(f11, f1, f13);
    f14 = PPC_PsMadds0(f10, f3, f14);
    f15 = PPC_PsMadds0(f11, f3, f15);
    double f2 = PPC_PsMuls0(f6, f4);
    f13 = PPC_PsMadds1(f31, f1, f13);
    double f0b = PPC_PsMuls0(f7, f4);
    f15 = PPC_PsMadds1(f31, f3, f15);
    f2 = PPC_PsMadds1(f8, f4, f2);
    f0b = PPC_PsMadds1(f9, f4, f0b);
    f2 = PPC_PsMadds0(f10, f5, f2);
    f0b = PPC_PsMadds0(f11, f5, f0b);
    f0b = PPC_PsMadds1(f31, f5, f0b);
    return ConcatResult{{f12, f13, f14, f15, f2, f0b}};
}

void StoreConcat(uint32_t ab, const ConcatResult& r) {
    // Store order of the original: 0x00, 0x10, 0x08, 0x18, 0x20, 0x28.
    PpcStorePairPsqFloatFastInline(ab + 0x00, r.pairs[0]);
    PpcStorePairPsqFloatFastInline(ab + 0x10, r.pairs[2]);
    PpcStorePairPsqFloatFastInline(ab + 0x08, r.pairs[1]);
    PpcStorePairPsqFloatFastInline(ab + 0x18, r.pairs[3]);
    PpcStorePairPsqFloatFastInline(ab + 0x20, r.pairs[4]);
    PpcStorePairPsqFloatFastInline(ab + 0x28, r.pairs[5]);
}

// The 8 bytes psq_st (qr0, pair) writes for a value: the same packing PpcStorePairPsqFloatFastInline
// uses on its Memory::Write64 path.
uint64_t PairStoreBits(double value) { return PpcStorePairPsqFloatBitsPackedInline(Bits(value)); }

// The 4 bytes psq_st (qr0, single) writes: ps0 as a single, as PpcStoreSinglePsqFloatFastInline does.
uint32_t SingleStoreBits(double value) {
    return PpcConvertToSingleFTZInline(PpcBitCastToU64Inline(static_cast<double>(PpcGetPs0Inline(value))));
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
MultVecResult RunMultVec(const CpuContext* ctx, uint32_t m, uint32_t src, uint32_t dst, bool store) {
    const double f0 = LoadPair(src + 0x00);
    const double f2 = LoadPair(m + 0x00);
    const double f1 = LoadSingle(src + 0x08);
    const double f4 = PPC_PsMul(f2, f0);
    const double f3 = LoadPair(m + 0x08);
    const double f5 = PPC_PsMadd(f3, f1, f4);
    const double f8 = LoadPair(m + 0x10);
    // ps_sum0 f6, f5, f6, f5: ps0 = f5.ps0 + f5.ps1; ps1 = the caller's f6.ps1 (never stored).
    const double f6 = PPC_PsSum0(f5, f5, ctx->fpr[6].d);
    const double f9 = LoadPair(m + 0x18);
    const double f10 = PPC_PsMul(f8, f0);
    if (store) {
        PpcStoreSinglePsqFloatFastInline(dst + 0x00, f6);
    }
    const double f11 = PPC_PsMadd(f9, f1, f10);
    const double f2b = LoadPair(m + 0x20);
    const double f12 = PPC_PsSum0(f11, f11, ctx->fpr[12].d);
    const double f3b = LoadPair(m + 0x28);
    const double f4b = PPC_PsMul(f2b, f0);
    if (store) {
        PpcStoreSinglePsqFloatFastInline(dst + 0x04, f12);
    }
    const double f5b = PPC_PsMadd(f3b, f1, f4b);
    const double f6b = PPC_PsSum0(f5b, f5b, f6);
    if (store) {
        PpcStoreSinglePsqFloatFastInline(dst + 0x08, f6b);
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
}
REGISTER_NATIVE_WRAPPER_AS(0x80199D64, MTX_PSMTXConcat_80199d64, "MTX_PSMTXConcat_80199d64");

extern "C" void MTX_PSMTXMultVec_8019a91c(CpuContext* ctx) {
    if (GetMode() == Mode::Off || g_multVec.disabled.load(std::memory_order_relaxed) ||
        !UsesFloatGqr0(ctx) || HasTranslationOverlay<0x8019A91C>()) {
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
    if (ShouldVerify(g_multVec)) {
        const MultVecResult result = RunMultVec(ctx, m, src, dst, false);
        MKW_GUEST_NEXT(8019A91C)(ctx);
        RecordVerification(g_multVec, MultVecMatches(dst, result), dst);
        return;
    }
    RunMultVec(ctx, m, src, dst, true);
}
REGISTER_NATIVE_WRAPPER_AS(0x8019A91C, MTX_PSMTXMultVec_8019a91c, "MTX_PSMTXMultVec_8019a91c");
