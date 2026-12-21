// Standalone: c++ -std=c++20 -Iruntime/include runtime/tests/qr_code_tests.cpp runtime/src/qr_code.cpp
// With --dump it prints every test code for runtime/tests/qr_decode_check.py, an independent decoder
// (own format/version BCH check, unmasking, de-interleaving, Reed-Solomon syndromes, byte-mode decoding):
//   ./qr_code_tests --dump | python3 runtime/tests/qr_decode_check.py
#include "qr_code.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::vector<std::string> Samples() {
    std::vector<std::string> list = {
        "", "A", "HELLO WORLD", "https://192.168.1.23:8790/?t=0123456789abcdef0123456789abcdef",
        "https://10.0.0.7:8790/?t=ffffffffffffffffffffffffffffffff", "http://a.b/", "\xC3\xA9\xE2\x82\xAC unicode bytes",
    };
    for (int len : {1, 14, 15, 16, 17, 20, 26, 32, 40, 53, 54, 62, 64, 78, 79, 86, 100, 106, 108, 122, 130, 154, 180, 213, 214, 230, 250, 271}) {
        std::string s;
        for (int i = 0; i < len; ++i) s.push_back(static_cast<char>('a' + (i * 7 + len) % 26));
        list.push_back(s);
    }
    return list;
}

int main(int argc, char** argv) {
    const bool dump = argc > 1 && std::strcmp(argv[1], "--dump") == 0;
    int encoded = 0;
    for (const std::string& text : Samples()) {
        for (int forced : {-1, 0, 3, 7}) {
            QrCode::Code code;
            const bool ok = QrCode::EncodeWith(text, code, 1, forced);
            if (text.size() > 271) {
                assert(!ok);
                continue;
            }
            assert(ok);
            ++encoded;
            assert(code.size == 17 + 4 * code.version && code.modules.size() == size_t(code.size) * code.size);
            assert(code.Dark(0, 0) && code.Dark(6, 0) && !code.Dark(1, 1) && code.Dark(2, 2) && !code.Dark(7, 0));  // finder
            assert(code.Dark(8, code.size - 8));  // the always-dark module
            if (forced >= 0) assert(code.mask == forced);
            if (dump) {
                std::string hex;
                for (unsigned char c : text) { char b[3]; std::snprintf(b, 3, "%02x", c); hex += b; }
                std::printf("QR %s %d %c %d\n", hex.empty() ? "-" : hex.c_str(), code.version, code.ecc, code.size);
                for (int y = 0; y < code.size; ++y) {
                    for (int x = 0; x < code.size; ++x) std::putchar(code.Dark(x, y) ? '1' : '0');
                    std::putchar('\n');
                }
            }
        }
    }
    {
        QrCode::Code a, b;
        assert(QrCode::Encode("deterministic", a) && QrCode::Encode("deterministic", b) && a.modules == b.modules);
        assert(!QrCode::Encode(std::string(272, 'x'), a));
        assert(QrCode::Encode("tiny", a) && a.version == 1 && a.ecc == 'M');
        assert(QrCode::Encode(std::string(15, 'x'), a) && a.version == 2);  // 14 bytes is the version 1-M limit
        assert(QrCode::Encode(std::string(14, 'x'), a) && a.version == 1);
    }
    if (!dump) std::printf("qr_code_tests: ok (%d codes)\n", encoded);
    return 0;
}
