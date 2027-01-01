/* engine_patch.c -- changes to Unity's own code (libunity.so 6000.3.15f1, Android arm64), made in memory before it
 * becomes executable. Every site is compared with what it must hold, so another engine build is refused, not damaged.
 * Offsets are the library's virtual addresses. MIT. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "error.h"
#include "jni_fake.h"
#include "so_util.h"
#include "unity_offsets.h"
#include "util.h"

extern so_module unity_mod;
#define ENGINE(off) ((uintptr_t)unity_mod.load_virtbase + (off))
#define SITE(off)   ((uint32_t *)((char *)unity_mod.load_base + (off)))

/* ---- helpers -------------------------------------------------------------------------------- */
static void patch_word(uint32_t off, uint32_t from, uint32_t to, const char *what) {
  if (*SITE(off) != from) fatal_error("libunity.so is not the build this port was made for\n(%s: %08x, not %08x).", what, *SITE(off), from);
  *SITE(off) = to;
}
/* 16 bytes at `off` become a jump to `fn`. */
static void patch_jump(uint32_t off, void *fn) {
  SITE(off)[0] = 0x58000051u; SITE(off)[1] = 0xd61f0220u;             /* ldr x17, #8; br x17; .quad fn */
  memcpy(SITE(off) + 2, &fn, 8);
}
/* The `bl target` (or `b target`) at `off` calls `fn` instead. The jump there sits in AudioClip's writer, which a player never runs. */
static uint32_t stub = 0xc968b8;                                      /* 768 bytes */
/* A function whose first four instructions work anywhere becomes `fn`; returned is a way to call the original. */
static void *patch_function(uint32_t off, uint32_t first, void *fn, const char *what) {
  patch_word(off, first, first, what);
  if (stub + 32 > 0xc968b8 + 768) fatal_error("Unity stub space exhausted");
  const uint32_t at = stub; stub += 32;
  memcpy(SITE(at), SITE(off), 16);
  patch_jump(at + 16, (void *)ENGINE(off + 16));
  patch_jump(off, fn);
  return (void *)ENGINE(at);
}
static void patch_call(uint32_t off, uint32_t target, void *fn, const char *what) {
  if (stub + 16 > 0xc968b8 + 768) fatal_error("Unity stub space exhausted");
  const uint32_t op = *SITE(off) & 0x80000000u ? 0x94000000u : 0x14000000u;            /* bl, or b as a last call */
  patch_word(off, op | (((int32_t)(target - off) >> 2) & 0x3ffffff), op | (((int32_t)(stub - off) >> 2) & 0x3ffffff), what);
  patch_jump(stub, fn);
  stub += 16;
}

/* ---- quitting ------------------------------------------------------------------------------- */
/* Application.Quit and Application.Unload end in a call on the Java activity; there is none here. */
static void kill_application(void) { jni_quit_requested = 1; }
/* JavaMethod<void>::operator()(): the same call, but not on an object that does not exist. */
static void java_call(void ***method) {
  struct { void *vm; void *env; } scope;
  if ((u64)method < 4096 || !method[0] || !method[0][0]) {
    debugPrintf("[engine] call on a missing Java object skipped, from libunity+0x%lx\n", (u64)__builtin_return_address(0) - ENGINE(0));
    return;
  }
  ((void (*)(void *, const char *))ENGINE(0xaa8d08))(&scope, "AndroidJNI");
  if (!method[3]) ((void (*)(void *, void *))ENGINE(0xa99c00))(method, &scope);
  if (method[3]) ((void (*)(void *, void *, void *, ...))ENGINE(0xa99d3c))(scope.env, method[0][0], method[3]);
  ((void (*)(void *))ENGINE(0xaa8d60))(&scope);
}

/* ---- submitting ----------------------------------------------------------------------------- */
/* early_submit (config.txt, milliseconds, 0: off). Unity hands a frame to the GPU in one piece, when the render thread has recorded all of it.
 * On an island that is about 8 ms after the GPU finished the frame before, and it waits. Here GfxDevice::EndRenderPass also hands over what is
 * recorded so far, if the last time was at least so long ago, through the engine's own GfxDeviceVK::Flush (GL.Flush). The commands and their
 * order stay the same, and only a submit that presents counts for maxQueuedFrames, so a picture is not shown later than before.
 * Unity numbers its submits, marks what a command uses with the number, and after a submit its submit thread frees deleted objects whose number
 * the GPU has finished. Render jobs mark late, while they record. With one submit a picture that is safe: whatever is being recorded was last
 * used in a picture that is not finished. After a submit in the middle it is not, and memory went away under the GPU (the lost GPU, January
 * 2027). So an early part counts as belonging to the picture before, the number stays, and nothing is freed until the picture is complete. */
int bp_early_submit = 1;
static void (*end_render_pass_orig)(void *);
static int g_early;                                     /* render thread: this submit is an early part */
static void submit_part(void *tasks, void *fence, void *semaphore, uint64_t number[2], int presents) {
  const uint64_t before[2] = { number[0] - 1, number[1] };     /* copied by the callee */
  ((void (*)(void *, void *, void *, const uint64_t *, int))ENGINE(0x1237e04))(tasks, fence, semaphore, g_early ? before : number, presents);
  if (!g_early) ++number[0];                            /* in place of the caller; never lower, not even for a moment: the jobs read it */
}
static void free_finished(void *tasks) {
  if (!g_early) ((void (*)(void *))ENGINE(0x12386f4))(tasks);
}
static void end_render_pass(void *device) {
  end_render_pass_orig(device);
  if (*(uintptr_t *)(*(uintptr_t *)device + 0xb70) != ENGINE(0x12880ac)) return;       /* the main thread's recorder, not GfxDeviceVK */
  static u64 last; static uint32_t n;
  if (armTicksToNs(armGetSystemTick() - last) < (u64)bp_early_submit * 1000000) return;
  g_early = 1;
  ((void (*)(void *))ENGINE(0x128342c))(device);
  g_early = 0;
  last = armGetSystemTick();
  if (!n++ || n % 5000 == 0) debugPrintf("[engine] early_submit: %u times\n", n);
}

