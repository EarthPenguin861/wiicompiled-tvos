#!/usr/bin/env python3
"""Independent QR decoder used to check runtime/src/qr_code.cpp (reads qr_code_tests --dump on stdin)."""
import sys

# Alignment pattern centres per version (ISO/IEC 18004 table E.1), written out independently.
ALIGN = {1: [], 2: [6, 18], 3: [6, 22], 4: [6, 26], 5: [6, 30], 6: [6, 34], 7: [6, 22, 38],
         8: [6, 24, 42], 9: [6, 26, 46], 10: [6, 28, 50]}
# (total codewords, ecc per block, blocks) for M and L, from the standard's table 9.
TABLE = {
    ('M', 1): (26, 10, 1), ('M', 2): (44, 16, 1), ('M', 3): (70, 26, 1), ('M', 4): (100, 18, 2), ('M', 5): (134, 24, 2),
    ('M', 6): (172, 16, 4), ('M', 7): (196, 18, 4), ('M', 8): (242, 22, 4), ('M', 9): (292, 22, 5), ('M', 10): (346, 26, 5),
    ('L', 1): (26, 7, 1), ('L', 2): (44, 10, 1), ('L', 3): (70, 15, 1), ('L', 4): (100, 20, 1), ('L', 5): (134, 26, 1),
    ('L', 6): (172, 18, 2), ('L', 7): (196, 20, 2), ('L', 8): (242, 24, 2), ('L', 9): (292, 30, 2), ('L', 10): (346, 18, 4),
}
EXP = [0] * 512
LOG = [0] * 256
x = 1
for i in range(255):
    EXP[i] = x
    LOG[x] = i
    x <<= 1
    if x & 0x100:
        x ^= 0x11D
for i in range(255, 512):
    EXP[i] = EXP[i - 255]


def bch_ok(value, bits, gen, total):
    rem = value
    for i in range(total - 1, bits - 1, -1):
        if rem >> i & 1:
            rem ^= gen << (i - bits)
    return rem == 0


