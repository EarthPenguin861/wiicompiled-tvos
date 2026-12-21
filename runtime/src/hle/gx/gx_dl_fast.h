#pragma once

// Two pieces of the display-list path (gx_dl.cpp) kept free of GX types so that
// runtime/tests/gx_dl_fast_tests.cpp can check them on any host.

#include <array>
#include <cstddef>
#include <cstdint>

#include <xxhash.h>

namespace GxDlFast {

// Content hash of the vertex layout (VCD types + all eight VAT rows). Every field is copied into a
// packed word first: VtxAttrFmt has padding, whose bytes must not take part in the hash.
template <class AttrType, class AttrFmt, size_t Rows, size_t Attrs>
uint64_t LayoutHash(const AttrType (&desc)[Attrs], const AttrFmt (&fmt)[Rows][Attrs]) noexcept {
    alignas(64) uint32_t words[Attrs + Rows * Attrs];
    for (size_t attr = 0; attr < Attrs; ++attr) {
        words[attr] = static_cast<uint32_t>(desc[attr]);
    }
    uint32_t* out = words + Attrs;
    for (size_t row = 0; row < Rows; ++row) {
        for (size_t attr = 0; attr < Attrs; ++attr) {
            const AttrFmt& f = fmt[row][attr];
            // Component counts and types are at most four bits wide in the hardware registers.
            *out++ = static_cast<uint32_t>(f.cnt) | (static_cast<uint32_t>(f.type) << 8) |
                     (static_cast<uint32_t>(f.frac) << 16);
        }
    }
    return static_cast<uint64_t>(XXH3_64bits(words, sizeof(words)));
}

// Remembers which lists only load registers (no draw, no CP write, no nested call). Those never
// enter the scan cache, so without this each call hashes the layout, misses the cache and walks the
// list again. The answer depends on the list's bytes alone, not on the vertex layout.
class RegisterOnlyLists {
public:
    // True when the list at (addr, nbytes) is known to be register-only. With an unchanged, tracked
    // write generation the remembered answer still holds; otherwise `isRegisterOnly` re-reads the
    // bytes. `generation` must have been sampled before the call.
    template <class Check>
    bool Matches(uint32_t addr, uint32_t nbytes, uint64_t generation, uint64_t untracked, Check&& isRegisterOnly) {
        Entry& entry = Slot(addr);
        if (entry.nbytes != nbytes || entry.addr != addr) {
            return false;
        }
        if (generation != untracked && entry.generation == generation) {
            return true;
        }
        if (isRegisterOnly()) {
            entry.generation = generation;
            return true;
        }
        entry = {};
        return false;
    }

    void Remember(uint32_t addr, uint32_t nbytes, uint64_t generation) {
        Slot(addr) = {generation, addr, nbytes};
    }

private:
    static constexpr unsigned kBits = 10;
    struct Entry {
        uint64_t generation = 0;
        uint32_t addr = 0;
        uint32_t nbytes = 0; // 0: empty (callers never pass an empty list)
    };
    std::array<Entry, size_t{1} << kBits> m_entries{};

    Entry& Slot(uint32_t addr) {
        return m_entries[(addr * 0x9E3779B1u) >> (32u - kBits)];
    }
};

} // namespace GxDlFast
