#pragma once

#include <cstdint>

namespace pkwo {

static constexpr uint32_t kVersion = 3;

enum HazardKind : uint32_t {
    kHazardJellyfish = 0,   // SlipperyJellyfish: exact 0.05 Poison + slip launch, 3.0s cd
    kHazardSeaUrchin = 1,   // Purple Sea Urchin CollisionModifier: exact 0.10 Poison + knockback, 1.0s cd
    kHazardGeyser = 2,      // Geyser Explosion: exact 0.30 Hot + vertical launch
    kHazardSpikes = 3,      // Thorn/Spike/Bramble CollisionModifier: exact 0.15 (or 0.025) Injury, 1.0s cd
    kHazardColdRock = 4,    // Alpine RockCold: exact 0.01 Cold, 0.7s cd
    kHazardBounceMush = 5,  // Tropics Flat Top Mush: 0 dmg + super bounce + 0.10 stamina back
    kHazardPoisonSpore = 6, // Poison Spore Mushroom: exact 0.20 Poison
};

// Matches CharacterAfflictions.STATUSTYPE
enum StatusType : uint32_t {
    kStatusInjury = 0,
    kStatusHunger = 1,
    kStatusCold = 2,
    kStatusPoison = 3,
    kStatusHot = 8,
    kStatusNone = 99,
};

struct Header {
    char magic[4];
    uint32_t version; // 1 = no hazards, 2 = v2 hazards (24B), 3 = exact serialized PEAK hazards (32B)
    uint32_t luggage_count;
    uint32_t campfire_count;
    uint32_t biome_count;
    float peak_pos[3];
};

struct HazardTail {
    uint32_t hazard_count;
    uint32_t pad;
};

struct HazardDesc {
    float pos[3];
    uint32_t kind;
    float radius;
    uint32_t pad;
};

struct HazardDescV3 {
    float pos[3];
    uint32_t kind;
    uint32_t status_type;
    float damage;
    float cooldown;
    float radius;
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
static_assert(sizeof(HazardTail) == 8);
static_assert(sizeof(HazardDesc) == 24);
static_assert(sizeof(HazardDescV3) == 32);

} // namespace pkwo