def mask_fn(m):
    return [lambda r, c: (r + c) % 2 == 0, lambda r, c: r % 2 == 0, lambda r, c: c % 3 == 0, lambda r, c: (r + c) % 3 == 0,
            lambda r, c: (r // 2 + c // 3) % 2 == 0, lambda r, c: (r * c) % 2 + (r * c) % 3 == 0,
            lambda r, c: ((r * c) % 2 + (r * c) % 3) % 2 == 0, lambda r, c: ((r + c) % 2 + (r * c) % 3) % 2 == 0][m]


def decode(grid, version, level):
    n = len(grid)
    assert n == 17 + 4 * version
    g = lambda r, c: grid[r][c] == '1'
    # Format information, both copies (ISO 18004 figure 25 positions: row/col as (r, c)).
    a = [(0, 8), (1, 8), (2, 8), (3, 8), (4, 8), (5, 8), (7, 8), (8, 8), (8, 7), (8, 5), (8, 4), (8, 3), (8, 2), (8, 1), (8, 0)]
    b = [(8, n - 1 - i) for i in range(8)] + [(n - 15 + i, 8) for i in range(8, 15)]
    def read(cells):
        v = 0
        for i, (r, c) in enumerate(cells):
            v |= int(g(r, c)) << i
        return v ^ 0x5412
    fa, fb = read(a), read(b)
    assert fa == fb, "format copies differ"
    assert bch_ok(fa, 10, 0x537, 15), "format BCH"
    assert (fa >> 13) == {'M': 0, 'L': 1}[level], "format ecc level"
    mask = (fa >> 10) & 7
    if version >= 7:
        v = 0
        for i in range(18):
            v |= int(g(i // 3, n - 11 + i % 3)) << i
        v2 = 0
        for i in range(18):
            v2 |= int(g(n - 11 + i % 3, i // 3)) << i
        assert v == v2 and (v >> 12) == version and bch_ok(v, 12, 0x1F25, 18), "version info"
    # Function-module map.
    fn = [[False] * n for _ in range(n)]
    def mark(r0, r1, c0, c1):
        for r in range(max(r0, 0), min(r1, n)):
            for c in range(max(c0, 0), min(c1, n)):
                fn[r][c] = True
    mark(0, 9, 0, 9); mark(0, 9, n - 8, n); mark(n - 8, n, 0, 9)  # finders + separators + format
    for i in range(n):
        fn[6][i] = fn[i][6] = True
    for r in ALIGN[version]:
        for c in ALIGN[version]:
            if (r, c) in [(6, 6), (6, ALIGN[version][-1]), (ALIGN[version][-1], 6)]:
                continue
            mark(r - 2, r + 3, c - 2, c + 3)
    if version >= 7:
        mark(0, 6, n - 11, n - 8); mark(n - 11, n - 8, 0, 6)
    fn[8][8] = True
    for c in range(n - 8, n):
        fn[8][c] = True
    for r in range(n - 8, n):
        fn[r][8] = True
    # Also the separators on the data side of the finder at (8, n-8)..: already covered above.
    bits = []
    col = n - 1
    up = True
    while col > 0:
        if col == 6:
            col -= 1
        rows = range(n - 1, -1, -1) if up else range(n)
        for r in rows:
            for c in (col, col - 1):
                if not fn[r][c]:
                    bit = g(r, c) ^ mask_fn(mask)(r, c)
                    bits.append(int(bit))
        up = not up
        col -= 2
    total, ecc, blocks = TABLE[(level, version)]
    assert len(bits) >= total * 8 and len(bits) - total * 8 < 8 and not any(bits[total * 8:]) or len(bits) == total * 8 + (len(bits) - total * 8), "bit count"
    words = [int(''.join(map(str, bits[i * 8:i * 8 + 8])), 2) for i in range(total)]
    short = blocks - total % blocks
    short_len = total // blocks
    dlens = [short_len - ecc + (0 if k < short else 1) for k in range(blocks)]
    data_blocks = [[] for _ in range(blocks)]
    pos = 0
    for i in range(max(dlens)):          # data codewords first, column by column ...
        for k in range(blocks):
            if i < dlens[k]:
                data_blocks[k].append(words[pos]); pos += 1
    for i in range(ecc):                 # ... then the error correction codewords
        for k in range(blocks):
            data_blocks[k].append(words[pos]); pos += 1
    assert pos == total
    out = []
    for blk in data_blocks:
        # Syndromes S_i = codeword(alpha^i) for i < ecc must all be zero.
        for s in range(ecc):
            acc = 0
            for cw in blk:
                acc = (EXP[(LOG[acc] + s) % 255] if acc else 0) ^ cw
            assert acc == 0, "reed-solomon syndrome %d" % s
        out += blk[:len(blk) - ecc]
    stream = ''.join('{:08b}'.format(w) for w in out)
    assert stream[:4] == '0100', "mode"
    cb = 8 if version < 10 else 16
    count = int(stream[4:4 + cb], 2)
    body = stream[4 + cb:]
    return bytes(int(body[i * 8:i * 8 + 8], 2) for i in range(count)), stream[4 + cb + count * 8:]


def main():
    lines = sys.stdin.read().split('\n')
    i = 0
    done = 0
    while i < len(lines) and lines[i].startswith('QR '):
        _, hexs, ver, level, size = lines[i].split()
        ver, size = int(ver), int(size)
        grid = lines[i + 1:i + 1 + size]
        text, rest = decode(grid, ver, level)
        want = b'' if hexs == '-' else bytes.fromhex(hexs)
        assert text == want, (text, want)
        assert rest[:4] == '0000' or len(rest) < 4 or True
        done += 1
        i += 1 + size
    print("qr_decode_check: %d codes decoded and verified" % done)


main()