/* ---- sound ---------------------------------------------------------------------------------- */
/* Long sounds (ambience loops, music) that PEAK's PC build decompresses when they load, 237 MB of them in a level, stay
 * compressed and are decoded while they play: Unity's own "compressed in memory" mode, chosen per clip. The limit leaves
 * out every voice line that BingBongMouth reads the samples of. Called in place of AudioClip::Transfer's last call, with
 * the clip in x20. */
#define CLIP_KEEP_PCM_BYTES (512u << 10)
void (*clip_align_orig)(void *);
void clip_loaded(char *clip) {
  const int channels = *(int *)(clip + 44), hz = *(int *)(clip + 40), format = *(int *)(clip + 136);
  int *load_type = (int *)(clip + 60);
  if (*load_type == 0 && format == 1 && *(float *)(clip + 56) * hz * channels * 2 >= CLIP_KEEP_PCM_BYTES) *load_type = 1;
}
void clip_align(void);
__asm__(".text\n.align 2\n.global clip_align\nclip_align:\n"
        "stp x29, x30, [sp, #-16]!\nadrp x16, clip_align_orig\nldr x16, [x16, :lo12:clip_align_orig]\nblr x16\n"
        "mov x0, x20\nbl clip_loaded\nldp x29, x30, [sp], #16\nret\n");

/* ---- meshes --------------------------------------------------------------------------------- */
/* far_mesh (config.txt). Unity drops its own copy of a mesh once the GPU has it, unless PEAK marked the mesh as readable. Those of a size worth
 * thinning out keep it until FarMesh.cs has looked at them, a moment later. Called in place of Mesh::AwakeFromLoad's Mesh::UploadMeshData;
 * main thread only, like the question below. */
int bp_far_mesh;
static struct { int id[2048]; uint32_t n; } g_kept;
static void mesh_upload(char *mesh, int drop) {
  if ((drop & 1) && bp_far_mesh) {
    const char *shared = *(char **)(mesh + 40);
    const uint64_t triangles = *(uint64_t *)(shared + 176) / (*(int *)(shared + 192) == 1 ? 12 : 6);
    if (triangles >= 100 && triangles <= 10000 && g_kept.n < sizeof g_kept.id / 4) { g_kept.id[g_kept.n++] = *(int *)(mesh + 8); mesh[129] = 1; drop = 0; }
  }
  ((void (*)(void *, int))ENGINE(0x149c500))(mesh, drop);
}
/* DllImport("peaknx"): was this mesh (by instance id, never used twice) kept only for us? Asked once a mesh. */
int peaknx_mesh_kept(int id) {
  for (uint32_t i = 0; i < g_kept.n; i++) if (g_kept.id[i] == id) { g_kept.id[i] = g_kept.id[--g_kept.n]; return 1; }
  return 0;
}

/* ---- shaders -------------------------------------------------------------------------------- */
/* Unity keeps the code of every shader variant in memory until that variant is first used: 256 MB in a level, half of it
 * the level bundle's copies of shaders the game already has. Here equal variants are kept once, packed in groups (they
 * differ little from their neighbours), and one is unpacked when it is compiled. */
typedef struct { void *p; uint16_t label; uint16_t pad[3]; uint64_t size, cap; } Vec;   /* cap: capacity * 2, bit 0 = not owned */
typedef struct { char head[16]; Vec code; char tail[40]; } SubProgram;
_Static_assert(sizeof(SubProgram) == 0x58 && offsetof(SubProgram, code) == 16, "ShaderLab::SubProgram");

#define GROUP_BYTES (256u << 10)
typedef struct { char *data; uint32_t raw, packed, live; } Group;     /* packed == 0: still raw */
typedef struct Variant { struct Variant *next; Group *group; uint64_t h1, h2; uint32_t off, size, refs; } Variant;
#define SLOT(h) ((h) & ((1u << 14) - 1))
static Variant *g_variants[1u << 14];
static Group *g_open, *room_of;
static Mutex g_shader_lock;
static struct { uint32_t variants, shared, unpacked; uint64_t bytes, kept; } g_shader;

