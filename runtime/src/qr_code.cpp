#include "qr_code.h"

#include <algorithm>
#include <climits>
#include <cstdlib>

namespace QrCode {
namespace {

// Per version 1..10: error correction codewords per block and number of blocks.
constexpr int kEccPerBlock[2][11] = {
    {0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26},  // M
    {0, 7, 10, 15, 20, 26, 18, 20, 24, 30, 18},   // L
};
constexpr int kBlocks[2][11] = {
    {0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5},  // M
    {0, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4},  // L
};
constexpr int kFormatBits[2] = {0, 1};  // M = 00, L = 01

int RawModules(int version) {
    int result = (16 * version + 128) * version + 64;
    if (version >= 2) {
        const int align = version / 7 + 2;
        result -= (25 * align - 10) * align - 55;
        if (version >= 7) result -= 36;
    }
    return result;
}

int DataCodewords(int version, int level) {
    return RawModules(version) / 8 - kEccPerBlock[level][version] * kBlocks[level][version];
}

uint8_t GfMul(uint8_t a, uint8_t b) {
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((b >> i) & 1) * a;
    }
    return static_cast<uint8_t>(z);
}

std::vector<uint8_t> RsDivisor(int degree) {
    std::vector<uint8_t> result(static_cast<size_t>(degree), 0);
    result[degree - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            result[j] = GfMul(result[j], root);
            if (j + 1 < degree) result[j] ^= result[j + 1];
        }
        root = GfMul(root, 2);
    }
    return result;
}

std::vector<uint8_t> RsRemainder(const uint8_t* data, size_t size, const std::vector<uint8_t>& divisor) {
    std::vector<uint8_t> result(divisor.size(), 0);
    for (size_t k = 0; k < size; ++k) {
        const uint8_t factor = data[k] ^ result[0];
        result.erase(result.begin());
        result.push_back(0);
        for (size_t i = 0; i < result.size(); ++i) result[i] ^= GfMul(divisor[i], factor);
    }
    return result;
}

class Builder {
public:
    Builder(int version) : m_version(version), m_size(version * 4 + 17),
                           m_modules(static_cast<size_t>(m_size) * m_size, 0), m_function(m_modules.size(), 0) {}

