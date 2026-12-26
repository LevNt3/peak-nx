#!/usr/bin/env python3
"""Generate arm64 Unity 6000.3.15f1 RVAs. Requires Python 3 and GNU nm."""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import subprocess


def check(ok, message):
    if not ok:
        raise SystemExit(f"find_offsets: {message}")


class Elf:
    def __init__(self, path):
        self.data = path.read_bytes()
        b = self.data
        check(b[:6] == b'\x7fELF\x02\x01' and b[18:20] == b'\xb7\0',
              f"{path}: expected little-endian ELF64 AArch64")
        offset, stride, count, names = struct.unpack_from('<Q10xHHH', b, 40)
        headers = [struct.unpack_from('<IIQQQQ', b, offset + i*stride)
                   for i in range(count)]
        self.sections = {}
        for name, kind, _, addr, pos, size in headers:
            start = headers[names][4] + name
            self.sections[b[start:b.index(0, start)].decode()] = (addr, size, kind, pos)
        self.base, self.size, self.kind, self.pos = self.sections['.text']
        self.build = self.section('.note.gnu.build-id')[16:].hex()

    def section(self, name):
        _, size, kind, pos = self.sections[name]
        check(kind != 8, f"{name} has no file contents")
        return self.data[pos:pos+size]

    def word(self, addr):
        check(self.base <= addr < self.base+self.size and not addr % 4,
              f"invalid code RVA {addr:#x}")
        return struct.unpack_from('<I', self.data, self.pos+addr-self.base)[0]

    def compare(self, path):
        other = Elf(path)
        check((self.build, self.base, self.size) == (other.build, other.base, other.size),
              f"{path}: build ID or .text layout mismatch")
        if other.kind != 8:
            check(self.section('.text') == other.section('.text'), f"{path}: .text differs")
        else:
            print(f"{path}: matching ID and layout, .text NOBITS (no bytes to compare)")


class Module(Elf):
    def __init__(self, path, symbols, binary_hash, symbol_hash):
        super().__init__(path)
        self.compare(symbols)
        check(hashlib.sha256(symbols.read_bytes()).hexdigest() == symbol_hash,
              f"{symbols}: unexpected symbol file")
        self.binary_hash = binary_hash
        self.by_addr = {}
        self.by_name = {}
        listing = subprocess.check_output(['nm', '-SC', str(symbols)], text=True)
        for line in listing.splitlines():
            p = line.split(None, 3)
            if len(p) == 4 and p[2] in 'tTbBdDrR':
                addr, size = int(p[0], 16), int(p[1], 16)
                self.by_addr[addr] = (p[3], size)
                self.by_name.setdefault(p[3], set()).add(addr)

    def verify(self):
        check(hashlib.sha256(self.data).hexdigest() == self.binary_hash,
              "unexpected module bytes (including JNI data or code)")

    def site(self, name, delta, *words):
        matches = self.by_name.get(name, set())
        check(len(matches) == 1, f"missing or ambiguous symbol {name}")
        addr, = matches
        check(delta + len(words)*4 <= self.by_addr[addr][1], f"{name}: outside symbol")
        for i, expected in enumerate(words):
            va = addr + delta + i*4
            actual = self.word(va)
            check(actual == expected,
                  f"{name} at {va:#x}: expected {expected:08x}, saw {actual:08x}")
        return addr+delta

    def jni(self, out, prefix, count):
        rel = {a: v for a, t, v in struct.iter_unpack('<QQq', self.section('.rela.dyn'))
               if t == 1027}  # R_AARCH64_RELATIVE
        base = self.sections['.rodata'][0]
        ro = self.section('.rodata')

        def string(addr):
            i = addr-base
            return ro[i:ro.index(0, i)].decode('ascii', 'replace') if 0 <= i < len(ro) else ''

        seen = {}
        end = 0
        rows = 0
        for a in sorted(rel):
            fn = rel.get(a+16, 0)
            if not self.base <= fn < self.base+self.size:
                continue
            sig = string(rel.get(a+8, 0))
            if not sig.startswith('(') or ')' not in sig:
                continue
            name = string(rel[a])
            check(re.fullmatch(r'\w+', name) and fn in self.by_addr, f"bad JNI row {a:#x}")
            if a != end:
                check(not end, f"incomplete table before {a:#x}")
                table, size = self.by_addr[a]
                limit = a+size
                out.append(f"\n/* {table} @ {a:#x}, count {size//24} */")
            end = a+24
            rows += 1
            macro = prefix + ('GameActivity_' if name in seen else '') + name
            check(seen.setdefault(name, (sig, fn)) == (sig, fn), f"conflicting {name}")
            symbol = self.by_addr[fn][0].split('(')[0]
            out.append(f"#define {macro} 0x{fn:x}u /* {sig} {symbol} {self.word(fn):08x} */")
            if end == limit:
                end = 0
        check(not end and rows == count, f"unexpected JNI inventory ({rows} rows)")


