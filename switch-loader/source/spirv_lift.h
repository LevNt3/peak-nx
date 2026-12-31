/* spirv_lift.h -- moves slow, smooth work from a fragment shader into its vertex shader. No dependencies: test_spirv_lift.py runs it on a PC. MIT.
 *
 * PEAK's foliage works out the wind for every pixel of every leaf, in the depth, shadow and motion vector passes too: simplex
 * noise, a volume texture, the plant's size from its matrix, 400 instructions. The result, a texture offset O, depends on the
 * pixel only through one fine noise texture T, and as O = A * T + B. A and B change over metres, so the corners of a triangle
 * are enough. Both programs of a pair are rewritten: the vertex shader gets a copy of the fragment shader up to O, runs it for
 * T = 0 and T = 1 and hands over A and B; the fragment shader uses them. What is unused after that, the driver removes.
 *
 * spirv_find_wind knows PEAK's foliage by the few instructions around T and returns the ids of T and O. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint32_t *w; size_t n, cap; int bad; } spv_buf;
static inline void spv_put(spv_buf *b, const uint32_t *w, size_t n) {
  if (b->bad || !n) return;
  if (b->n + n > b->cap) {
    const size_t cap = (b->n + n) * 2; uint32_t *p = (uint32_t *)realloc(b->w, cap * 4);
    if (!p) { b->bad = 1; return; }
    b->w = p; b->cap = cap;
  }
  memcpy(b->w + b->n, w, n * 4); b->n += n;
}
#define SPV_OP(b, op, ...) do { const uint32_t a_[] = { 0, __VA_ARGS__ }; const size_t at_ = (b)->n; spv_put(b, a_, sizeof a_ / 4); if (!(b)->bad) (b)->w[at_] = (uint32_t)(sizeof a_ / 4) << 16 | (op); } while (0)

/* Is word k of this instruction an id? -1: an instruction this does not know, or that a vertex shader must not run. */
static inline int spv_is_id(uint32_t op, size_t k) {
  switch (op) {
    case 11: case 21: case 22: case 71: case 72: case 247: return k == 1;
    case 23: case 24: case 25: case 43: case 62: case 246: return k <= 2;
    case 32: return k != 2;
    case 54: case 59: return k != 3;
    case 61: case 81: case 250: return k <= 3;
    case 79: case 82: return k <= 4;
    case 12: return k != 4;
    case 87: case 88: case 95: return k != 5;
    case 89: case 90: return k != 6;
    case 1: case 19: case 20: case 26: case 27: case 28: case 29: case 30: case 33: case 41: case 42: case 44: case 46: case 56: case 65: case 80: case 86: case 100: case 245: case 248: case 249: return 1;
    default: return (op >= 109 && op <= 205) ? 1 : -1;                    /* conversions, arithmetic, comparisons, bits */
  }
}
static inline uint32_t spv_result(const uint32_t *w) {                    /* the id an instruction defines, or 0 */
  const uint32_t op = w[0] & 0xffff;
  if (op == 11 || (op >= 19 && op <= 33) || op == 248) return w[1];
  if (op == 56 || op == 62 || op == 71 || op == 72 || (op >= 246 && op <= 253) || op < 12 || (op >= 14 && op <= 17)) return op == 1 ? w[2] : 0;
  return w[0] >> 16 > 2 ? w[2] : 0;
}
/* The id of a type or constant without decorations: an existing one, or a new one at the end of `add`. w[1 or 2] is its own id. */
static inline uint32_t spv_global(const uint32_t *m, size_t end, spv_buf *add, const uint32_t *w, uint32_t fresh) {
  const size_t l = w[0] >> 16, own = (w[0] & 0xffff) >= 41 ? 2 : 1;
  for (int p = 0; p < 2; p++) {
    const uint32_t *b = p ? add->w : m; const size_t n = p ? add->n : end;
    for (size_t i = p ? 0 : 5; i < n; i += b[i] >> 16) {
      if (b[i] != w[0]) continue;
      size_t k = 1; while (k < l && (k == own || b[i + k] == w[k])) k++;
      if (k == l) return b[i + own];
    }
  }
  const size_t at = add->n; spv_put(add, w, l); if (!add->bad) add->w[at + own] = fresh;
  return fresh;
}

