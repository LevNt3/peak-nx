#!/usr/bin/env python3
"""Emulator-only copy of the engine changes the Switch loader makes in memory. usage: patch_unity.py <in libunity.so> <out>"""
import sys
PATCHES = {  # x86_64 libunity.so of Unity 6000.3.15f1: file/virtual offset, stock bytes, new bytes
    # SerializedFile::ReadMetadata: treat PEAK's Windows data (target 19) as built for this platform (13)
    0xB3E921: ("8b5101", "6a0d5a"),
    # SelectPhysicalDevice: accept a software Vulkan driver (device type 4) in place of "other" (0); test only
    0x13AA991: ("837c1e1000", "837c1e1004"),
}
b = bytearray(open(sys.argv[1], "rb").read())
import struct
phoff, phnum = struct.unpack_from("<Q", b, 32)[0], struct.unpack_from("<H", b, 56)[0]
# the emulator's Vulkan forwarding corrupts descriptor update templates: hide the extension from the engine
old = b"VK_KHR_descriptor_update_template\0"
assert b.count(old) == 1
i = b.index(old); b[i + 3] = ord("X")
segs = [struct.unpack_from("<IIQQQQQQ", b, phoff + 56 * i) for i in range(phnum)]
for va, (old, new) in PATCHES.items():
    old, new = bytes.fromhex(old), bytes.fromhex(new)
    off = next(va - s[3] + s[2] for s in segs if s[0] == 1 and s[3] <= va < s[3] + s[5])
    assert b[off:off + len(old)] == old and len(new) == len(old), f"unexpected bytes at {va:#x}"
    b[off:off + len(new)] = new
open(sys.argv[2], "wb").write(b)
