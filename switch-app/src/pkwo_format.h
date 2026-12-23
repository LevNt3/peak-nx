#pragma once

#include <cstdint>

namespace pkwo {

static constexpr uint32_t kVersion = 1;

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t luggage_count;
    uint32_t campfire_count;
    uint32_t biome_count;
    float peak_pos[3];
};

struct LuggageDesc {
    float pos[3];
    uint32_t kind; // 0=standard, 1=big, 2=rare/ancient, 3=medical
    uint32_t seed;
    uint32_t pad;
};

struct CampfireDesc {
    float pos[3];
    uint32_t biome_idx;
    uint32_t pad[2];
};

struct BiomeDesc {
    char name[16];
    float min_y;
    float min_z;
    float sky_top[3];
    float sky_mid[3];
    float sky_hor[3];
    float sun_col[3];
    float amb_sky[3];
    float fog_mul;
    float cold_rate;
    uint32_t music_clip;
    uint32_t amb_clip;
};

static_assert(sizeof(Header) == 32);
static_assert(sizeof(LuggageDesc) == 24);
static_assert(sizeof(CampfireDesc) == 24);
static_assert(sizeof(BiomeDesc) == 100);

} // namespace pkwo