typedef struct { uint32_t id, cls, type, loc; } spv_io;                   /* an input or output; type: what it points to */
typedef struct { const uint32_t *w; size_t n, entry, types, funcs; spv_io io[32]; int ios; } spv_mod;
static inline int spv_open(spv_mod *m, const uint32_t *w, size_t n, uint32_t model) {
  memset(m, 0, sizeof *m); m->w = w; m->n = n;
  if (n < 5 || w[0] != 0x07230203 || w[1] > 0x00010300 || w[3] > 1u << 20) return 0;
  size_t i, l;
  for (i = 5; i < n && (l = w[i] >> 16) && i + l <= n; i += l) {
    const uint32_t op = w[i] & 0xffff;
    if (op == 10) return 0;                                               /* an extension: not from Unity */
    if (op == 15) { if (m->entry || w[i + 1] != model) return 0; m->entry = i; }
    if (!m->types && op >= 19 && op <= 59) m->types = i;
    if (!m->funcs && op == 54) m->funcs = i;
    if (op == 59 && !m->funcs && (w[i + 3] == 1 || w[i + 3] == 3)) {
      if (m->ios == 32) return 0;
      spv_io *v = &m->io[m->ios++]; v->id = w[i + 2]; v->cls = w[i + 3]; v->loc = ~0u;
      for (size_t k = 5; k < i; k += w[k] >> 16) {
        if ((w[k] & 0xffff) == 32 && w[k + 1] == w[i + 1]) v->type = w[k + 3];
        if ((w[k] & 0xffff) == 71 && w[k + 1] == v->id && w[k + 2] == 30) v->loc = w[k + 3];
      }
    }
  }
  return i == n && m->entry && m->types && m->funcs && m->entry < m->types;
}
/* Puts a module back together: m with an input or output variable `var` and the new parts at their places. */
static inline void spv_close(spv_buf *o, const spv_mod *m, uint32_t bound, const spv_buf *caps, uint32_t var, uint32_t loc, const spv_buf *decs, const spv_buf *globals, const spv_buf *funcs) {
  const uint32_t *w = m->w; const size_t e = m->entry, l = w[e] >> 16; const uint32_t head = (uint32_t)(l + 1) << 16 | 15;
  spv_put(o, w, 5); if (!o->bad) o->w[3] = bound;
  if (caps) spv_put(o, caps->w, caps->n);
  spv_put(o, w + 5, e - 5); spv_put(o, &head, 1); spv_put(o, w + e + 1, l - 1); spv_put(o, &var, 1);
  spv_put(o, w + e + l, m->types - e - l);
  if (decs) spv_put(o, decs->w, decs->n);
  SPV_OP(o, 71, var, 30, loc);
  spv_put(o, w + m->types, m->funcs - m->types); spv_put(o, globals->w, globals->n);
  spv_put(o, funcs->w, funcs->n);
}