VA = 'MemoryManager::VirtualAllocator::'
INFO = 'LowLevelVirtualAllocator::BlockInfo'
# Byte offsets within named functions. Each tuple holds offset, stock, 36-bit, 39-bit.
REGIONS = {
    'LocalLowLevelAllocator::ReserveMemoryBlock(unsigned long)': [
        (0x88, 0x12be0009, 0x12bfc009, 0x12bf0009),
        (0x98, 0x92648d35, 0x92679935, 0x92659135)],
    'TLSAllocator<(AllocatorMode)0>::ThreadInitialize(unsigned long, char const*)': [
        (0x10, 0x52a20008, 0x52a04008, 0x52a10008)],
    'BucketAllocator::BucketAllocator(char const*, unsigned long, unsigned long, unsigned long, unsigned long, LowLevelVirtualAllocator*)': [
        (0xd8, 0x52a20009, 0x52a04009, 0x52a10009)],
    'DynamicHeapAllocator::DynamicHeapAllocator(unsigned int, bool, BucketAllocator*, LowLevelVirtualAllocator*, char const*, bool)': [
        (0x44, 0x52a20009, 0x52a04009, 0x52a10009)],
    'DynamicHeapAllocator::RequestLargeAllocMemory(unsigned long, unsigned long&)': [
        (0x50, 0x12be000c, 0x12bfc00c, 0x12bf000c),
        (0x88, 0x92648d17, 0x92679917, 0x92659117)],
    VA + 'MarkMemoryBlocks(void*, unsigned long, ' + INFO + ')': [
        (0x10, 0xd35cdc33, 0xd359d033, 0xd35bd833),
        (0x18, 0xd35cfd15, 0xd359fd15, 0xd35bfd15)],
    VA + 'ReserveMemoryBlock(unsigned long, ' + INFO + ')': [
        (0x50, 0x52a20008, 0x52a04008, 0x52a10008)],
    VA + 'GetMemoryBlockFromPointer(void const*)': [
        (0, 0xd35cfc28, 0xd359fc28, 0xd35bfc28),
        (0x10, 0x92646c28, 0x92677828, 0x92657028),
        (0x18, 0xd35c9c2a, 0xd359902a, 0xd35b982a),
        (0x2c, 0xd35cdc29, 0xd359d029, 0xd35bd829),
        (0x30, 0xb25c6feb, 0xb25f7beb, 0xb25d73eb),
        (0x34, 0xf2a2000b, 0xf2a0400b, 0xf2a1000b),
        (0x78, 0xcb0a7108, 0xcb0a6508, 0xcb0a6d08)],
    VA + 'GetBlockInfoFromPointer(void const*)': [
        (0, 0xd368fc28, 0xd365fc28, 0xd367fc28),
        (0x10, 0xd35c9c29, 0xd3599029, 0xd35b9829)],
    'MemoryManager::GetAllocatorContainingPtr(void const*)': [
        (0xc, 0xd368fc28, 0xd365fc28, 0xd367fc28),
        (0x24, 0xd35c9e89, 0xd3599289, 0xd35b9a89)],
}


def region_index(word):
    # UBFX #28,#12 or #28,#28, or AND with the untagged region mask.
    return word & 0xfffffc00 in (0xd35c9c00, 0xd35cdc00, 0x92646c00)