    void DrawFunctionPatterns(int level, int mask) {
        for (int i = 0; i < m_size; ++i) {
            SetFunction(6, i, i % 2 == 0);
            SetFunction(i, 6, i % 2 == 0);
        }
        DrawFinder(3, 3);
        DrawFinder(m_size - 4, 3);
        DrawFinder(3, m_size - 4);
        const std::vector<int> positions = AlignmentPositions();
        const int n = static_cast<int>(positions.size());
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
                DrawAlignment(positions[i], positions[j]);
            }
        }
        DrawFormat(level, mask);
        DrawVersion();
    }

    void PlaceData(const std::vector<uint8_t>& data) {
        size_t i = 0;
        for (int right = m_size - 1; right >= 1; right -= 2) {
            if (right == 6) right = 5;
            for (int vert = 0; vert < m_size; ++vert) {
                for (int j = 0; j < 2; ++j) {
                    const int x = right - j;
                    const bool upward = ((right + 1) & 2) == 0;
                    const int y = upward ? m_size - 1 - vert : vert;
                    if (!m_function[Index(x, y)] && i < data.size() * 8) {
                        m_modules[Index(x, y)] = (data[i >> 3] >> (7 - (i & 7))) & 1;
                        ++i;
                    }
                }
            }
        }
    }

    void ApplyMask(int mask) {
        for (int y = 0; y < m_size; ++y) {
            for (int x = 0; x < m_size; ++x) {
                bool invert = false;
                switch (mask) {
                case 0: invert = (x + y) % 2 == 0; break;
                case 1: invert = y % 2 == 0; break;
                case 2: invert = x % 3 == 0; break;
                case 3: invert = (x + y) % 3 == 0; break;
                case 4: invert = (x / 3 + y / 2) % 2 == 0; break;
                case 5: invert = x * y % 2 + x * y % 3 == 0; break;
                case 6: invert = (x * y % 2 + x * y % 3) % 2 == 0; break;
                case 7: invert = ((x + y) % 2 + x * y % 3) % 2 == 0; break;
                }
                if (invert && !m_function[Index(x, y)]) m_modules[Index(x, y)] ^= 1;
            }
        }
    }

    int Penalty() const {
        int result = 0;
        const auto at = [&](int x, int y) { return m_modules[Index(x, y)] != 0; };
        // N1: runs of five or more of one colour, in rows and columns.
        for (int dir = 0; dir < 2; ++dir) {
            for (int a = 0; a < m_size; ++a) {
                int run = 1;
                for (int b = 1; b < m_size; ++b) {
                    const bool same = dir == 0 ? at(b, a) == at(b - 1, a) : at(a, b) == at(a, b - 1);
                    if (same) {
                        ++run;
                        if (run == 5) result += 3;
                        else if (run > 5) result += 1;
                    } else {
                        run = 1;
                    }
                }
            }
        }
        // N2: 2x2 blocks of one colour.
        for (int y = 0; y + 1 < m_size; ++y) {
            for (int x = 0; x + 1 < m_size; ++x) {
                const bool c = at(x, y);
                if (c == at(x + 1, y) && c == at(x, y + 1) && c == at(x + 1, y + 1)) result += 3;
            }
        }
        // N3: finder-like patterns 1011101 with four light modules on a side.
        static const int kA[11] = {1, 0, 1, 1, 1, 0, 1, 0, 0, 0, 0};
        static const int kB[11] = {0, 0, 0, 0, 1, 0, 1, 1, 1, 0, 1};
        for (int dir = 0; dir < 2; ++dir) {
            for (int a = 0; a < m_size; ++a) {
                for (int b = 0; b + 11 <= m_size; ++b) {
                    bool matchA = true, matchB = true;
                    for (int k = 0; k < 11 && (matchA || matchB); ++k) {
                        const int v = dir == 0 ? at(b + k, a) : at(a, b + k);
                        matchA = matchA && v == kA[k];
                        matchB = matchB && v == kB[k];
                    }
                    if (matchA) result += 40;
                    if (matchB) result += 40;
                }
            }
        }
        // N4: balance of dark modules.
        int dark = 0;
        for (uint8_t m : m_modules) dark += m;
        const int total = m_size * m_size;
        const int k = (std::abs(dark * 20 - total * 10) + total - 1) / total - 1;
        result += std::max(0, k) * 10;
        return result;
    }

    void DrawFormat(int level, int mask) {
        const int data = (kFormatBits[level] << 3) | mask;
        int rem = data;
        for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
        const int bits = ((data << 10) | rem) ^ 0x5412;
        const auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };
        for (int i = 0; i <= 5; ++i) SetFunction(8, i, bit(i));
        SetFunction(8, 7, bit(6));
        SetFunction(8, 8, bit(7));
        SetFunction(7, 8, bit(8));
        for (int i = 9; i < 15; ++i) SetFunction(14 - i, 8, bit(i));
        for (int i = 0; i < 8; ++i) SetFunction(m_size - 1 - i, 8, bit(i));
        for (int i = 8; i < 15; ++i) SetFunction(8, m_size - 15 + i, bit(i));
        SetFunction(8, m_size - 8, true);  // the always-dark module
    }

    int Size() const { return m_size; }
    std::vector<uint8_t> TakeModules() { return std::move(m_modules); }

private:
    int m_version, m_size;
    std::vector<uint8_t> m_modules, m_function;

    size_t Index(int x, int y) const { return static_cast<size_t>(y) * m_size + x; }
    void SetFunction(int x, int y, bool dark) {
        m_modules[Index(x, y)] = dark ? 1 : 0;
        m_function[Index(x, y)] = 1;
    }
    void DrawFinder(int cx, int cy) {
        for (int dy = -4; dy <= 4; ++dy) {
            for (int dx = -4; dx <= 4; ++dx) {
                const int dist = std::max(std::abs(dx), std::abs(dy));
                const int x = cx + dx, y = cy + dy;
                if (x >= 0 && x < m_size && y >= 0 && y < m_size) SetFunction(x, y, dist != 2 && dist != 4);
            }
        }
    }
    void DrawAlignment(int cx, int cy) {
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) SetFunction(cx + dx, cy + dy, std::max(std::abs(dx), std::abs(dy)) != 1);
        }
    }
    void DrawVersion() {
        if (m_version < 7) return;
        int rem = m_version;
        for (int i = 0; i < 12; ++i) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        const int bits = (m_version << 12) | rem;
        for (int i = 0; i < 18; ++i) {
            const bool bit = ((bits >> i) & 1) != 0;
            const int a = m_size - 11 + i % 3, b = i / 3;
            SetFunction(a, b, bit);
            SetFunction(b, a, bit);
        }
    }
    std::vector<int> AlignmentPositions() const {
        if (m_version == 1) return {};
        const int count = m_version / 7 + 2;
        const int step = (m_version * 4 + count * 2 + 1) / (count * 2 - 2) * 2;
        std::vector<int> result(static_cast<size_t>(count));
        result[0] = 6;
        for (int i = count - 1, pos = m_size - 7; i >= 1; --i, pos -= step) result[i] = pos;
        return result;
    }
};

} // namespace

