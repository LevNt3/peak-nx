#!/bin/sh
# Which fragment shaders may be left out of a depth pass (spirv_does_nothing). Needs gcc and glslangValidator. usage: test_spirv_empty.sh
set -e; here=$(dirname "$0"); d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
cat > "$d/t.c" <<'C'
#include <assert.h>
#include <stdio.h>
#include "spirv_trim.h"
int main(int c, char **v) { FILE *f = fopen(v[1], "rb"); static uint32_t w[1 << 18]; const size_t n = fread(w, 4, 1 << 18, f); const size_t r = spirv_drop_colour(w, n); puts(!r ? "refused" : spirv_does_nothing(w, r) ? "nothing" : "effect"); return c - 2; }
C
gcc -std=gnu11 -Wall -Werror -fsanitize=undefined,address -I"$here/../source" "$d/t.c" -o "$d/t"
t() { want=$1; name=$2; printf '#version 450\nlayout(location=0) out vec4 o; layout(location=0) in vec4 i; layout(set=0,binding=0) uniform sampler2D s;\n%s\n' "$3" > "$d/a.frag"
  glslangValidator --quiet -V100 "$d/a.frag" -o "$d/a.spv" >/dev/null 2>&1; got=$("$d/t" "$d/a.spv"); [ "$got" = "$want" ] || { echo "$name: $got, should be $want"; exit 1; }; }
t nothing "a colour"            'void main() { o = texture(s, i.xy) * i; }'
t nothing "loops and functions" 'vec4 q(inout vec4 a, out float b) { b = a.x; a *= 2.0; return a; } vec4 g[3]; void main() { float b; vec4 v = i; for (int k = 0; k < 3; k++) { g[k] = q(v, b); g[k].y += b; } o = g[1]; }'
t nothing "reading a buffer"    'layout(set=0,binding=1) readonly buffer B { vec4 b[]; }; void main() { o = b[int(i.x)]; }'
t effect  "discard"             'void main() { if (texture(s, i.xy).a < 0.5) discard; o = i; }'
t effect  "discard in a function" 'void f(float a) { if (a < 0.5) discard; } void main() { f(i.x); o = i; }'
t effect  "writing a buffer"    'layout(set=0,binding=1) buffer B { vec4 b[]; }; void main() { b[int(i.x)].y = i.y; o = i; }'
t effect  "writing an image"    'layout(set=0,binding=1,rgba8) uniform writeonly image2D m; void main() { imageStore(m, ivec2(i.xy), i); o = i; }'
t effect  "an atomic"           'layout(set=0,binding=1) buffer B { uint b; }; void main() { atomicAdd(b, 1u); o = i; }'
t refused "its own depth"       'void main() { gl_FragDepth = i.x; o = i; }'
t refused "its own coverage"    'void main() { gl_SampleMask[0] = int(i.x); o = i; }'
echo ok