/* 1: *vo and *fo hold the new pair (free their w). 0: not a pair this can be done to. */
static inline int spirv_lift(const uint32_t *v, size_t vn, const uint32_t *f, size_t fn, uint32_t T, uint32_t O, spv_buf *vo, spv_buf *fo) {
  spv_mod V, F; spv_buf caps = {0}, decs = {0}, glob = {0}, func = {0}, fglob = {0}, ffunc = {0};
  memset(vo, 0, sizeof *vo); memset(fo, 0, sizeof *fo);
  if (!spv_open(&V, v, vn, 0) || !spv_open(&F, f, fn, 4)) return 0;
  const uint32_t VB = v[3], FB = f[3]; uint32_t next = VB + FB, ok = 0, tt = 0, ot = 0, loc = 0;
  uint32_t *map = (uint32_t *)calloc(FB, 4), t[260]; uint8_t *have = (uint8_t *)calloc(FB, 1);   /* fragment id -> vertex id; defined in the copy */
  size_t i, l, cut = 0, ret = 0;
  if (!map || !have) goto out;
  for (i = 0; i < FB; i++) map[i] = VB + (uint32_t)i;
#define GO goto out
#define TAKE(at) do { l = f[at] >> 16; if (l > 260) GO; t[0] = f[at]; for (size_t k_ = 1; k_ < l; k_++) { const int id_ = spv_is_id(f[at] & 0xffff, k_); if (id_ < 0 || (id_ && f[(at) + k_] >= FB)) GO; t[k_] = id_ ? map[f[(at) + k_]] : f[(at) + k_]; } } while (0)

  /* the fragment shader's capabilities, types, constants and variables; its inputs and outputs become private */
  for (i = 5; i < F.funcs; i += f[i] >> 16) {
    const uint32_t op = f[i] & 0xffff;
    if (op == 17 && f[i + 1] != 51) {                                     /* not the one for derivatives */
      size_t k = 5; while (k < V.entry && !(v[k] == f[i] && v[k + 1] == f[i + 1])) k += v[k] >> 16;
      if (k >= V.entry) spv_put(&caps, f + i, 2);
    }
    if (op != 11 && (op < 19 || op > 59)) continue;
    TAKE(i);
    const uint32_t own = spv_result(f + i); if (!own || own >= FB) GO;
    if (op == 32 && (t[2] == 1 || t[2] == 3)) t[2] = 6;
    if (op == 59 && (t[3] == 1 || t[3] == 3)) t[3] = 6;
    have[own] = 1;
    if (op == 11) {                                                       /* the vertex shader has the same maths library */
      size_t k = 5; while (k < V.entry && !((v[k] & 0xffff) == 11 && v[k] == f[i] && !memcmp(v + k + 2, f + i + 2, (l - 2) * 4))) k += v[k] >> 16;
      if (k >= V.entry) GO;
      map[own] = v[k + 1]; have[own] = 0;
    } else if ((op >= 28 && op <= 30) || op == 59) spv_put(&glob, t, l);  /* may be decorated: its own copy */
    else { const uint32_t is = spv_global(v, V.funcs, &glob, t, map[own]); if (is != map[own]) { map[own] = is; have[own] = 0; } }
  }

  /* the function, up to the offset */
  for (i = F.funcs; i < fn && !cut; i += f[i] >> 16) {
    if (f[i + 2] == T && (f[i] & 0xffff) == 81) tt = f[i + 1];
    if (f[i + 2] == O && (f[i] & 0xffff) == 136) { ot = f[i + 1]; cut = i; }
  }
  if (!cut || !tt) GO;
  {
    const uint32_t fty = (t[0] = 4u << 16 | 33, t[2] = map[ot], t[3] = map[tt], spv_global(v, V.funcs, &glob, t, next)); next += fty == next;
    for (i = F.funcs; i <= cut; i += f[i] >> 16) {
      const uint32_t op = f[i] & 0xffff, own = spv_result(f + i);
      TAKE(i);
      if (own && own < FB) have[own] = 1;
      if (op == 54) {
        if (i != F.funcs) GO;
        t[1] = map[ot]; t[4] = fty; spv_put(&func, t, l);
        SPV_OP(&func, 55, map[tt], map[T]); continue;
      }
      if (op == 57) GO;
      if (own == T) continue;
      if (op == 87) {                                                     /* a vertex shader has no derivatives: the finest level */
        if (l != 5) GO;
        const uint32_t z[4] = { 4u << 16 | 43, map[tt], 0, 0 }, zero = spv_global(v, V.funcs, &glob, z, next); next += zero == next;
        SPV_OP(&func, 88, t[1], t[2], t[3], t[4], 2, zero); continue;
      }
      spv_put(&func, t, l);
    }
    SPV_OP(&func, 254, map[O]); SPV_OP(&func, 56);
  }
  for (i = F.funcs; i < cut; i += f[i] >> 16) {                           /* every branch must stay inside the copy */
    const uint32_t op = f[i] & 0xffff; l = f[i] >> 16;
    if (op >= 246 && op <= 250 && op != 248) for (size_t k = 1; k < l; k++) if (spv_is_id(op, k) && !have[f[i + k]]) GO;
  }
  for (i = 5; i < F.types; i += f[i] >> 16) {
    const uint32_t op = f[i] & 0xffff; int io = 0;
    if ((op != 71 && op != 72) || f[i + 1] >= FB || !have[f[i + 1]]) continue;
    if (f[i + 1] == T) continue;
    for (int k = 0; k < F.ios; k++) io |= F.io[k].id == f[i + 1];
    if (io && op == 71 && f[i + 2] != 0) continue;                        /* RelaxedPrecision may stay */
    TAKE(i); spv_put(&decs, t, l);
  }

  /* the end of the vertex shader: its outputs are the fragment shader's inputs */
  for (i = V.funcs; i < vn; i += v[i] >> 16) { if ((v[i] & 0xffff) == 253) { if (ret) GO; ret = i; } if ((v[i] & 0xffff) == 56 && !ret) GO; if ((v[i] & 0xffff) == 56) break; }
  if (!ret || v[V.funcs + 2] != v[V.entry + 2]) GO;
  for (int k = 0; k < V.ios; k++) if (V.io[k].cls == 3 && V.io[k].loc != ~0u && V.io[k].loc >= loc) loc = V.io[k].loc + 1;
  {
    spv_buf main = {0}; uint32_t vec4, ptr, zero, one;
    spv_put(&main, v + V.funcs, ret - V.funcs);
    for (int k = 0; k < F.ios; k++) {
      if (F.io[k].cls != 1 || F.io[k].loc == ~0u) continue;
      int j = 0; while (j < V.ios && !(V.io[j].cls == 3 && V.io[j].loc == F.io[k].loc && V.io[j].type == map[F.io[k].type])) j++;
      if (j == V.ios || F.io[k].loc >= loc) { free(main.w); GO; }
      SPV_OP(&main, 61, V.io[j].type, next, V.io[j].id); SPV_OP(&main, 62, map[F.io[k].id], next); next++;
    }
    t[0] = 4u << 16 | 23; t[2] = map[tt]; t[3] = 4; vec4 = spv_global(v, V.funcs, &glob, t, next); next += vec4 == next;
    t[0] = 4u << 16 | 32; t[2] = 3; t[3] = vec4; ptr = spv_global(v, V.funcs, &glob, t, next); next += ptr == next;
    t[0] = 4u << 16 | 43; t[1] = map[tt]; t[3] = 0; zero = spv_global(v, V.funcs, &glob, t, next); next += zero == next;
    t[3] = 0x3f800000; one = spv_global(v, V.funcs, &glob, t, next); next += one == next;
    const uint32_t r = next; next += 5;
    SPV_OP(&glob, 59, ptr, r, 3);
    SPV_OP(&main, 57, map[ot], r + 1, map[f[F.funcs + 2]], zero);
    SPV_OP(&main, 57, map[ot], r + 2, map[f[F.funcs + 2]], one);
    SPV_OP(&main, 131, map[ot], r + 3, r + 2, r + 1);
    SPV_OP(&main, 80, vec4, r + 4, r + 3, r + 1);
    SPV_OP(&main, 62, r, r + 4);
    spv_put(&main, v + ret, vn - ret); spv_put(&main, func.w, func.n);
    spv_close(vo, &V, next, &caps, r, loc, &decs, &glob, &main);
    ok = !(main.bad || caps.bad || decs.bad || glob.bad || func.bad || vo->bad);
    free(main.w);
  }

  /* the fragment shader: the offset from A and B */
  {
    uint32_t n2 = FB, vec4, ptr;
    t[0] = 4u << 16 | 23; t[2] = tt; t[3] = 4; vec4 = spv_global(f, F.funcs, &fglob, t, n2); n2 += vec4 == n2;
    t[0] = 4u << 16 | 32; t[2] = 1; t[3] = vec4; ptr = spv_global(f, F.funcs, &fglob, t, n2); n2 += ptr == n2;
    const uint32_t r = n2; n2 += 5;
    SPV_OP(&fglob, 59, ptr, r, 1);
    spv_put(&ffunc, f + F.funcs, cut - F.funcs);
    SPV_OP(&ffunc, 61, vec4, r + 1, r);
    SPV_OP(&ffunc, 79, ot, r + 2, r + 1, r + 1, 0, 1);
    SPV_OP(&ffunc, 79, ot, r + 3, r + 1, r + 1, 2, 3);
    SPV_OP(&ffunc, 142, ot, r + 4, r + 2, T);
    SPV_OP(&ffunc, 129, ot, O, r + 4, r + 3);
    l = f[cut] >> 16; spv_put(&ffunc, f + cut + l, fn - cut - l);
    spv_close(fo, &F, n2, NULL, r, loc, NULL, &fglob, &ffunc);
    ok = ok && !(fglob.bad || ffunc.bad || fo->bad);
  }
out:
  free(map); free(have); free(caps.w); free(decs.w); free(glob.w); free(func.w); free(fglob.w); free(ffunc.w);
  if (!ok) { free(vo->w); free(fo->w); memset(vo, 0, sizeof *vo); memset(fo, 0, sizeof *fo); }
  return (int)ok;
#undef TAKE
#undef GO
}