bool EncodeWith(const std::string& text, Code& out, int minVersion, int forcedMask) {
    for (int level = 0; level < 2; ++level) {  // M first, then L
        for (int version = std::max(1, minVersion); version <= 10; ++version) {
            const int capacity = DataCodewords(version, level);
            const int countBits = version < 10 ? 8 : 16;
            const size_t needBits = 4 + static_cast<size_t>(countBits) + text.size() * 8;
            if (needBits > static_cast<size_t>(capacity) * 8) continue;

            // Bit stream: mode 0100, character count, bytes, terminator, padding.
            std::vector<uint8_t> data(static_cast<size_t>(capacity), 0);
            size_t bitLength = 0;
            const auto put = [&](unsigned value, int bits) {
                for (int i = bits - 1; i >= 0; --i, ++bitLength) {
                    if ((value >> i) & 1) data[bitLength >> 3] |= static_cast<uint8_t>(0x80 >> (bitLength & 7));
                }
            };
            put(4, 4);
            put(static_cast<unsigned>(text.size()), countBits);
            for (unsigned char c : text) put(c, 8);
            bitLength += std::min<size_t>(4, static_cast<size_t>(capacity) * 8 - bitLength);  // terminator (zeros)
            bitLength = (bitLength + 7) / 8 * 8;
            for (uint8_t pad = 0xEC; bitLength < static_cast<size_t>(capacity) * 8; pad ^= 0xEC ^ 0x11) {
                data[bitLength >> 3] = pad;
                bitLength += 8;
            }

            // Split into blocks, add error correction, interleave.
            const int blocks = kBlocks[level][version], eccLen = kEccPerBlock[level][version];
            const int raw = RawModules(version) / 8;
            const int shortBlocks = blocks - raw % blocks, shortLen = raw / blocks;
            std::vector<std::vector<uint8_t>> parts;
            const std::vector<uint8_t> divisor = RsDivisor(eccLen);
            for (int i = 0, k = 0; i < blocks; ++i) {
                const int dataLen = shortLen - eccLen + (i < shortBlocks ? 0 : 1);
                std::vector<uint8_t> block(data.begin() + k, data.begin() + k + dataLen);
                k += dataLen;
                const std::vector<uint8_t> ecc = RsRemainder(block.data(), block.size(), divisor);
                if (i < shortBlocks) block.push_back(0);  // placeholder keeps the columns aligned
                block.insert(block.end(), ecc.begin(), ecc.end());
                parts.push_back(std::move(block));
            }
            std::vector<uint8_t> all;
            for (size_t i = 0; i < parts[0].size(); ++i) {
                for (size_t j = 0; j < parts.size(); ++j) {
                    if (i != static_cast<size_t>(shortLen - eccLen) || j >= static_cast<size_t>(shortBlocks)) {
                        all.push_back(parts[j][i]);
                    }
                }
            }
            if (all.size() != static_cast<size_t>(raw)) return false;

            // Try the masks, keep the lowest penalty.
            int bestMask = 0, bestPenalty = INT_MAX;
            std::vector<uint8_t> best;
            for (int mask = 0; mask < 8; ++mask) {
                if (forcedMask >= 0 && mask != forcedMask) continue;
                Builder b(version);
                b.DrawFunctionPatterns(level, mask);
                b.PlaceData(all);
                b.ApplyMask(mask);
                b.DrawFormat(level, mask);
                const int penalty = b.Penalty();
                if (penalty < bestPenalty) {
                    bestPenalty = penalty;
                    bestMask = mask;
                    out.size = b.Size();
                    best = b.TakeModules();
                }
            }
            out.version = version;
            out.mask = bestMask;
            out.ecc = level == 0 ? 'M' : 'L';
            out.modules = std::move(best);
            return true;
        }
    }
    return false;
}

bool Encode(const std::string& text, Code& out) { return EncodeWith(text, out, 1, -1); }

} // namespace QrCode
