#!/usr/bin/env python3
"""Does spirv_lift.h keep the picture? Runs a pair of shaders before and after on made-up inputs, at a corner of a triangle, where nothing is
interpolated: position, offset, texture reads and the discard must be the same. Needs gcc and glslang; with arguments, a real pair instead.
Also: a lit pass without its discard shades the same colour where the old one did, and never discards.
usage: test_spirv_lift.py [vertex.spv fragment.spv T O]... | --lit fragment.spv..."""
import math, struct, subprocess, sys, tempfile, zlib
from pathlib import Path
HERE = Path(__file__).resolve().parent
F32 = struct.Struct('<f')
def f32(x):
    try: return F32.unpack(F32.pack(x))[0]
    except OverflowError: return math.copysign(math.inf, x)
def i32(x): return (int(x) + 2**31) % 2**32 - 2**31
def u32(x): return int(x) % 2**32
def rnd(seed, *key): return zlib.crc32(repr((seed,) + key).encode()) / 2**32
class Killed(Exception): pass

class Module:
    def __init__(s, path):
        b = Path(path).read_bytes(); w = struct.unpack('<%dI' % (len(b) // 4), b); s.ins = []; i = 5
        while i < len(w): n = w[i] >> 16; s.ins.append((w[i] & 0xffff, w[i + 1:i + n])); i += n
        s.types, s.const, s.dec, s.vars, s.funcs, fn = {}, {}, {}, {}, {}, None
        for op, a in s.ins:
            if op == 15: s.main = a[1]
            elif op == 71: s.dec.setdefault(a[0], {})[a[1]] = a[2] if len(a) > 2 else 1
            elif 19 <= op <= 33: s.types[a[0]] = (op, a[1:])
            elif op in (41, 42): s.const[a[1]] = op == 41
            elif op == 43: t = s.types[a[0]]; s.const[a[1]] = F32.unpack(struct.pack('<I', a[2]))[0] if t[0] == 22 else i32(a[2]) if t[1][1] else a[2]
            elif op == 44: s.const[a[1]] = [s.const[x] for x in a[2:]]
            elif op == 54: fn = s.funcs[a[1]] = []; fn.append((op, a))
            elif op == 59 and fn is None: s.vars[a[1]] = (s.types[a[0]][1][1], a[2])
            elif fn is not None: fn.append((op, a))
    def zero(s, t):
        op, a = s.types[t]
        return False if op == 20 else 0 if op == 21 else 0.0 if op == 22 else [s.zero(a[0]) for _ in range(a[1])] if op == 23 else [s.zero(a[0]) for _ in range(s.const[a[1]])] if op == 28 else [s.zero(x) for x in a] if op == 30 else None
    def buffer(s, t, seed, key):
        op, a = s.types[t]
        if op == 22: return f32(0.3 + 1.4 * rnd(seed, *key))
        if op == 21: return int(4 * rnd(seed, *key))
        if op == 23: return [s.buffer(a[0], seed, key + (i,)) for i in range(a[1])]
        raise SystemExit('loading a whole block')

def run(m, seed, inputs, watch=None):
    """Outputs by location or name, the reads, the watched value, killed?"""
    mem = {}; log = {'reads': {}, 'watch': None, 'killed': False}
    for v, (t, cls) in m.vars.items():
        d = m.dec.get(v, {})
        if cls in (1, 3, 6):
            mem[v] = m.zero(t)
            if cls == 1:
                key = d.get(30, 'b%s' % d.get(11))
                mem[v] = inputs[key] if key in inputs else m.buffer(t, seed, ('in', key))
    def load(p):
        kind, base, path, t = p
        if kind == 'u':
            if m.types[t][0] in (25, 26, 27): return ('img', base)
            return m.buffer(t, seed, (base,) + path)
        x = base[0]
        for i in path: x = x[i]
        return x
    def store(p, val):
        kind, base, path, t = p
        if not path: base[0] = val; return
        def put(x, path): x = list(x); x[path[0]] = val if len(path) == 1 else put(x[path[0]], path[1:]); return x
        base[0] = put(base[0], path)
    boxes = {v: [x] for v, x in mem.items()}
    def pointer(v):
        t, cls = m.vars[v]; d = m.dec.get(v, {})
        return ('m', boxes[v], (), t) if v in boxes else ('u', (d.get(34), d.get(33)), (), t)
    def vec(f, *xs): return [f(*c) for c in zip(*xs)] if isinstance(xs[0], list) else f(*xs)
    def call(fn, args):
        body = m.funcs[fn]; val = {}; labels = {a[0]: i for i, (op, a) in enumerate(body) if op == 248}; pc = 1; here = prev = None; args = list(args)
        def g(x): return val[x] if x in val else m.const[x] if x in m.const else pointer(x)
        while True:
            op, a = body[pc]; pc += 1; r = None
            if op == 55: r = args.pop(0)
            elif op == 248: prev, here = here, a[0]; continue
            elif op == 247 or op == 246: continue
            elif op == 249: pc = labels[a[0]]; continue
            elif op == 250: pc = labels[a[1] if g(a[0]) else a[2]]; continue
            elif op == 252: raise Killed
            elif op == 253: return None
            elif op == 254: return g(a[0])
            elif op == 245: r = next(g(a[i]) for i in range(2, len(a), 2) if a[i + 1] == prev)
            elif op == 59: t = m.types[a[0]][1][1]; r = ('m', [m.zero(t)], (), t)
            elif op == 61: r = load(g(a[2]))
            elif op == 62: store(g(a[0]), g(a[1])); continue
            elif op == 65:
                k, base, path, t = g(a[2])
                for x in a[3:]:
                    i = g(x); path += (i,); o, ta = m.types[t]; t = ta[i] if o == 30 else ta[0]
                r = (k, base, path, t)
            elif op == 57: r = call(a[2], [g(x) for x in a[3:]])
            elif op == 12:
                e = a[3]; x = [g(y) for y in a[4:]]
                fun = {4: abs, 8: math.floor, 9: math.ceil, 10: lambda v: v - math.floor(v), 13: math.sin, 14: math.cos, 26: lambda p, q: abs(p) ** q, 27: lambda v: math.exp(min(v, 80)), 29: lambda v: 2.0 ** min(v, 120), 30: lambda v: math.log2(max(abs(v), 1e-30)), 31: lambda v: math.sqrt(abs(v)), 32: lambda v: 1 / math.sqrt(abs(v) or 1e-30), 37: min, 38: min, 39: min, 40: max, 41: max, 42: max, 43: lambda v, l, h: min(max(v, l), h), 46: lambda p, q, t: p + (q - p) * t, 48: lambda e, v: float(v >= e)}[e]
                r = vec(lambda *c: f32(fun(*c)) if isinstance(c[0], float) else fun(*c), *x)
            elif op == 79: s = g(a[2]) + g(a[3]); r = [s[i] for i in a[4:]]
            elif op == 80: r = []; [r.extend(g(x)) if isinstance(g(x), list) and m.types[a[0]][0] == 23 else r.append(g(x)) for x in a[2:]]
            elif op == 81:
                r = g(a[2])
                for i in a[3:]: r = r[i]
            elif op == 82: r = list(g(a[3])); r[a[4]] = g(a[2])
            elif op == 86: r = g(a[2])
            elif op == 100: r = g(a[2])
            elif op in (87, 88):
                b = g(a[2])[1]; c = g(a[3]); log['reads'].setdefault(b, []).append(c)
                r = [f32(0.5 + 0.5 * math.sin(sum(x * (1.3 + i + j) for i, x in enumerate(c)) + rnd(seed, b, j))) for j in range(4)]
            elif op == 95: r = [rnd(seed, 'fetch', g(a[2])[1], tuple(g(a[3])), j) for j in range(4)]
            elif op == 131 or op in (129, 133, 136, 141):
                r = vec({129: lambda p, q: f32(p + q), 131: lambda p, q: f32(p - q), 133: lambda p, q: f32(p * q), 136: lambda p, q: f32(p / (q or 1e-30)), 141: lambda p, q: f32(math.fmod(p, q or 1.0))}[op], g(a[2]), g(a[3]))
            elif op == 142: k = g(a[3]); r = [f32(x * k) for x in g(a[2])]
            elif op == 148: r = f32(sum(x * y for x, y in zip(g(a[2]), g(a[3]))))
            elif op == 127: r = vec(lambda p: -p, g(a[2]))
            elif op == 126: r = vec(lambda p: i32(-p), g(a[2]))
            elif op == 124:
                t = m.types[a[0]]; t = m.types[t[1][0]] if t[0] == 23 else t         # made-up integers from a raw buffer become usable numbers
                bits = lambda p: struct.unpack('<I', F32.pack(p))[0] if isinstance(p, float) else u32(p)
                r = vec(lambda p: (0.5 + p if 0 <= p < 64 else F32.unpack(struct.pack('<I', bits(p)))[0]) if t[0] == 22 else i32(bits(p)) if t[1][1] else bits(p), g(a[2]))
            elif op in (109, 110): r = vec(int, g(a[2]))
            elif op in (111, 112): r = vec(float, g(a[2]))
            elif op in (128, 130, 132, 134, 135, 137, 138, 194, 195, 196, 197, 198, 199):
                t = m.types[a[0]]; t = m.types[t[1][0]] if t[0] == 23 else t; w = i32 if t[1][1] else u32
                r = vec(lambda p, q: w({128: lambda: p + q, 130: lambda: p - q, 132: lambda: p * q, 134: lambda: u32(p) // (u32(q) or 1), 135: lambda: int(p / (q or 1)), 137: lambda: u32(p) % (u32(q) or 1), 138: lambda: int(math.fmod(p, q or 1)), 194: lambda: u32(p) >> (q & 31), 195: lambda: i32(p) >> (q & 31), 196: lambda: p << (q & 31), 197: lambda: p | q, 198: lambda: p ^ q, 199: lambda: p & q}[op]()), g(a[2]), g(a[3]))
            elif op == 200: r = vec(lambda p: i32(~p) if m.types[a[0]][1][-1] else u32(~p), g(a[2]))
            elif op == 154: r = any(g(a[2]))
            elif op == 155: r = all(g(a[2]))
            elif op == 168: r = vec(lambda p: not p, g(a[2]))
            elif op in (166, 167): r = vec(lambda p, q: (p or q) if op == 166 else (p and q), g(a[2]), g(a[3]))
            elif op == 169: c = g(a[2]); x, y = g(a[3]), g(a[4]); r = [p if k else q for k, p, q in zip(c, x, y)] if isinstance(c, list) else x if c else y
            elif 170 <= op <= 191:
                f = {170: '==', 171: '!=', 172: '>', 173: '>', 174: '>=', 175: '>=', 176: '<', 177: '<', 178: '<=', 179: '<='}.get(op) or ['==', '==', '!=', '!=', '<', '<', '>', '>', '<=', '<=', '>=', '>='][op - 180]
                r = vec({'==': lambda p, q: p == q, '!=': lambda p, q: p != q, '>': lambda p, q: p > q, '>=': lambda p, q: p >= q, '<': lambda p, q: p < q, '<=': lambda p, q: p <= q}[f], g(a[2]), g(a[3]))
            elif 207 <= op <= 215: r = vec(lambda p: 0.0, g(a[2]))
            else: raise SystemExit('instruction %d is not in this test' % op)
            val[a[1]] = r
            if a[1] == watch: log['watch'] = r
    try: call(m.main, [])
    except Killed: log['killed'] = True
    out = {m.dec.get(v, {}).get(30, 'position'): boxes[v][0] for v, (t, cls) in m.vars.items() if cls == 3}
    return out, log

def flat(x): return [y for e in x for y in flat(e)] if isinstance(x, (list, tuple)) else [x]
def near(a, b, tol=2e-5): a, b = flat(a), flat(b); return len(a) == len(b) and all(p == q or abs(p - q) <= tol * max(1, abs(p), abs(q)) for p, q in zip(a, b))
def check(tool, d, vs, fs, T, O, rounds=60):
    subprocess.run([tool, vs, fs, str(T), str(O), d + '/v', d + '/f'], check=True)
    old, new = (Module(vs), Module(fs)), (Module(d + '/v'), Module(d + '/f')); killed = 0; moved = 0.0
    for seed in range(rounds):
        o1, _ = run(old[0], seed, {}); o2, _ = run(new[0], seed, {})
        extra = set(o2) - set(o1); assert len(extra) == 1 and all(o1[k] == o2[k] for k in o1), 'the vertex shader writes something else'
        c1, l1 = run(old[1], seed, o1, O); c2, l2 = run(new[1], seed, o2, O)
        assert near(l1['watch'], l2['watch']), (seed, 'offset', l1['watch'], l2['watch'])
        assert l1['killed'] == l2['killed'] and near(list(c1.values()), list(c2.values()), 1e-3), (seed, 'result', l1['killed'], l2['killed'])
        killed += l1['killed']; moved = max(moved, *map(abs, l1['watch']))
    assert moved > 0, 'the inputs move nothing: this proves nothing'
    print('ok: %s + %s, %d rounds, %d discarded, largest offset %.3g' % (Path(vs).stem, Path(fs).stem, rounds, killed, moved))

def check_lit(tool, d, fs, rounds=40):
    subprocess.run([tool, fs, fs, d + '/n'], check=True); old, new = Module(fs), Module(d + '/n'); killed = 0
    for seed in range(rounds):
        c1, l1 = run(old, seed, {}); c2, l2 = run(new, seed, {}); killed += l1['killed']
        assert not l2['killed'] and (l1['killed'] or c1 == c2), (seed, l1, l2)
    print('ok: %s without its discard, %d of %d rounds would have been discarded' % (Path(fs).stem, killed, rounds)); return killed

VERT = '''#version 450
layout(location=0) in vec4 p; layout(location=0) out vec4 uv; layout(location=1) out vec4 world; layout(location=2) flat out uint n;
layout(set=1,binding=1) uniform B { mat4 m; float time; };
void main() { world = vec4(p.xyz * m[0].x + time, 1.0); uv = p; n = uint(gl_InstanceIndex) & 3u; gl_Position = p * m[1].y; }'''
FRAG = '''#version 450
layout(location=0) in vec4 uv; layout(location=1) in vec4 world; layout(location=2) flat in uint n; layout(location=0) out vec4 o;
layout(set=1,binding=0) uniform A { vec4 size; float time, strength, cut; }; layout(set=0,binding=2) uniform sampler3D area; layout(set=0,binding=1) uniform sampler2D fine, base;
void main() { vec2 q = world.xz * 0.2 + time; float w; if (n > 1u) { w = strength * 2.0; } else { w = strength; }
  float k = clamp(texture(area, world.xyz).a, 0.1, 0.9) * w; float b = sin(q.x) * sqrt(dot(q, q)), t = texture(fine, world.xy * 10.0).x;
  float f = t * k * 3.0 + b * 0.1; vec2 off = vec2(f) / size.xy; vec4 c = texture(base, uv.xy + off); if (c.a < cut * 0.5) discard; o = c; }'''
if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as d:
        Path(d, 't.c').write_text('''#include <stdio.h>
#include "spirv_lift.h"
static uint32_t *rd(const char *p, size_t *n) { FILE *f = fopen(p, "rb"); if (!f) exit(2); fseek(f, 0, SEEK_END); *n = (size_t)ftell(f) / 4; rewind(f); uint32_t *w = malloc(*n * 4); if (fread(w, 4, *n, f) != *n) exit(2); fclose(f); return w; }
static void wr(const char *p, spv_buf *b) { FILE *f = fopen(p, "wb"); fwrite(b->w, 4, b->n, f); fclose(f); free(b->w); }
int main(int c, char **a) { size_t vn, fn; uint32_t *v = rd(a[1], &vn), *f = rd(a[2], &fn); spv_buf vo, fo;
  if (c == 3) { uint32_t t = 0, o = 0; int r = spirv_find_wind(f, fn, &t, &o); printf("%d %u %u", r, t, o); return 0; }
  if (c == 4) { if (!spirv_no_discard(v, vn, &fo)) { puts("refused"); return 1; } wr(a[3], &fo); return 0; }
  if (c != 7 || !spirv_lift(v, vn, f, fn, (uint32_t)atoi(a[3]), (uint32_t)atoi(a[4]), &vo, &fo)) { puts("refused"); return 1; }
  wr(a[5], &vo); wr(a[6], &fo); return 0; }''')
        subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-trap=all', '-I', str(HERE / '../source'), d + '/t.c', '-o', d + '/t'], check=True)
        a = sys.argv[1:]
        if a[:1] == ['--lit']:
            for f in a[1:]: check_lit(d + '/t', d, f)
            sys.exit()
        if a:
            for i in range(0, len(a), 4): check(d + '/t', d, *a[i:i + 4][:2], int(a[i + 2]), int(a[i + 3]))
            sys.exit()
        for n, src in (('v.vert', VERT), ('f.frag', FRAG)):
            Path(d, n).write_text(src); subprocess.run(['glslangValidator', '--quiet', '-V100', d + '/' + n, '-o', d + '/' + n + '.spv'], check=True)
        body = next(iter(Module(d + '/f.frag.spv').funcs.values())); T = O = 0; samples = []
        for op, x in body:
            if op == 87: samples.append(x[1])
            if op == 81 and len(samples) == 2 and x[2] == samples[1]: T = x[1]
            if op == 136: O = x[1]
        check(d + '/t', d, d + '/v.vert.spv', d + '/f.frag.spv', T, O)
        find = lambda f: tuple(map(int, subprocess.run([d + '/t', f, f], capture_output=True, text=True, check=True).stdout.split()))
        assert find(d + '/f.frag.spv') == (2, T, O) and find(d + '/v.vert.spv')[0] == 0, 'finds the wrong place'
        assert 0 < check_lit(d + '/t', d, d + '/f.frag.spv') < 40
        for bad in ((T, T), (O, O), (1, 1)): assert subprocess.run([d + '/t', d + '/v.vert.spv', d + '/f.frag.spv', str(bad[0]), str(bad[1]), d + '/x', d + '/y'], capture_output=True).returncode == 1, 'took a wrong id'
        assert subprocess.run([d + '/t', d + '/f.frag.spv', d + '/v.vert.spv', str(T), str(O), d + '/x', d + '/y'], capture_output=True).returncode == 1, 'took a swapped pair'
        assert subprocess.run([d + '/t', d + '/v.vert.spv', d + '/v.vert.spv', d + '/x'], capture_output=True).returncode == 1, 'nothing to discard'
        print('ok: wrong ids and a swapped pair are refused')