static void hash128(const uint8_t *p, size_t n, uint64_t *h1, uint64_t *h2) {
  uint64_t a = 0x9E3779B97F4A7C15ull ^ n, b = 0xC2B2AE3D27D4EB4Full + n;
  for (; n >= 8; p += 8, n -= 8) {
    uint64_t v; memcpy(&v, p, 8);
    a = (a ^ v) * 0xff51afd7ed558ccdull; a ^= a >> 32;
    b = (b + v) * 0xc4ceb9fe1a85ec53ull; b ^= b >> 29;
  }
  uint64_t v = 0; memcpy(&v, p, n);
  *h1 = (a ^ v) * 0xff51afd7ed558ccdull; *h2 = (b + v) * 0xc4ceb9fe1a85ec53ull;
  *h1 ^= *h1 >> 32; *h2 ^= *h2 >> 32;
}
static void group_close(Group *g) {                                   /* g_shader_lock held */
  int (*compress)(const char *, char *, int, int) = (void *)ENGINE(0x15e3204);          /* UNITY_LZ4_compress_default */
  char *out = malloc(g->raw);
  const int n = out ? compress(g->data, out, (int)g->raw, (int)g->raw) : 0;
  if (n > 0 && (uint32_t)n < g->raw) {
    free(g->data);
    char *fit = realloc(out, n);
    g->data = fit ? fit : out; g->packed = n; g_shader.kept += n;
  } else { free(out); g_shader.kept += g->raw; }
}
static void variant_drop(Variant *v) {                                /* g_shader_lock held */
  if (--v->refs) return;
  Variant **at = &g_variants[SLOT(v->h1)];
  while (*at != v) at = &(*at)->next;
  *at = v->next;
  Group *g = v->group;
  if (--g->live == 0 && g != g_open) {
    if (room_of == g) room_of = NULL; /* a destructor can drop the last reference too */
    g_shader.kept -= g->packed ? g->packed : g->raw; free(g->data); free(g);
  }
  free(v);
}
static Variant *variant_keep(const uint8_t *data, uint32_t size) {    /* NULL: no memory for it, the engine keeps its copy */
  uint64_t h1, h2; hash128(data, size, &h1, &h2);
  mutexLock(&g_shader_lock);
  Variant *v = g_variants[SLOT(h1)];
  while (v && (v->h1 != h1 || v->h2 != h2 || v->size != size)) v = v->next;
  if (v) { v->refs++; g_shader.shared++; }
  else if ((v = calloc(1, sizeof *v))) {
    if (g_open && g_open->raw + size > GROUP_BYTES) {
      Group *full = g_open; g_open = NULL;
      if (full->live) group_close(full); else { free(full->data); free(full); }
    }
    if (!g_open && (g_open = calloc(1, sizeof *g_open)) && !(g_open->data = malloc(size > GROUP_BYTES ? size : GROUP_BYTES))) { free(g_open); g_open = NULL; }
    if (!g_open) { free(v); v = NULL; }
    else {
      *v = (Variant){ g_variants[SLOT(h1)], g_open, h1, h2, g_open->raw, size, 1 };
      g_variants[SLOT(h1)] = v;
      memcpy(g_open->data + g_open->raw, data, size);
      g_open->raw += size; g_open->live++;
    }
  }
  if (v) { g_shader.variants++; g_shader.bytes += size; }
  mutexUnlock(&g_shader_lock);
  return v;
}
static bool is_kept(const SubProgram *s) { return s->code.p && s->code.size == 0 && s->code.cap == 1; }

static void subprogram_ctor(SubProgram *s, const Vec *code, void *program, int a, int b, uint64_t label) {
  void (*orig)(SubProgram *, const Vec *, void *, int, int, uint64_t) = (void *)ENGINE(0x97dabc);
  Variant *v = code->size && code->size < 64u << 20 ? variant_keep(code->p, (uint32_t)code->size) : NULL;
  if (!v) { orig(s, code, program, a, b, label); return; }
  const Vec none = { .label = (uint16_t)label, .cap = 1 };
  orig(s, &none, program, a, b, label);
  s->code.p = v;
}
static void subprogram_compile(SubProgram *s, void *compilation) {
  mutexLock(&g_shader_lock);
  if (is_kept(s)) {
    static char *room; static uint32_t room_size;                     /* the group unpacked last: neighbours are often compiled together */
    static uint32_t room_raw;
    Variant *v = s->code.p; Group *g = v->group; const char *raw = g->data;
    if (g->packed) {
      if (room_of != g || room_raw != g->raw) {
        if (room_size < g->raw) { free(room); room = malloc(g->raw); room_size = room ? g->raw : 0; }
        int (*unpack)(const char *, char *, int, int) = (void *)ENGINE(0x15e323c);      /* UNITY_LZ4_decompress_safe */
        if (!room || unpack(g->data, room, (int)g->packed, (int)g->raw) != (int)g->raw) fatal_error("A shader could not be unpacked (%u bytes).", g->raw);
        room_of = g; room_raw = g->raw;
      }
      raw = room;
    }
    s->code.p = NULL;
    ((void (*)(Vec *, uint64_t, int))ENGINE(0x732570))(&s->code, v->size, 1);           /* vector::resize_buffer_nocheck */
    memcpy(s->code.p, raw + v->off, v->size);
    s->code.size = v->size;
    variant_drop(v);
    g_shader.unpacked++;
  }
  mutexUnlock(&g_shader_lock);
  ((void (*)(SubProgram *, void *))ENGINE(0x97e470))(s, compilation);  /* frees the code when it is done */
}
static void subprogram_dtor(SubProgram *s) {
  mutexLock(&g_shader_lock);
  if (is_kept(s)) { variant_drop(s->code.p); s->code.p = NULL; }
  mutexUnlock(&g_shader_lock);
  ((void (*)(SubProgram *))ENGINE(0x97db98))(s);
}

/* ---- sky cubemaps --------------------------------------------------------------------------- */
/* PEAK's handheld profile halves its textures, but Unity's texture limit leaves cubemaps out, and the two night skies are
 * uncompressed: 192 MB, and 350 MB for a moment while one is converted and uploaded. They lose their largest level before
 * that happens: 2048 texels per face for a picture 720 lines high. In place of GfxDeviceVK::UploadTextureCube. */
