/* gcc -fsanitize=address,undefined -Wall test_spirv_trim.c -o t && ./t in.spv out.spv && spirv-val out.spv
 * Exit 1: the shader was refused (it writes depth or coverage, or is no fragment shader) and left alone. */
#include "../source/spirv_trim.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) {
  if (c < 3) return 2;
  FILE *f = fopen(v[1], "rb"); assert(f); fseek(f, 0, SEEK_END); const size_t n = (size_t)ftell(f) / 4; rewind(f);
  uint32_t *b = malloc(n * 4), *k = malloc(n * 4); assert(b && k && fread(b, 4, n, f) == n); fclose(f); memcpy(k, b, n * 4);
  const size_t r = spirv_drop_colour(b, n);
  assert(r <= n && (r || !memcmp(k, b, n * 4)));
  if (r) { f = fopen(v[2], "wb"); assert(f && fwrite(b, 4, r, f) == r); fclose(f); }
  free(b); free(k);
  return !r;
}
