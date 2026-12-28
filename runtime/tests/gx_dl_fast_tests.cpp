// Standalone: c++ -std=c++20 -O2 -DXXH_INLINE_ALL -I<dir of xxhash.h> -Iruntime/src/hle/gx
//             runtime/tests/gx_dl_fast_tests.cpp        (argument "bench": also time the hash)
#include "gx_dl_fast.h"

#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <set>
#include <vector>

namespace {

struct Fmt { // same shape as gx_internal.h's VtxAttrFmt, padding included
    int32_t cnt = 0;
    int32_t type = 0;
    uint8_t frac = 0;
};
struct State {
    int32_t desc[26]{};
    Fmt fmt[8][26]{};
};

uint64_t Hash(const State& s) { return GxDlFast::LayoutHash(s.desc, s.fmt); }

// The hash it replaced.
uint64_t OldHash(const State& s) {
    uint64_t hash = 1469598103934665603ull;
    const auto mix = [&](uint32_t v) { hash = (hash ^ v) * 1099511628211ull; };
    for (int32_t d : s.desc) mix(static_cast<uint32_t>(d));
    for (const auto& row : s.fmt) {
        for (const Fmt& f : row) { mix(f.cnt); mix(f.type); mix(f.frac); }
    }
    return hash;
}

void TestLayoutHash() {
    State a, b;
    // Padding bytes do not count.
    std::memset(static_cast<void*>(&a), 0x00, sizeof(a));
    std::memset(static_cast<void*>(&b), 0xAB, sizeof(b));
    for (int i = 0; i < 26; ++i) b.desc[i] = 0;
    for (auto& row : b.fmt) for (Fmt& f : row) { f.cnt = 0; f.type = 0; f.frac = 0; }
    assert(Hash(a) == Hash(b));
    // Each single-field change gives a hash of its own.
    std::set<uint64_t> seen{Hash(a)};
    size_t states = 1;
    const auto check = [&] { assert(seen.insert(Hash(a)).second); ++states; };
    for (int32_t& d : a.desc) for (int v = 1; v < 4; ++v) { d = v; check(); d = 0; }
    for (auto& row : a.fmt) {
        for (Fmt& f : row) {
            for (int v = 1; v < 4; ++v) { f.cnt = v; check(); f.cnt = 0; }
            for (int v = 1; v < 8; ++v) { f.type = v; check(); f.type = 0; }
            for (int v = 1; v < 64; ++v) { f.frac = static_cast<uint8_t>(v); check(); f.frac = 0; }
        }
    }
    assert(seen.size() == states);
}

// The shortcut must always agree with reading the list again.
void TestRegisterOnly() {
    constexpr uint64_t kUntracked = ~0ull;
    struct List { uint32_t addr, nbytes; bool registerOnly; uint64_t generation; bool tracked; };
    std::mt19937 rng(7);
    auto cache = std::make_unique<GxDlFast::RegisterOnlyLists>();
    std::vector<List> lists;
    for (uint32_t i = 0; i < 4000; ++i) { // more lists than slots, some sharing an address
        const auto random = [&](uint32_t limit) { return static_cast<uint32_t>(rng() % limit); };
        lists.push_back({0x80400000u + random(3000) * 32u, 32u * (1 + random(8)), random(2) != 0, 1, random(8) != 0});
    }
    size_t shortcuts = 0, reads = 0;
    for (int step = 0; step < 2000000; ++step) {
        const uint32_t pick = rng() % 4000;
        List& list = lists[rng() % 4 ? pick % 300 : pick];
        if (rng() % 16 == 0) { // the game rewrites it
            list.registerOnly = (rng() & 1) != 0;
            ++list.generation;
        }
        const uint64_t generation = list.tracked ? list.generation * 4096 + (&list - lists.data()) : kUntracked;
        if (cache->Matches(list.addr, list.nbytes, generation, kUntracked, [&] { ++reads; return list.registerOnly; })) {
            assert(list.registerOnly);
            ++shortcuts;
        } else if (list.registerOnly) {
            cache->Remember(list.addr, list.nbytes, generation);
        }
    }
    assert(shortcuts > 100000 && reads > 0);
    GxDlFast::RegisterOnlyLists empty;
    assert(!empty.Matches(0, 32, 0, kUntracked, [] { return true; }));
}

template <class F> double NsPerCall(F&& f) {
    State s;
    uint64_t sink = 0;
    constexpr int kRuns = 200000;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < kRuns; ++i) { s.fmt[i & 7][9].frac = static_cast<uint8_t>(i); sink ^= f(s); }
    const std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
    volatile uint64_t keep = sink;
    (void)keep;
    return took.count() / kRuns;
}

} // namespace

int main(int argc, char**) {
    TestLayoutHash();
    TestRegisterOnly();
    std::puts("gx_dl_fast_tests: ok");
    if (argc > 1) std::printf("layout hash: old %.0f ns, new %.0f ns\n", NsPerCall(OldHash), NsPerCall(Hash));
    return 0;
}
