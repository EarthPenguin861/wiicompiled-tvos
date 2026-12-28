// The MKW_FAST_SINGLES helpers against the forms they replace, bit for bit, with NI (FPCR.FZ) on and off.
// Without arguments a stride covers every lane pattern class; "full" runs all 2^32 single-precision values.
#include "guest_abi/guest_abi.h"
#include "guest_abi/memory_access.h"
#include "isa/ppc_isa_float.h"
#include "isa/ppc_isa_quantized.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#if !defined(__aarch64__)
int main() { std::puts("AArch64 only"); return 0; }
#else
namespace {
long g_checks = 0, g_failures = 0;

template <typename To, typename From> To Cast(From from) {
    To to; static_assert(sizeof(to) == sizeof(from)); std::memcpy(&to, &from, sizeof(to)); return to;
}
void Same(uint64_t want, uint64_t have, const char* what, uint64_t input) {
    ++g_checks;
    if (want != have && ++g_failures <= 20)
        std::printf("%s: input %016llx want %016llx have %016llx\n", what, (unsigned long long)input,
                    (unsigned long long)want, (unsigned long long)have);
}

void SetFz(bool on) {
    uint64_t fpcr; __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    fpcr = on ? fpcr | (1u << 24) : fpcr & ~uint64_t(1u << 24);
    __asm__ __volatile__("msr fpcr, %0" :: "r"(fpcr));
}

// The forms before MKW_FAST_SINGLES.
[[gnu::noinline]] float OldForceSingle(double value, double threshold) {
    const float64x1_t v = vdup_n_f64(value);
    const uint64x1_t signMask = vdup_n_u64(0x8000000000000000ULL);
    const float64x1_t magnitude = vreinterpret_f64_u64(vbic_u64(vreinterpret_u64_f64(v), signMask));
    const uint64x1_t flush = vclt_f64(magnitude, vdup_n_f64(threshold));
    const uint64x1_t kept = vbsl_u64(flush, vand_u64(vreinterpret_u64_f64(v), signMask), vreinterpret_u64_f64(v));
    return static_cast<float>(vget_lane_f64(vreinterpret_f64_u64(kept), 0));
}
[[gnu::noinline]] uint32_t OldStoreSingle(uint64_t bits) {  // general stfs conversion
    const uint32_t exp = static_cast<uint32_t>((bits >> 52) & 0x7ff);
    if (exp > 896 || (bits & 0x7fffffffffffffffULL) == 0)
        return static_cast<uint32_t>(((bits >> 32) & 0xc0000000) | ((bits >> 29) & 0x3fffffff));
    if (exp >= 874) {
        uint32_t t = static_cast<uint32_t>(0x80000000 | ((bits & 0x000FFFFFFFFFFFFFULL) >> 21));
        t = t >> (905 - exp);
        return t | static_cast<uint32_t>((bits >> 32) & 0x80000000);
    }
    return static_cast<uint32_t>(((bits >> 32) & 0xc0000000) | ((bits >> 29) & 0x3fffffff));
}
uint32_t OldLoadLane(uint32_t b) { return (b & 0x7fffffffu) > 0x7f800000u ? b | 0x00400000u : b; }
uint32_t OldStoreLane(uint32_t b) {
    if ((b & 0x7fffffffu) < 0x00800000u) return b & 0x80000000u;
    return OldLoadLane(b);
}

void Doubles(uint64_t bits, double threshold) {
    const double v = Cast<double>(bits);
    Same(Cast<uint32_t>(OldForceSingle(v, threshold)), Cast<uint32_t>(PpcForceSingleValueInline(v)), "force single", bits);
    Same(Cast<uint64_t>(PpcForce25BitExactInline(v)), Cast<uint64_t>(PpcForce25BitInline(v)), "force 25 bit", bits);
    Same(OldStoreSingle(bits), MemoryInline::ConvertPpcDoubleToSingleBits(v), "stfs", bits);
}

void Single(uint32_t bits, double threshold) {
    float f = Cast<float>(bits);
    __asm__ __volatile__("" : "+w"(f));
    double wide = f;
    __asm__ __volatile__("" : "+w"(wide));
    const uint32_t want = OldStoreSingle(Cast<uint64_t>(wide));
    // As translated code has it: the compiler sees the widening.
    Same(want, MemoryInline::ConvertPpcDoubleToSingleBits(static_cast<double>(f)), "stfs of a single", bits);
    // The shortcut's own claim, for compilers that never prove it.
    const uint32_t magnitude = bits << 1;
    if (magnitude - 0x01000000u <= 0xFE000000u || magnitude == 0u) Same(want, bits, "stfs shortcut", bits);
    Same(Cast<uint64_t>(PpcForce25BitExactInline(wide)), Cast<uint64_t>(wide), "25 bit shortcut", bits);
    Same(Cast<uint64_t>(wide), Cast<uint64_t>(PpcForce25BitInline(static_cast<double>(f))), "25 bit of a single", bits);

    // frsp of a value the compiler sees was a float: plain, negated, absolute, and on one arm of a branch.
    const auto rounded = [&](double d) { return OldForceSingle(d, threshold); };
    Same(Cast<uint32_t>(rounded(wide)), Cast<uint32_t>(PpcRequantizeSingleInline(f)), "requantize", bits);
    Same(Cast<uint32_t>(rounded(wide)), Cast<uint32_t>(PpcForceSingleValueInline(static_cast<double>(f))), "frsp of a single", bits);
    Same(Cast<uint32_t>(rounded(-wide)), Cast<uint32_t>(PpcForceSingleValueInline(-static_cast<double>(f))), "frsp of -single", bits);
    Same(Cast<uint32_t>(rounded(std::fabs(wide))), Cast<uint32_t>(PpcForceSingleValueInline(std::fabs(static_cast<double>(f)))),
         "frsp of |single|", bits);
    const double mixed = (bits & 0x100u) != 0 ? static_cast<double>(f) : wide * 0.3;
    double opaque = mixed;
    __asm__ __volatile__("" : "+w"(opaque));
    const double have = static_cast<double>(PpcForceSingleValueInline(mixed));
    const double wanted = static_cast<double>(rounded(opaque));
    Same(Cast<uint64_t>(wanted), Cast<uint64_t>(have), "frsp on one arm", bits);
    Same(OldStoreSingle(Cast<uint64_t>(wanted)), MemoryInline::ConvertPpcDoubleToSingleBits(have), "frsp and stfs", bits);

    const uint32_t other = bits * 2654435761u ^ 0x7fa00001u;
    uint8_t host[8];
    const uint64_t big = __builtin_bswap64((uint64_t(bits) << 32) | other);
    std::memcpy(host, &big, 8);
    const uint64_t pair = (uint64_t(bits) << 32) | other;
    Same((uint64_t(OldLoadLane(bits)) << 32) | OldLoadLane(other),
         Cast<uint64_t>(PpcLoadPairPsqFloatFromHostInline(host)), "psq_l pair", pair);
    PpcStorePairPsqFloatToHostInline(host, Cast<double>(pair));
    uint64_t stored; std::memcpy(&stored, host, 8);
    Same((uint64_t(OldStoreLane(bits)) << 32) | OldStoreLane(other), __builtin_bswap64(stored), "psq_st pair", pair);
    Same(PpcConvertToSingleFTZInline(Cast<uint64_t>(wide)), PpcStoreSinglePsqFloatBitsInline(Cast<double>(pair)),
         "psq_st single", pair);
}

// One operation in single precision against the same in double, then rounded: what the compiler may
// turn PpcForceSingleValueInline(widened op widened) into.
void Operations(uint32_t x, uint32_t y, double threshold) {
    float a = Cast<float>(x), b = Cast<float>(y);
    __asm__ __volatile__("" : "+w"(a), "+w"(b));
    if (a != a || b != b) return;  // NaN payload choice is the documented exception
    const double da = a, db = b;
    const auto check = [&](float fast, double slow, const char* what) {
        __asm__ __volatile__("" : "+w"(fast), "+w"(slow));
        Same(Cast<uint32_t>(OldForceSingle(slow, threshold)), Cast<uint32_t>(fast), what, (uint64_t(x) << 32) | y);
    };
    check(a + b, da + db, "fadds"); check(a - b, da - db, "fsubs");
    check(a * b, da * db, "fmuls"); check(a / b, da / db, "fdivs");
}
} // namespace