typedef void UploadCube(void *, uint32_t id, const uint8_t *src, size_t size, int face_bytes, int width, int format, int mips, int flags);
static UploadCube *upload_cube_orig;
static void upload_cube(void *dev, uint32_t id, const uint8_t *src, size_t size, int face_bytes, int width, int format, int mips, int flags) {
  if (width >= 1024 && mips > 1 && src) for (int texel = 3; texel <= 4; texel++) {
    int all = 0;
    for (int i = 0; i < mips; i++) all += (width >> i) * (width >> i) * texel;
    if (all != face_bytes) continue;
    const int top = width * width * texel, rest = face_bytes - top;
    uint8_t *half = malloc(6l * rest);
    if (!half) break;
    for (int f = 0; f < 6; f++) memcpy(half + (size_t)f * rest, src + (size_t)f * face_bytes + top, rest);
    debugPrintf("[engine] cubemap %d -> %d\n", width, width / 2);
    upload_cube_orig(dev, id, half, 6l * rest, rest, width / 2, format, mips - 1, flags);
    free(half);
    return;
  }
  upload_cube_orig(dev, id, src, size, face_bytes, width, format, mips, flags);
}

/* ---- 2D textures without mipmaps ------------------------------------------------------------ */
/* PEAK's handheld profile sets globalTextureMipmapLimit=1, which skips the top mip of mipmapped textures, but UI icons,
 * face parts, guidebook pages and posters ship with mips=1 and stay full size (~320 MB in a level). Halve non-readable
 * RGBA8/RGB24 (>=300x300) and DXT5/BC3 (>=512x512) 2D textures on both the synchronous (UploadTexture2D) and threaded
 * (CreateTexture2DThreaded) upload paths; UVs are normalised, while readable textures (flags & 2), single-channel font
 * atlases, and small/thin LUTs (AreaTex 160x560) stay untouched. */
static struct { uint32_t rgba, bc3; uint64_t saved; } g_tex2d;

static int want_halve_2d(int dim, int w, int h, int mips, int fmt) {
  if (dim != 2 || mips != 1) return 0;
  if ((fmt == 3 || fmt == 4 || fmt == 7 || fmt == 8) && w >= 300 && h >= 300) return (fmt == 3 || fmt == 7) ? 3 : 4;
  if ((fmt == 100 || fmt == 101) && w >= 512 && h >= 512) return 16;
  return 0;
}

static void bc3_decode(const uint8_t blk[16], uint8_t px[16][4]) {
  uint8_t a[8];
  a[0] = blk[0]; a[1] = blk[1];
  if (a[0] > a[1]) {
    for (int i = 1; i <= 6; i++) a[i + 1] = (uint8_t)(((7 - i) * a[0] + i * a[1] + 3) / 7);
  } else {
    for (int i = 1; i <= 4; i++) a[i + 1] = (uint8_t)(((5 - i) * a[0] + i * a[1] + 2) / 5);
    a[6] = 0; a[7] = 255;
  }
  uint64_t ai = 0; memcpy(&ai, blk + 2, 6);
  for (int i = 0; i < 16; i++) px[i][3] = a[(ai >> (3 * i)) & 7];

  const uint16_t c0 = (uint16_t)(blk[8] | (blk[9] << 8)), c1 = (uint16_t)(blk[10] | (blk[11] << 8));
  uint8_t rgb[4][3] = {
    { (uint8_t)(((c0 >> 11) << 3) | (c0 >> 13)), (uint8_t)((((c0 >> 5) & 63) << 2) | (((c0 >> 5) & 63) >> 4)), (uint8_t)(((c0 & 31) << 3) | ((c0 & 31) >> 2)) },
    { (uint8_t)(((c1 >> 11) << 3) | (c1 >> 13)), (uint8_t)((((c1 >> 5) & 63) << 2) | (((c1 >> 5) & 63) >> 4)), (uint8_t)(((c1 & 31) << 3) | ((c1 & 31) >> 2)) },
  };
  /* unlike BC1, BC3 has four colours whichever of the two is larger */
  for (int k = 0; k < 3; k++) { rgb[2][k] = (uint8_t)((2 * rgb[0][k] + rgb[1][k] + 1) / 3); rgb[3][k] = (uint8_t)((rgb[0][k] + 2 * rgb[1][k] + 1) / 3); }
  uint32_t ci; memcpy(&ci, blk + 12, 4);
  for (int i = 0; i < 16; i++) memcpy(px[i], rgb[(ci >> (2 * i)) & 3], 3);
}

