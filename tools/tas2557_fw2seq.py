#!/usr/bin/env python3
"""Turn a TAS2557 uCDSP firmware into flat I2C sequences for the Windows driver.

Register sequences and load order follow Xiaomi's GPL-2.0 kernel driver
(MiCode/Xiaomi_Kernel_OpenSource, dipper-p-oss, tas2557-core.c).

Op stream: 00 end | 01 len book page reg data[len] | 02 ms_hi ms_lo
           | 03 book page reg mask value   (read-modify-write)
Usage: tas2557_fw2seq.py firmware.bin tas2557_seq.bin
Output: init, start and stop streams back to back, each ending in 00.
"""
import sys

class R:
    def __init__(s, d): s.d, s.p = d, 0
    def raw(s, n):
        v = s.d[s.p:s.p+n]; assert len(v) == n, 'truncated firmware'; s.p += n; return v
    def u(s, n): return int.from_bytes(s.raw(n), 'big')
    def z(s): e = s.d.index(b'\0', s.p); s.raw(e + 1 - s.p)
    def name(s): s.raw(64); s.z()

def parse(data):
    r = R(data)
    assert r.raw(4) == b'5552', 'bad magic'
    _size, _sum, _ppc, _fw, drv, _ts = (r.u(4) for _ in range(6))
    assert drv == 0x400, 'unexpected firmware driver version %#x' % drv
    r.name(); r.u(4); r.u(4)
    def block():
        t = r.u(4); r.raw(4); n = r.u(4); return t, r.raw(4 * n)
    def blocks():
        r.name(); return [block() for _ in range(r.u(2))]
    plls, progs, cfgs = [], [], []
    for _ in range(r.u(2)):
        r.name(); plls.append(block())
    for _ in range(r.u(2)):
        r.name(); r.u(1); r.u(2); progs.append(blocks())
    for _ in range(r.u(2)):
        r.name(); r.u(2); prog, pll = r.u(1), r.u(1); r.u(4); r.u(1); r.u(4)
        cfgs.append((prog, pll, blocks()))
    assert r.p == len(data), 'trailing data'
    return plls, progs, cfgs

def write(out, book, page, reg, data):
    assert 0 < len(data) and reg + len(data) <= 128
    for i in range(0, len(data), 255):
        c = data[i:i+255]; out += bytes([1, len(c), book, page, reg + i]) + c

def delay(out, ms): out += bytes([2, ms >> 8, ms & 255])

def load_block(out, d):
    i = 0
    while i < len(d):
        book, page, off, val = d[i:i+4]; i += 4
        if off <= 0x7f: write(out, book, page, off, bytes([val]))
        elif off == 0x81: delay(out, (book << 8) | page)
        elif off == 0x85:
            n = (book << 8) | page
            b, p, o = d[i:i+3]
            write(out, b, p, o, d[i+3:i+3+max(n, 1)])
            i += 4 + (((n - 2) // 4 + 1) * 4 if n >= 2 else 0)
        else: raise ValueError('unknown command %#x' % off)

def build(data):
    plls, progs, cfgs = parse(data)
    prog, pll, cfg = cfgs[0]
    assert prog == 0
    init, start, stop = bytearray(), bytearray(), bytearray()
    w = lambda o, b, p, r, v: write(o, b, p, r, bytes([v]))
    w(init, 0, 0, 1, 0x01); delay(init, 2)                      # software reset
    for reg, v in ((21, 0x05), (45, 0x21), (46, 0x21), (37, 0xa6)):
        w(init, 0, 0, reg, v)
    init += bytes([3, 0, 1, 1, 0x18, 0x00])                     # 16-bit I2S
    init += bytes([3, 0, 1, 1, 0x01, 0x01])                     # DOUT tri-state
    for t, d in progs[0]:
        if t == 1: load_block(init, d)                          # DSP program
    load_block(init, plls[pll][1])
    for want in (4, 3):                                         # pre, coefficients
        for t, d in cfg:
            if t == want: load_block(init, d)
    for p, r, v in ((1, 77, 0x15), (1, 61, 0x01), (1, 62, 0x01),
                    (0, 5, 0xa0), (0, 5, 0xa3), (0, 4, 0xf8)):
        w(start, 0, p, r, v)
    delay(start, 2); w(start, 0, 0, 44, 0x2b)
    w(start, 0, 0, 7, 0x00); w(start, 100, 0, 7, 0x00)          # unmute
    w(stop, 0, 0, 44, 0x00); w(stop, 100, 0, 7, 0x01); delay(stop, 10)
    w(stop, 0, 0, 7, 0x03); w(stop, 0, 0, 4, 0x60); delay(stop, 2)
    for p, r in ((0, 5), (0, 4), (1, 61), (1, 62), (1, 77)):
        w(stop, 0, p, r, 0x00)
    return {k: bytes(v) + b'\0' for k, v in
            (('Init', init), ('Start', start), ('Stop', stop))}

if __name__ == '__main__':
    seqs = build(open(sys.argv[1], 'rb').read())
    for name, s in seqs.items():
        print(name, len(s), 'bytes')
    with open(sys.argv[2], 'wb') as f:
        f.write(seqs['Init'] + seqs['Start'] + seqs['Stop'])
