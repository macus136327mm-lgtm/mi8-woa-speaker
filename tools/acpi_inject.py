#!/usr/bin/env python3
"""Append the TAS2557 amp and audio-filter devices to a Mi 8 DSDT.

usage: acpi_inject.py original_DSDT.aml patched_DSDT.aml
"""
import struct
import sys


def pkg(body):
    """Prefix an AML PkgLength (which counts its own bytes)."""
    n = len(body)
    if n + 1 < 0x40:
        return bytes([n + 1]) + body
    for extra in (1, 2, 3):
        total = n + 1 + extra
        if total < 1 << (4 + 8 * extra):
            head = [(extra << 6) | (total & 0x0F)]
            head += [(total >> (4 + 8 * i)) & 0xFF for i in range(extra)]
            return bytes(head) + body
    raise ValueError("package too large")


def name(seg, obj):
    return b"\x08" + seg + obj


def string(s):
    return b"\x0d" + s + b"\x00"


def paths(*items):
    body = bytes([len(items)])
    for item in items:  # \_SB_.xxxx
        body += b"\\\x2e_SB_" + item
    return b"\x12" + pkg(body)


def i2c(addr, speed, source):
    d = bytes([1, 0, 1, 0x02]) + struct.pack("<HBHIH", 0, 1, 6, speed, addr)
    d += source + b"\x00"
    return b"\x8e" + struct.pack("<H", len(d)) + d


def gpio_out(pin, source):
    src = source + b"\x00"
    d = struct.pack("<BBHHBHHHBHHH", 1, 1, 1, 0x0002, 3, 0, 0,
                    23, 0, 25, 25 + len(src), 0)
    d += struct.pack("<H", pin) + src
    return b"\x8c" + struct.pack("<H", len(d)) + d


def buffer(data):
    return b"\x11" + pkg(b"\x0a" + bytes([len(data)]) + data)


def device(seg, body):
    return b"\x5b\x82" + pkg(seg + body)


def build():
    crs = (i2c(0x4C, 400000, b"\\_SB.I2C6")
           + gpio_out(76, b"\\_SB.GIO0") + b"\x79\x00")
    spk = device(b"SPK1",
                 name(b"_HID", string(b"TTAS2557"))
                 + name(b"_UID", b"\x00")
                 + name(b"_DEP", paths(b"GIO0", b"I2C6"))
                 + name(b"_CRS", buffer(crs)))
    aft = device(b"AFT1",
                 name(b"_HID", string(b"AFLT0001"))
                 + name(b"_UID", b"\x00")
                 + name(b"_DEP", paths(b"SPK1")))
    return b"\x10" + pkg(b"\\_SB_" + spk + aft)


def main(src, dst):
    table = bytearray(open(src, "rb").read())
    if table[:4] != b"DSDT" or struct.unpack_from("<I", table, 4)[0] != len(table):
        sys.exit("not a complete DSDT")
    if sum(table) & 0xFF:
        sys.exit("bad checksum in input")
    for needed in (b"I2C6", b"GIO0"):
        if needed not in table:
            sys.exit("missing %s" % needed.decode())
    for clash in (b"SPK1", b"AFT1", b"TTAS2557", b"AFLT0001"):
        if clash in table:
            sys.exit("already present: %s" % clash.decode())
    table += build()
    struct.pack_into("<I", table, 4, len(table))
    table[9] = 0
    table[9] = -sum(table) & 0xFF
    open(dst, "wb").write(table)
    print("wrote %s (%d bytes)" % (dst, len(table)))


if __name__ == "__main__":
    main(*sys.argv[1:3])
