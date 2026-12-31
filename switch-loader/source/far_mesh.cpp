/* far_mesh.cpp -- coarser triangle lists for things far away (config.txt far_mesh = 1). FarMesh.cs asks for them while a level loads,
 * out of the user's own game files, and gives them to Unity as levels of detail inside the same mesh. Only triangles
 * change, never vertices, so positions, normals and texture coordinates stay the ones PEAK has. MIT. */
#include <stdint.h>
#include "../third_party/meshoptimizer/meshoptimizer.h"

/* A shorter list in `out` (room for `n`) that lies at most `error` away from the full one, as a part of `size`; returns its length.
 * attr: 9 numbers a vertex: normal, texture coordinate, colour; they count too, so a seam or a bend in the light is not lost. */
extern "C" int peaknx_simplify(const float *pos, const float *attr, int vertices, const uint32_t *in, int n, float size, float error, uint32_t *out) {
  static const float weight[9] = { .5f, .5f, .5f, .5f, .5f, .25f, .25f, .25f, .25f };
  if (n < 3 || n % 3 || vertices < 3 || !(size > 0) || !(error > 0)) return 0;
  for (int i = 0; i < n; i++) if (in[i] >= (uint32_t)vertices) return 0;
  const size_t got = meshopt_simplifyWithAttributes(out, in, n, pos, vertices, 12, attr, 36, weight, 9, nullptr, 0, error * size,
                                                    meshopt_SimplifySparse | meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune, nullptr);
  meshopt_optimizeVertexCache(out, out, got, vertices);
  return (int)got;
}