/* A pass that only draws where the depth is equal to that of an earlier pass needs no discard of its own: the earlier pass did not write the
 * pixels with holes. Every "if (hole) discard;" becomes an empty if. This way the two passes can never disagree about a hole.
 * 1: *o is the new shader (free its w). 0: a discard this does not know, or none. */
static inline int spirv_no_discard(const uint32_t *w, size_t n, spv_buf *o) {
  size_t i, l, kills = 0; memset(o, 0, sizeof *o);
  if (n < 5 || w[0] != 0x07230203) return 0;
  for (i = 5; i < n && (l = w[i] >> 16) && i + l <= n; i += l) if (w[i] == (1u << 16 | 252)) {
    /* the block is only the label and the kill, and the instructions before it are the selection that jumps over it */
    const uint32_t *b = w + i - 2;
    if (i < 14 || b[0] != (2u << 16 | 248) || b[-4] != (4u << 16 | 250) || b[-7] != (3u << 16 | 247) || b[-2] != b[1] || b[-1] != b[-6]) { free(o->w); o->w = NULL; return 0; }
    SPV_OP(o, 249, b[-6]); kills++;
  } else spv_put(o, w + i, l);
  if (i != n || !kills || o->bad) { free(o->w); o->w = NULL; return 0; }
  spv_buf head = {0}; spv_put(&head, w, 5); spv_put(&head, o->w, o->n); free(o->w); *o = head;
  return !o->bad;
}