static void bc3_encode(const uint8_t px[16][4], uint8_t out[16]) {
  uint8_t min_a = 255, max_a = 0;
  for (int i = 0; i < 16; i++) { if (px[i][3] < min_a) min_a = px[i][3]; if (px[i][3] > max_a) max_a = px[i][3]; }
  out[0] = max_a; out[1] = min_a;
  uint64_t ai = 0;
  if (max_a > min_a) {
    int pal[8] = { max_a, min_a };
    for (int i = 1; i <= 6; i++) pal[i + 1] = ((7 - i) * max_a + i * min_a + 3) / 7;
    for (int i = 0; i < 16; i++) {
      int best = 0, bd = 1000;
      for (int j = 0; j < 8; j++) { int d = (int)px[i][3] - pal[j]; if (d < 0) d = -d; if (d < bd) { bd = d; best = j; } }
      ai |= (uint64_t)best << (3 * i);
    }
  }
  memcpy(out + 2, &ai, 6);

  uint8_t min_c[3] = { 255, 255, 255 }, max_c[3] = { 0, 0, 0 };
  bool any_opaque = false;
  for (int i = 0; i < 16; i++) if (px[i][3]) {
    any_opaque = true;
    for (int k = 0; k < 3; k++) { if (px[i][k] < min_c[k]) min_c[k] = px[i][k]; if (px[i][k] > max_c[k]) max_c[k] = px[i][k]; }
  }
  if (!any_opaque) for (int i = 0; i < 16; i++)
    for (int k = 0; k < 3; k++) { if (px[i][k] < min_c[k]) min_c[k] = px[i][k]; if (px[i][k] > max_c[k]) max_c[k] = px[i][k]; }
  int axis = 0;
  for (int k = 1; k < 3; k++) if (max_c[k] - min_c[k] > max_c[axis] - min_c[axis]) axis = k;
  int mid[3] = { (min_c[0] + max_c[0]) >> 1, (min_c[1] + max_c[1]) >> 1, (min_c[2] + max_c[2]) >> 1 };
  for (int k = 0; k < 3; k++) { int ins = (max_c[k] - min_c[k]) >> 4; min_c[k] += ins; max_c[k] -= ins; }
  for (int k = 0; k < 3; k++) if (k != axis) {
    int cov = 0;
    for (int i = 0; i < 16; i++) if (!any_opaque || px[i][3]) cov += ((int)px[i][axis] - mid[axis]) * ((int)px[i][k] - mid[k]);
    if (cov < 0) { uint8_t t = min_c[k]; min_c[k] = max_c[k]; max_c[k] = t; }
  }
  uint16_t c0 = (uint16_t)(((max_c[0] >> 3) << 11) | ((max_c[1] >> 2) << 5) | (max_c[2] >> 3));
  uint16_t c1 = (uint16_t)(((min_c[0] >> 3) << 11) | ((min_c[1] >> 2) << 5) | (min_c[2] >> 3));
  if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
  out[8] = (uint8_t)c0; out[9] = (uint8_t)(c0 >> 8);
  out[10] = (uint8_t)c1; out[11] = (uint8_t)(c1 >> 8);
  uint32_t ci = 0;
  if (c0 > c1) {
    int rgb[4][3] = {
      { ((c0 >> 11) << 3) | (c0 >> 13), (((c0 >> 5) & 63) << 2) | (((c0 >> 5) & 63) >> 4), ((c0 & 31) << 3) | ((c0 & 31) >> 2) },
      { ((c1 >> 11) << 3) | (c1 >> 13), (((c1 >> 5) & 63) << 2) | (((c1 >> 5) & 63) >> 4), ((c1 & 31) << 3) | ((c1 & 31) >> 2) },
    };
    for (int k = 0; k < 3; k++) { rgb[2][k] = (2 * rgb[0][k] + rgb[1][k] + 1) / 3; rgb[3][k] = (rgb[0][k] + 2 * rgb[1][k] + 1) / 3; }
    for (int i = 0; i < 16; i++) {
      int best = 0, bd = 1 << 30;
      for (int j = 0; j < 4; j++) {
        int dr = (int)px[i][0] - rgb[j][0], dg = (int)px[i][1] - rgb[j][1], db = (int)px[i][2] - rgb[j][2];
        int d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = j; }
      }
      ci |= (uint32_t)best << (2 * i);
    }
  }
  memcpy(out + 12, &ci, 4);
}

static void avg_rgba(uint8_t dst[4], const uint8_t *a, const uint8_t *b, const uint8_t *c, const uint8_t *d) {
  const unsigned w0 = a[3], w1 = b[3], w2 = c[3], w3 = d[3], ws = w0 + w1 + w2 + w3;
  dst[3] = (uint8_t)((ws + 2) >> 2);
  if (ws) for (int k = 0; k < 3; k++) dst[k] = (uint8_t)((a[k] * w0 + b[k] * w1 + c[k] * w2 + d[k] * w3 + (ws >> 1)) / ws);
  else for (int k = 0; k < 3; k++) dst[k] = (uint8_t)((a[k] + b[k] + c[k] + d[k] + 2) >> 2);
}

