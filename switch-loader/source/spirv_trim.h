/* spirv_trim.h -- a fragment shader without the colour that nobody reads. No dependencies: test_spirv_trim.c runs it on a PC. MIT.
 *
 * Unity generates every pass of a shader from the same code. PEAK's foliage shader works out the whole lit colour (all
 * lights, the shadow map, seven textures) in its depth and shadow passes too, where no colour is written, and the
 * driver compiles what it is given. Without the outputs its dead code removal keeps only the cut-out: 1436
 * instructions become 361. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Turns every colour output into a private variable, in place, and returns the new length in words (never longer).
 * 0: not a shader this can be done to; it is left as it was. */
static inline size_t spirv_drop_colour(uint32_t *w, size_t words) {
  enum { ENTRY = 15, POINTER = 32, FUNCTION = 54, VARIABLE = 59, DECORATE = 71, OUTPUT = 3, PRIVATE = 6, BUILTIN = 11, LOCATION = 30, MAX = 8 };
  uint32_t out[MAX]; int n = 0, located = 0, fragment = 0, entries = 0;
  if (words < 5 || w[0] != 0x07230203 || w[1] > 0x00010300) return 0;    /* from 1.4 on, the interface lists all variables */
  size_t i, l;
#define EACH_OP for (i = 5; i < words && (l = w[i] >> 16) && i + l <= words; i += l)
#define OP (w[i] & 0xffff)
#define IS_OUT(id) ({ int k_ = 0; while (k_ < n && out[k_] != (id)) k_++; k_ < n; })
  EACH_OP {
    if (OP == ENTRY) { entries++; fragment = w[i + 1] == 4; }
    if (OP == VARIABLE && w[i + 3] == OUTPUT) { if (n == MAX || l != 4) return 0; out[n++] = w[i + 2]; }
  }
  if (i != words || entries != 1 || !fragment || !n) return 0;
  EACH_OP {
    if (OP == DECORATE && IS_OUT(w[i + 1])) { if (w[i + 2] == BUILTIN) return 0; if (w[i + 2] == LOCATION) located++; }   /* depth or coverage */
    if (OP == 72 && w[i + 3] == BUILTIN) return 0;                        /* builtins in a block: not from Unity */
  }
  if (located != n) return 0;

  size_t o = 5;
  for (i = 5; i < words; i += l) {
    l = w[i] >> 16;
    const uint32_t op = OP; const size_t at = o;
    if (op == DECORATE && IS_OUT(w[i + 1]) && w[i + 2] != 0) continue;   /* RelaxedPrecision may stay */
    if (op == ENTRY) {
      size_t k = i + 3;
      while ((w[k] & 0xff) && (w[k] & 0xff00) && (w[k] & 0xff0000) && (w[k] & 0xff000000)) k++;   /* the entry point's name */
      k++;
      memmove(w + o, w + i, (k - i) * 4); o += k - i;
      for (; k < i + l; k++) if (!IS_OUT(w[k])) w[o++] = w[k];
      w[at] = (uint32_t)(o - at) << 16 | ENTRY;
      continue;
    }
    memmove(w + o, w + i, l * 4); o += l;
    if (op == POINTER && w[at + 2] == OUTPUT) w[at + 2] = PRIVATE;
    else if (op == VARIABLE && w[at + 3] == OUTPUT) w[at + 3] = PRIVATE;
  }
  return o;
#undef IS_OUT
#undef OP
#undef EACH_OP
}

/* After spirv_drop_colour: 1 if running this fragment shader has no effect at all, so the stage can be left out. It must not be able to
 * discard, and may only write its own variables. Anything unknown counts as an effect. */
static inline int spirv_does_nothing(const uint32_t *w, size_t words) {
  if (words < 5 || w[3] > 1u << 20) return 0;
  uint8_t *in = (uint8_t *)calloc(w[3], 1);                              /* id -> storage class + 1, of pointer types and pointers */
  if (!in) return 0;
  int nothing = 1;
  size_t i = 5;
  while (i < words && nothing) {
    const uint32_t op = w[i] & 0xffff, l = w[i] >> 16;
    if (!l || i + l > words) { nothing = 0; break; }
    #define ID(k) (l > (k) && w[i + (k)] < w[3] ? w[i + (k)] : 0)
    if (op == 32) in[ID(1)] = (uint8_t)(w[i + 2] < 254 ? w[i + 2] + 1 : 255);
    else if (op == 59 || (op >= 65 && op <= 67) || op == 70 || op == 55 || op == 57 || op == 83 || op == 169 || op == 245) in[ID(2)] = in[ID(1)];   /* variable, access chains, parameter, call, copy, select, phi */
    else if (op == 62 || op == 63 || op == 64) { const uint8_t c = in[ID(1)]; if (c != 6 + 1 && c != 7 + 1) nothing = 0; }                          /* store, copy: private or function */
    else if (op == 252 || op == 99 || (op >= 227 && op <= 242) || op == 318 || op == 319 || op == 218 || op == 219 || (op >= 4400 && op != 5632 && op != 5633)) nothing = 0;     /* kill, image write, atomics, emit, extensions */
    #undef ID
    i += l;
  }
  free(in);
  return nothing && i == words;
}
