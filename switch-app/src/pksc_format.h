#pragma once

#include <cstdint>

namespace pksc {

static constexpr uint32_t kVersion = 2;
static constexpr uint32_t kTexFmtRGBA8 = 1;
static constexpr uint32_t kTexFmtBC1 = 2;
static constexpr uint32_t kTexFmtBC3 = 3;
static constexpr uint32_t kTexFmtBC7 = 4;

struct alignas(4) Header {
    char magic[4];
    uint32_t version;
    uint32_t mesh_count;
    uint32_t mat_count;
    uint32_t tex_count;
    uint32_t inst_count;
    uint32_t mesh_table_off;
    uint32_t mat_table_off;
    uint32_t tex_table_off;
    uint32_t inst_table_off;
    uint32_t vtx_blob_off;
    uint32_t vtx_blob_size;
    uint32_t idx_blob_off;
    uint32_t idx_blob_size;
    uint32_t tex_blob_off;
    uint32_t tex_blob_size;
    float scene_min[3];
    float scene_max[3];
    float spawn_pos[3];
    uint32_t pad[3];
};

struct Vertex {
    float pos[3];
    float normal[3];
    float uv[2];
};

struct MeshDesc {
    uint32_t vtx_offset;
    uint32_t vtx_count;
    uint32_t idx_offset;
    uint32_t idx_count;
    float aabb_min[3];
    float aabb_max[3];
    uint32_t pad[2];
};

struct TexDesc {
    uint32_t width;
    uint32_t height;
    uint32_t mip_count;
    uint32_t format;
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t pad[2];
};

static constexpr uint32_t kMatFlagAlphaClip   = 1u << 0;
static constexpr uint32_t kMatFlagTransparent = 1u << 1;
static constexpr uint32_t kMatFlagTriplanar   = 1u << 2;
static constexpr uint32_t kMatFlagDetailBlend = 1u << 3;
static constexpr uint32_t kMatFlagTopColor    = 1u << 4;
static constexpr uint32_t kMatFlagWater       = 1u << 5;

struct MatDesc {
    float base_color[4];
    float top_color[4];
    int32_t albedo_tex_id;
    uint32_t flags;
    float uv_scale[2];
};

struct InstanceDesc {
    uint32_t mesh_id;
    uint32_t mat_id;
    float world_mat[16];
    float world_aabb_min[3];
    float world_aabb_max[3];
};

static_assert(sizeof(Header) == 112, "PKSC Header must be 112 bytes");
static_assert(sizeof(Vertex) == 32, "PKSC Vertex must be 32 bytes");
static_assert(sizeof(MeshDesc) == 48, "PKSC MeshDesc must be 48 bytes");
static_assert(sizeof(TexDesc) == 32, "PKSC TexDesc must be 32 bytes");
static_assert(sizeof(MatDesc) == 48, "PKSC MatDesc must be 48 bytes");
static_assert(sizeof(InstanceDesc) == 96, "PKSC InstanceDesc must be 96 bytes");

} // namespace pksc