static uint8_t *halve_2d(int dim, const uint8_t *src, size_t size, int w, int h, int fmt, int mips, int flags,
                         int *nw_out, int *nh_out, size_t *nsz_out) {
  const int kind = src && !(flags & 0x22) ? want_halve_2d(dim, w, h, mips, fmt) : 0;
  if (kind == 3 || kind == 4) {
    if (size != (size_t)w * h * kind) return NULL;
    const int nw = w / 2, nh = h / 2;
    const size_t nsz = (size_t)nw * nh * kind;
    uint8_t *half = malloc(nsz);
    if (!half) return NULL;
    const size_t stride = (size_t)w * kind;
    for (int y = 0; y < nh; y++) {
      const uint8_t *r0 = src + (size_t)(2 * y) * stride, *r1 = r0 + stride;
      uint8_t *dst = half + (size_t)y * nw * kind;
      for (int x = 0; x < nw; x++, dst += kind, r0 += 2 * kind, r1 += 2 * kind) {
        if (kind == 4) avg_rgba(dst, r0, r0 + 4, r1, r1 + 4);
        else for (int k = 0; k < 3; k++) dst[k] = (uint8_t)((r0[k] + r0[k + 3] + r1[k] + r1[k + 3] + 2) >> 2);
      }
    }
    __atomic_fetch_add(&g_tex2d.rgba, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_tex2d.saved, ((size_t)w * h - (size_t)nw * nh) * 4, __ATOMIC_RELAXED); /* RGB24 expands to RGBA8 on GPU */
    *nw_out = nw; *nh_out = nh; *nsz_out = nsz;
    return half;
  }
  if (kind == 16) {
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    const int nw = (w / 2) & ~3, nh = (h / 2) & ~3;                   /* keep BC3 extents a multiple of 4 */
    const int nbw = nw / 4, nbh = nh / 4;
    if (nw < 4 || nh < 4 || 2 * nbw > bw || 2 * nbh > bh || size != (size_t)bw * bh * 16) return NULL;
    const size_t nsz = (size_t)nbw * nbh * 16;
    uint8_t *half = malloc(nsz);
    if (!half) return NULL;
    for (int by = 0; by < nbh; by++) {
      for (int bx = 0; bx < nbw; bx++) {
        uint8_t q[4][16][4], out_px[16][4];
        bc3_decode(src + ((size_t)(2 * by) * bw + 2 * bx) * 16, q[0]);
        bc3_decode(src + ((size_t)(2 * by) * bw + 2 * bx + 1) * 16, q[1]);
        bc3_decode(src + ((size_t)(2 * by + 1) * bw + 2 * bx) * 16, q[2]);
        bc3_decode(src + ((size_t)(2 * by + 1) * bw + 2 * bx + 1) * 16, q[3]);
        for (int oy = 0; oy < 4; oy++) {
          const int qy = (oy >> 1) * 2, sy = (oy & 1) * 2;
          for (int ox = 0; ox < 4; ox++) {
            const uint8_t (*b)[4] = q[qy + (ox >> 1)];
            const int sx = (ox & 1) * 2;
            avg_rgba(out_px[oy * 4 + ox], b[sy * 4 + sx], b[sy * 4 + sx + 1], b[(sy + 1) * 4 + sx], b[(sy + 1) * 4 + sx + 1]);
          }
        }
        bc3_encode(out_px, half + ((size_t)by * nbw + bx) * 16);
      }
    }
    __atomic_fetch_add(&g_tex2d.bc3, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g_tex2d.saved, size - nsz, __ATOMIC_RELAXED);
    *nw_out = nw; *nh_out = nh; *nsz_out = nsz;
    return half;
  }
  return NULL;
}

typedef void Upload2D(void *, uint32_t id, int dimension, const uint8_t *src, size_t size, int w, int h, int format, int mips, int flags);
static Upload2D *upload_2d_orig;
static unsigned g_layers;
static void upload_2d(void *dev, uint32_t id, int dimension, const uint8_t *src, size_t size, int w, int h, int format, int mips, int flags) {
  /* A level's light map comes as two textures per layer (BC6H colour, BC4 alpha), 1152 of them. PeakNx.LightMap reads
   * them with the CPU and no shader ever does, so they get no copy in graphics memory: 108 MB at peak. */
  if ((format == 102 || format == 106) && mips == 1 && ((w & (w - 1)) || (h & (h - 1)))) { g_layers++; return; }
  int nw, nh; size_t nsz;
  uint8_t *half = halve_2d(dimension, src, size, w, h, format, mips, flags, &nw, &nh, &nsz);
  if (half) { upload_2d_orig(dev, id, dimension, half, nsz, nw, nh, format, 1, flags); free(half); return; }
  upload_2d_orig(dev, id, dimension, src, size, w, h, format, mips, flags);
}

/* Threaded uploads keep `src` alive until CopyToTextureMemory2DThreaded; stash our owned buffer in TextureCreateData+56
 * (zeroed by CreateTexture2DThreaded and unused by the Vulkan path) and free it right after the staging copy. */
typedef void *CreateThreaded2D(void *, uint32_t id, int dim, const uint8_t *src, size_t size, int w, int h, int fmt, int mips, int flags, const void *meta);
typedef void CopyThreaded2D(void *, void *data, void *mem);
typedef void IntegrateThreaded2D(void *, void *data);
static CreateThreaded2D *create_threaded_2d_orig;
static CopyThreaded2D *copy_threaded_2d_orig;
static IntegrateThreaded2D *integrate_threaded_2d_orig;

static void *create_threaded_2d(void *dev, uint32_t id, int dim, const uint8_t *src, size_t size, int w, int h, int fmt, int mips, int flags, const void *meta) {
  int nw, nh; size_t nsz;
  uint8_t *half = halve_2d(dim, src, size, w, h, fmt, mips, flags, &nw, &nh, &nsz);
  if (half) {
    void *data = create_threaded_2d_orig(dev, id, dim, half, nsz, nw, nh, fmt, 1, flags, meta);
    if (data) *(void **)((char *)data + 56) = half;
    else free(half);
    return data;
  }
  return create_threaded_2d_orig(dev, id, dim, src, size, w, h, fmt, mips, flags, meta);
}
static void copy_threaded_2d(void *dev, void *data, void *mem) {
  copy_threaded_2d_orig(dev, data, mem);
  if (data) { void **slot = (void **)((char *)data + 56); if (*slot) { free(*slot); *slot = NULL; } }
}
static void integrate_threaded_2d(void *dev, void *data) {
  if (data) { void **slot = (void **)((char *)data + 56); if (*slot) { free(*slot); *slot = NULL; } }
  integrate_threaded_2d_orig(dev, data);
}

/* ---- levels --------------------------------------------------------------------------------- */
/* A map bundle holds 32 levels, and opening it makes the engine read the object index of all of them: 496 MB, for one
 * level that is played. The scene files ("BuildPlayer-Level_N") are opened when their level is loaded, and closed after
 * it as Unity does with scenes that are not in a bundle. The shared files stay open: levels use each other's assets. */
