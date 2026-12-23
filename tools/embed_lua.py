#!/usr/bin/env python3
"""embed_lua.py in.lua out.h [more.lua ...] - turns the port's Lua script into a C array.

The game's loader only takes scripts in its own container (an LZMA stream inside
AES-256-CBC, zero IV, PKCS#7 padding), so the text is wrapped the same way.  Plain Python on purpose:
the build needs no extra packages.
"""
import lzma
import os
import struct
import sys

KEY = b"RmgdZ0JenLFgWwkYvCL2lSahFbEhFec4"

def xtime(a): return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else a << 1

def make_sbox():
    p = q = 1
    box = [0] * 256
    while True:
        p ^= xtime(p)
        q ^= q << 1; q ^= q << 2; q ^= q << 4; q &= 0xFF
        if q & 0x80: q ^= 0x09
        r = q
        for i in range(1, 5): r ^= ((q << i) | (q >> (8 - i))) & 0xFF
        box[p] = r ^ 0x63
        if p == 1: break
    box[0] = 0x63
    return box

S = make_sbox()

def expand(key):
    w = [list(key[i:i + 4]) for i in range(0, 32, 4)]
    rcon = 1
    for i in range(8, 60):
        t = list(w[-1])
        if i % 8 == 0:
            t = [S[b] for b in t[1:] + t[:1]]; t[0] ^= rcon; rcon = xtime(rcon)
        elif i % 8 == 4: t = [S[b] for b in t]
        w.append([a ^ b for a, b in zip(w[i - 8], t)])
    return [sum(w[i:i + 4], []) for i in range(0, 60, 4)]

def encrypt_block(b, rk):
    s = [a ^ k for a, k in zip(b, rk[0])]
    for rnd in range(1, 15):
        s = [S[s[(i + 4 * (i % 4)) % 16]] for i in range(16)]          # SubBytes + ShiftRows
        if rnd < 14:
            out = []
            for c in range(0, 16, 4):
                a = s[c:c + 4]; t = a[0] ^ a[1] ^ a[2] ^ a[3]
                out += [a[i] ^ t ^ xtime(a[i] ^ a[(i + 1) % 4]) for i in range(4)]
            s = out
        s = [a ^ k for a, k in zip(s, rk[rnd])]
    return bytes(s)

def compress(data):
    z = lzma.compress(data, lzma.FORMAT_ALONE, filters=[{"id": lzma.FILTER_LZMA1, "dict_size": 1 << 16}])
    # The size field says "unknown" by default; the game wants the real one.
    return b"\x89LZMA\r\n\x1a\n" + z[:5] + struct.pack("<Q", len(data)) + z[13:]

def wrap(data):
    n = 16 - len(data) % 16
    data += bytes([n]) * n
    rk, prev, out = expand(KEY), bytes(16), b""
    for i in range(0, len(data), 16):
        prev = encrypt_block(bytes(a ^ b for a, b in zip(data[i:i + 16], prev)), rk)
        out += prev
    return out

if __name__ == "__main__":
    # Comments and indentation are for readers of the source, not for the game.
    lines = [l.strip() for n in [sys.argv[1]] + sys.argv[3:] for l in open(n, encoding="utf-8")]
    data = wrap(compress("\n".join("" if l.startswith("--") else l for l in lines).encode()))
    with open(sys.argv[2], "w", newline="\n") as f:
        f.write(f"static const unsigned char {os.path.basename(sys.argv[2])[:-2]}[{len(data)}] = {{\n")
        for i in range(0, len(data), 24): f.write(",".join(map(str, data[i:i + 24])) + ",\n")
        f.write("};\n")