def generate(args):
    u = Module(args.unity, args.symbols,
               'ffc1f3eff03cb3fe718d5659a6749c34abfbf9cab822cf386a8960cf82dd0040',
               'ac2a2cbc56f074bd4403b35b57eb6230e4b99cadd77230b9ce5eac30cca9f615')
    debug = args.debug or args.symbols.with_name('libunity.dbg.so')
    if args.debug or debug.exists():
        u.compare(debug)

    out = ['/* Generated by find_offsets.py. Unity 6000.3.15f1 Android arm64. */',
           '#pragma once', '#include <stdint.h>', f'#define UNITY_BUILD_ID "{u.build}"']

    def define(name, value, note):
        out.append(f'#define {name} 0x{value:x}u /* {note} */')

    define('OFF_JNI_OnLoad', u.site('JNI_OnLoad', 0, 0xd10083ff),
           'JNI_OnLoad(JavaVM*, void*) -> jint, d10083ff')
    u.jni(out, 'OFF_', 72)
    out.append('#define OFF_nativeLowMemory OFF_nativeMemoryUsageChanged /* pass jint */')

    main = args.unity.with_name('libmain.so')
    ms = args.symbols.with_name('libmain.sym.so')
    if main.exists() and ms.exists():
        m = Module(main, ms,
                   '28d309151fdd061bb676ea4dce8cf99e244fbc35dbc22f69bea4bb9efcfabed8',
                   'dc5f0f68af8630ecbb588bf68f59136fbd8c574ea799fe64ae4f5f62760abb9f')
        m.verify()
        out.append('\n/* NativeLoader only. Add libmain.so base here. */')
        entry = m.site('JNI_OnLoad', 0)
        define('OFF_LIBMAIN_JNI_OnLoad', entry, f'JNI_OnLoad {m.word(entry):08x}')
        m.jni(out, 'OFF_LIBMAIN_', 2)
    else:
        print("No sibling libmain pair. Omitting NativeLoader.")

    out.append('\n/* libunity.so RVAs and TimeManager instance fields */')
    tm = 'TimeManager::Update(double)'
    entry = u.site(tm, 0, 0xf940b008, 0xb9416809, 0x3946a00a, 0x91000508, 0x11000529,
                   0xf900b008, 0xb9016809, 0x3400004a, 0xd65f03c0)
    define('OFF_TimeManager_Update_entry', entry, tm + ' f940b008')
    define('OFF_TimeManager_Update_body', u.site(tm, 36, 0xd10243ff), 'x0=this, d0=time, d10243ff')
    fields = [('frameCount_u64', 8, 'm_FrameCount'),
              ('aux_u32', 4, 'm_RenderFrameCount'),
              ('pause_u8', 1, 'm_SetTimeManually (reference alias)')]
    for i, (field, scale, member) in enumerate(fields):
        word = u.word(entry+4*i)
        define('OFF_TM_'+field, ((word >> 10) & 4095)*scale, f'{member}, load {word:08x}')

    out.append('#define OFF_TM_setTimeManually_u8 OFF_TM_pause_u8')
    wait = 'WaitVSync(long)'
    u.site(wait, 0x20, 0x900087d6, 0xf94672d5, 0xeb1302bf, 0x540000aa)
    counter = u.site('s_FrameCounter', 0)
    load = u.site(wait, 0x24, 0xf94672d5)
    adrp = u.word(load-4)
    pages = ((adrp >> 29) & 3) | (((adrp >> 5) & 0x7ffff) << 2)
    page = ((load-4) & ~4095) + ((pages ^ 0x100000) - 0x100000)*4096
    check(page + ((u.word(load) >> 10) & 4095)*8 == counter, 'wrong WaitVSync counter')
    define('OFF_vsync_counter', counter, 's_FrameCounter, load f94672d5')
    define('OFF_SetFrameTimeNanos', u.site('SetFrameTimeNanos(long)', 0, 0xf81e0ffe),
           'SetFrameTimeNanos(long) f81e0ffe')
    out.append('\n/* Optional diagnostics only. A skipped wait supplies no timestamp. */')
    for key, symbol, delta, old, new in [
            ('VSync', wait, 0x2c, 0x540000aa, 0x14000005),
            ('Choreographer', 'ChoreographerJava::ChoreographerJava(char const*)',
             0x150, 0x17fffff9, 0x14000001)]:
        define('OFF_'+key+'_wait_site', u.site(symbol, delta, old), symbol)
        define('UNITY_'+key.upper()+'_FROM', old, 'stock')
        define('UNITY_'+key.upper()+'_TO', new, 'branch to unlock')

    out.extend(['', '/* Check every from word before changing any site. */',
                'static const struct { uint32_t off, from, to36, to39; } unity_region_patches[] = {'])
    indexed = set()
    for symbol, sites in REGIONS.items():
        out.append('    /* '+symbol.rsplit('(', 1)[0]+' */')
        for delta, old, small, large in sites:
            addr = u.site(symbol, delta, old)
            if region_index(old):
                indexed.add(addr)
            out.append(f'    {{0x{addr:x}u, 0x{old:08x}u, 0x{small:08x}u, 0x{large:08x}u}},')
    out.extend(['};', '#define UNITY_REGION_PATCH_COUNT (sizeof unity_region_patches / sizeof unity_region_patches[0])'])
    # Independently search all of .text for the index extracts and address mask.
    found = {u.base+4*i for i, (word,) in enumerate(struct.iter_unpack('<I', u.section('.text')))
             if region_index(word)}
    check(found == indexed, f"unaccounted region index sites: {found ^ indexed}")
    u.verify()
    return '\n'.join(out)+'\n'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('unity', type=Path)
    parser.add_argument('symbols', type=Path)
    parser.add_argument('--debug', type=Path)
    parser.add_argument('-o', '--output', type=Path,
                        default=Path(__file__).resolve().parents[1]/'source/unity_offsets.h')
    args = parser.parse_args()
    header = generate(args)
    inputs = [args.unity, args.symbols, args.debug or args.symbols.with_name('libunity.dbg.so'),
              args.unity.with_name('libmain.so'), args.symbols.with_name('libmain.sym.so')]
    if args.output.exists():
        check(not any(p.exists() and args.output.samefile(p) for p in inputs),
              'output would overwrite input')
    args.output.write_text(header)
    print(f'Wrote {args.output}')