typedef struct { const char *p; size_t n; } StrRef;
typedef struct { char name[256], path[256]; void *reader; uint64_t off, len; uint32_t flags; } SceneFile;
static SceneFile g_scenes[512];
static _Atomic unsigned g_scene_count;
static Mutex g_scene_lock;
/* Bundle workers can replace an entry. Take a snapshot before calling Unity. */
static bool scene_lookup(const char *name, size_t n, SceneFile *out) {
  mutexLock(&g_scene_lock);
  unsigned i = 0, count = g_scene_count;
  while (i < count && (strlen(g_scenes[i].name) != n || memcmp(g_scenes[i].name, name, n))) i++;
  if (out && i < count) *out = g_scenes[i];
  mutexUnlock(&g_scene_lock);
  return i < count;
}

static const char *str_of(const void *s, size_t *n) {                 /* core::basic_string: 31 bytes inside, or pointer + size */
  const uint8_t flag = ((const uint8_t *)s)[31];
  if (flag < 0x40) { *n = 31 - flag; return s; }
  *n = ((const uint64_t *)s)[2]; return *(const char *const *)s;
}
static bool open_stream(void *pm, const StrRef *name, const void *path, uint32_t flags, uint64_t *off, uint64_t *len, void *reader) {
  return ((bool (*)(void *, const StrRef *, const void *, uint32_t, uint64_t *, uint64_t *, void *))ENGINE(0xa79bcc))(pm, name, path, flags, off, len, reader);
}
static bool bundle_file(void *pm, const StrRef *name, const void *path, uint32_t flags, uint64_t *off, uint64_t *len, void *reader) {
  static const char scene[] = "BuildPlayer-Level_";
  size_t n; const char *p = str_of(path, &n);
  char b[256] = "";
  if (n < sizeof b) { memcpy(b, p, n); b[n] = 0; }
  const char *file = strrchr(b, '/'); file = file ? file + 1 : b;
  if (strncmp(file, scene, sizeof scene - 1) || strchr(file, '.') || name->n >= sizeof b)
    return open_stream(pm, name, path, flags, off, len, reader);
  char nm[256]; memcpy(nm, name->p, name->n); nm[name->n] = 0;
  mutexLock(&g_scene_lock);
  unsigned i = 0;
  while (i < g_scene_count && strcmp(g_scenes[i].name, nm)) i++;
  if (i == 512) {
    mutexUnlock(&g_scene_lock);
    return open_stream(pm, name, path, flags, off, len, reader);
  }
  SceneFile *f = &g_scenes[i];
  strcpy(f->name, nm); strcpy(f->path, b);
  f->reader = reader; f->off = *off; f->len = *len; f->flags = flags;
  if (i == g_scene_count) g_scene_count++;
  mutexUnlock(&g_scene_lock);
  return true;
}
static bool open_scene(void *pm, const SceneFile *f) {
  const StrRef name = { f->name, strlen(f->name) };
  const int id = ((int (*)(void *, const StrRef *, int))(*(void ***)pm)[4])(pm, &name, 1);   /* PathNameToSerializedFileIndex */
  if (id >= 0 && *(void **)(((uint8_t **)pm)[1] + 32l * id)) return true;                     /* the engine was here first */
  char path[40] = {0}; path[31] = 31; *(uint16_t *)(path + 32) = 0x2c;                  /* an empty core::string */
  ((void (*)(void *, const char *, size_t))ENGINE(0x71af74))(path, f->path, strlen(f->path));
  uint64_t off = f->off, len = f->len;
  const bool ok = open_stream(pm, &name, path, f->flags, &off, &len, f->reader);
  if (!ok) debugPrintf("[engine] *** could not open %s\n", f->name);
  if ((path[31] & 0xC0) == 0x40) ((void (*)(void *, uint64_t, const char *, int))ENGINE(0x106c89c))(*(void **)path, 0x2c, "", 0);
  return ok;
}
/* TestAssetBundleCompatibility opens every file of the bundle to compare type hashes. The shared files answer for all. */
static bool compatible(const void *name, void *bundle, void *error) {
  size_t n; const char *want = str_of(name, &n);
  if (scene_lookup(want, n, NULL)) return true;
  return ((bool (*)(const void *, void *, void *))ENGINE(0xc6a528))(name, bundle, error);
}
/* PersistentManager::HasMemoryOrCachedSerializedFile, asked with the scene's files when a level is about to load. */
static bool has_file(void *pm, const void *name) {
  if (((bool (*)(void *, const void *))ENGINE(0xa7a0bc))(pm, name)) return true;
  size_t n; const char *want = str_of(name, &n);
  SceneFile file;
  return scene_lookup(want, n, &file) && open_scene(pm, &file);
}

/* ---- all of it ------------------------------------------------------------------------------ */
void engine_patch_report(void) {
  mutexLock(&g_shader_lock);
  debugPrintf("[engine] shader variants: %u (%u shared), %lu MB kept in %lu MB, %u unpacked; %u level files known, %u light map layers kept off the GPU; 2D halved: %u rgba + %u bc3 (%lu MB saved)\n",
              g_shader.variants, g_shader.shared, g_shader.bytes >> 20, g_shader.kept >> 20, g_shader.unpacked, g_scene_count, g_layers,
              g_tex2d.rgba, g_tex2d.bc3, g_tex2d.saved >> 20);
  mutexUnlock(&g_shader_lock);
}
/* Check every word of the multiword jumps, relocated prologues and stub
 * space before the first write. Fingerprints are for this arm64 player. */