/* PEAK's foliage is known by its wind: something times 3, plus something times 0.1, and the first division of two numbers after that is the
 * offset O. 2: and the something is a red channel T, times one or two values, so it can be lifted. 1: foliage, but T is further away. 0: no foliage. */
static inline int spirv_find_wind(const uint32_t *w, size_t n, uint32_t *T, uint32_t *O) {
  enum { NONE, SAMPLE, RED, TIMES, TIMES3, TIMES01, SUM };
  uint32_t sample = 0, red = 0, c[2][8]; int step = NONE, cs[2] = { 0, 0 };   /* 3.0 and 0.1: there may be several of one value */ size_t i, l;
  if (n < 5 || w[0] != 0x07230203) return 0;
  for (i = 5; i < n && (l = w[i] >> 16) && i + l <= n; i += l) {
    const uint32_t op = w[i] & 0xffff;
    if (op == 61 || op == 62 || op == 65 || op == 127) continue;          /* loads, stores and signs in between */
    if (step == SUM) {
      if (op != 136) continue;
      for (size_t k = 5; k < i; k += w[k] >> 16) if (w[k] == (4u << 16 | 23) && w[k + 1] == w[i + 1] && w[k + 3] == 2) { *T = red; *O = w[i + 2]; return red ? 2 : 1; }
      continue;
    }
#define TIMES_(x) ({ int hit_ = 0; if (op == 133) for (int k_ = 0; k_ < cs[x]; k_++) hit_ |= w[i + 3] == c[x][k_] || w[i + 4] == c[x][k_]; hit_; })
    if (op == 43 && l == 4) for (int k = 0; k < 2; k++) if (w[i + 3] == (k ? 0x3dcccccdu : 0x40400000u) && cs[k] < 8) c[k][cs[k]++] = w[i + 2];
    if (op == 87) { sample = w[i + 2]; step = SAMPLE; }
    else if (step == SAMPLE && op == 81 && l == 5 && w[i + 3] == sample && !w[i + 4]) { red = w[i + 2]; step = RED; }
    else if (TIMES_(0)) { if (step != TIMES) red = 0; step = TIMES3; }
    else if (step == TIMES3 && TIMES_(1)) step = TIMES01;
    else if (step == TIMES01 && op == 129) step = SUM;
    else step = (step == RED || step == TIMES) && op == 133 ? TIMES : NONE;
#undef TIMES_
  }
  return 0;
}
