#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A small QR Code encoder: byte mode, versions 1 to 10, error correction M (L when M does not fit).
// Enough for a URL of up to 213 characters. Written for this project after the structure of the
// QR Code Model 2 standard (ISO/IEC 18004); no third-party code.
namespace QrCode {

struct Code {
    int size = 0;                  // modules per side (21 + 4 * (version - 1))
    int version = 0;
    int mask = 0;
    char ecc = 'M';
    std::vector<uint8_t> modules;  // size * size, row-major, 1 = dark
    bool Dark(int x, int y) const {
        return x >= 0 && y >= 0 && x < size && y < size && modules[static_cast<size_t>(y) * size + x] != 0;
    }
};

// False when the text does not fit version 10 at level L.
bool Encode(const std::string& text, Code& out);
// As Encode but with the mask forced (0..7) and a minimum version; for tests.
bool EncodeWith(const std::string& text, Code& out, int minVersion, int forcedMask);

} // namespace QrCode
