// g++ -O1 -fsanitize=undefined,address -Wall test_far_mesh.cpp ../source/far_mesh.cpp ../third_party/meshoptimizer/*.cpp -o t && ./t
// A hilly sheet of 2 x 40 x 40 triangles: shorter lists the coarser they may be, only its own vertices, its edge stays, and nonsense is refused.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
extern "C" int peaknx_simplify(const float *, const float *, int, const uint32_t *, int, float, float, uint32_t *);
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)
int main() {
  const int N = 40, V = (N + 1) * (N + 1); const float size = sqrtf(2);
  std::vector<float> pos, attr; std::vector<uint32_t> in;
  for (int y = 0; y <= N; y++) for (int x = 0; x <= N; x++) {
    const float u = x / (float)N, v = y / (float)N; const float p[] = { u, v, .02f * sinf(6 * u) * sinf(6 * v) }, a[] = { 0, 0, 1, u, v, 1, 1, 1, 1 };
    pos.insert(pos.end(), p, p + 3); attr.insert(attr.end(), a, a + 9);
    if (x < N && y < N) { const uint32_t i = y * (N + 1) + x, q[] = { i, i + 1, i + N + 1, i + 1, i + N + 2, i + N + 1 }; in.insert(in.end(), q, q + 6); }
  }
  const int n = in.size(); int last = n;
  for (float error : { 1 / 1024.f, 1 / 128.f, 1 / 16.f }) {
    std::vector<uint32_t> out(n, ~0u); const int got = peaknx_simplify(pos.data(), attr.data(), V, in.data(), n, size, error, out.data());
    CHECK(got >= 6 && got % 3 == 0 && got < last); last = got;
    float area = 0;
    for (int i = 0; i < got; i += 3) {
      for (int k = 0; k < 3; k++) CHECK(out[i + k] < (uint32_t)V);
      const float *a = &pos[out[i] * 3], *b = &pos[out[i + 1] * 3], *c = &pos[out[i + 2] * 3];
      area += ((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1])) / 2;
    }
    CHECK(fabsf(area - 1) < 4 * error * size + 1e-4f);        // no hole, nothing folded over
    printf("%d of %d at %.4f, ", got / 3, n / 3, error);
  }
  std::vector<uint32_t> out(n); auto run = [&](int v, int count, float s, float e) { return peaknx_simplify(pos.data(), attr.data(), v, in.data(), count, s, e, out.data()); };
  CHECK(!run(V, 0, size, .1f) && !run(V, 4, size, .1f) && !run(2, n, size, .1f) && !run(V - 1, n, size, .1f) && !run(V, n, 0, .1f) && !run(V, n, NAN, .1f) && !run(V, n, size, 0));
  puts("bad lists refused");
}