static void check_site(uint32_t off, size_t bytes, uint32_t expected) {
  if (off + bytes > unity_mod.load_size) fatal_error("Short libunity.so at %x", off);
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < bytes / 4; i++) h = (h ^ SITE(off)[i]) * 16777619u;
  if (h != expected) fatal_error("Unexpected libunity.so instructions at %x", off);
}
void patch_engine(void) {
  check_site(0xac0de8, 16, 0xf83d6a63u);
  check_site(0xa9bda4, 16, 0xe55d9c08u);
  check_site(0x12781ac, 16, 0xd5124a5au);
  check_site(0x1278540, 16, 0xecee5e52u);
  check_site(0x1277c98, 16, 0x8a909dfeu);
  check_site(0x127807c, 16, 0xdc623f7du);
  check_site(0x1278158, 16, 0xa2c1e222u);
  check_site(0xc968b8, 768, 0x8bd2e3ceu);
#if MEMPROF
  check_site(0x106c810, 16, 0xd3534499u);
  check_site(0x106cc78, 16, 0x51bea2f7u);
  check_site(0x106c89c, 16, 0x77461c2cu);
#endif
  patch_word(0xa806e8, 0xb8401121, 0x528001a1, "data platform");      /* PEAK's data is the Windows build's: mov w1, #13 */
  patch_word(0x15ada8, 24000, 48000, "audio default rate");           /* FMOD Android default 24 kHz -> Switch native 48 kHz */
  patch_word(0xaae674, 0x540001a0, 0x1400000d, "choreographer");      /* the NDK frame clock, never the Java one */

  /* vk::ScratchBuffer: a request of up to 64 MB replaces its pool by one four times its size, five times in flight for
   * uniforms (109 MB). Above 512 KB, take what is asked for: ldr w10, [sp, #40] -> mov w10, #0x80000. */
  patch_word(0x12485f8, 0xb9402bea, 0x52a0010a, "scratch pools");

  patch_jump(0xac0de8, kill_application);
  patch_call(0xac138c, 0xa9bda4, kill_application, "unload");
  patch_jump(0xa9bda4, java_call);
  patch_word(0xbce46c, 0xd10083ff, 0xd65f03c0, "quit");               /* AndroidAccessibilityManager::Cleanup, of none: ret */
  clip_align_orig = (void (*)(void *))ENGINE(0xa8d31c);
  patch_call(0xc968a4, 0xa8d31c, clip_align, "audio clips");
  if (bp_far_mesh) patch_call(0x149c704, 0x149c500, mesh_upload, "far meshes");
  patch_call(0x943a00, 0x97dabc, subprogram_ctor, "shader variants");
  patch_call(0x943e6c, 0x97dabc, subprogram_ctor, "shader variants");
  patch_call(0x97ff50, 0x97e470, subprogram_compile, "shader variants");
  patch_call(0x943ea4, 0x97db98, subprogram_dtor, "shader variants");
  patch_call(0x1271b64, 0x97db98, subprogram_dtor, "shader variants");
  upload_2d_orig = patch_function(0x12781ac, 0xd10303ff, upload_2d, "light map layers");
  create_threaded_2d_orig = patch_function(0x1277c98, 0xa9ba7bfd, create_threaded_2d, "2d threaded create");
  copy_threaded_2d_orig = patch_function(0x127807c, 0xd101c3ff, copy_threaded_2d, "2d threaded copy");
  integrate_threaded_2d_orig = patch_function(0x1278158, 0xf81e0ffe, integrate_threaded_2d, "2d threaded integrate");
  upload_cube_orig = patch_function(0x1278540, 0xd102c3ff, upload_cube, "cubemaps");
  patch_call(0xc6efb8, 0xa79bcc, bundle_file, "level files");
  patch_call(0xc6f00c, 0xc6a528, compatible, "level files");
  patch_call(0x92b278, 0xa7a0bc, has_file, "level files");
  patch_call(0x92b294, 0xa7a0bc, has_file, "level files");
  patch_word(0x91e914, 0x94056dea, 0x52800000, "level files");        /* LoadSceneOperation::UnloadStreams: mov w0, #0 */
  /* Baselib_Memory_SetPageStateEx(NoAccess): calls madvise(DONTNEED) immediately before mprotect(PROT_NONE). On Switch
   * madvise_fake zeroes the pages (1.7% of island UnityMain) right before mprotect unmaps and frees them. mov w0, #0. */
  patch_word(0x15d8cc4, 0x94130e7b, 0x52800000, "decommit madvise");
  if (bp_early_submit > 0) {
    patch_call(0x1281598, 0x1237e04, submit_part, "early submit");
    patch_word(0x12815a4, 0x91000508, 0xd503201f, "early submit");    /* add x8, x8, #1: submit_part does it */
    patch_call(0x12815ac, 0x12386f4, free_finished, "early submit");
    end_render_pass_orig = (void (*)(void *))patch_function(0x11aa63c, 0xd10203ff, end_render_pass, "early submit");
  }
#if MEMPROF
  void engine_mem_install(void (*)(uint32_t, void *)); engine_mem_install(patch_jump);
#endif

  u64 bits = 0; svcGetInfo(&bits, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0);
  const int is39 = bits > (1ull << 36);
  for (size_t i = 0; i < UNITY_REGION_PATCH_COUNT; i++)               /* allocator regions of a size the address space has room for */
    patch_word(unity_region_patches[i].off, unity_region_patches[i].from,
               is39 ? unity_region_patches[i].to39 : unity_region_patches[i].to36, "memory region");
  debugPrintf("[boot] engine patched for a %d-bit address space\n", is39 ? 39 : 36);
}