int main(int argc, char** argv) {
    const uint32_t stride = argc > 1 && std::strcmp(argv[1], "full") == 0 ? 1u : 1021u;
    for (uint32_t scale = 1; scale < 64; ++scale) {
        const int exponent = scale < 32u ? int(scale) : int(scale) - 64;
        Same(Cast<uint32_t>(std::ldexp(1.0f, exponent)), Cast<uint32_t>(PpcPsqScaleFactorInline<false>(scale)), "scale", scale);
        Same(Cast<uint32_t>(std::ldexp(1.0f, -exponent)), Cast<uint32_t>(PpcPsqScaleFactorInline<true>(scale)), "inverse scale", scale);
    }
    for (const bool ni : {false, true}) {
        SetFz(ni);
        const double threshold = ni ? 0x1p-126 : 0.0;
        uint64_t random = 88172645463325252ull;
        const auto next = [&] { random ^= random << 13; random ^= random >> 7; random ^= random << 17; return random; };
        // Every double exponent, with the mantissas where rounding and the flush change their answer.
        for (uint64_t exponent = 0; exponent < 0x800; ++exponent)
            for (const uint64_t sign : {0ull, 1ull << 63})
                for (int edge = 0; edge < 53; ++edge)
                    for (int d = -2; d <= 2; ++d) {
                        const uint64_t low = ((edge == 52 ? 0 : 1ull << edge) + uint64_t(int64_t(d))) & 0xFFFFFFFFFFFFFull;
                        Doubles(sign | exponent << 52 | low, threshold);
                        Doubles(sign | exponent << 52 | (~low & 0xFFFFFFFFFFFFFull), threshold);
                    }
        for (int i = 0; i < 20000000; ++i) {
            const uint64_t bits = next();
            Doubles(bits, threshold);
            Doubles((bits & 0x800FFFFFFFFFFFFFull) | (uint64_t(860 + bits % 50) << 52), threshold);
            const uint64_t pair = next();
            Operations(uint32_t(pair), uint32_t(pair >> 32), threshold);
            // Results around the smallest normal: exponents that add up to about -126.
            const uint32_t ea = 1 + uint32_t(bits >> 40) % 126, eb = 126 - ea + uint32_t(bits >> 50) % 4;
            Operations((uint32_t(pair) & 0x807FFFFFu) | ea << 23, (uint32_t(pair >> 32) & 0x807FFFFFu) | eb << 23, threshold);
            Operations((uint32_t(pair) & 0x807FFFFFu) | (1 + ea % 4) << 23, (uint32_t(pair >> 32) & 0x807FFFFFu) | (1 + eb % 4) << 23, threshold);
            Operations((uint32_t(pair) & 0x807FFFFFu) | (1 + ea % 100) << 23, (uint32_t(pair >> 32) & 0x807FFFFFu) | (126 + ea % 100 + eb % 4) << 23, threshold);
        }
        for (uint64_t bits = 0; bits < (1ull << 32); bits += stride) Single(uint32_t(bits), threshold);
        SetFz(false);
    }
    std::printf("%ld checks, %ld failures\n", g_checks, g_failures);
    return g_failures != 0;
}
#endif
