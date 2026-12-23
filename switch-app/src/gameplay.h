#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

#include "math3d.h"
#include "pkwo_format.h"
#include "pkui_format.h"

namespace game {

enum class ItemId : uint8_t {
    None = 0,
    TrailMix,
    GranolaBar,
    Marshmallow,
    CookedMarshmallow,
    Coconut,
    AppleBerry,
    Bandage,
    FirstAidKit,
    EnergyDrink,
    SportsDrink,
    Antidote,
    CureAll,
    Piton,
    RopeSpool,
    Flare,
    Lantern,
    Count,
};

struct ItemDef {
    ItemId id;
    const char* name;
    const char* useVerb;
    uint32_t iconTag;
    int weightUnits; // Each unit = 2.5% stamina bar (+Ascent modifier)
    float hungerHeal;
    float injuryHeal;
    float coldHeal;
    float poisonHeal;
    float heatHeal;
    float extraStamGain;
    float color[3]; // 3D held/dropped tint
};

inline const ItemDef& getItemDef(ItemId id) {
    static constexpr ItemDef kDefs[] = {
        {ItemId::None,              "",               "",       0,                           0, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, {0.5f, 0.5f, 0.5f}},
        {ItemId::TrailMix,          "TRAIL MIX",      "EAT",    pkui::kTagIconTrailMix,      1, 0.25f, 0.00f, 0.00f, 0.00f, 0.00f, 0.20f, {0.68f, 0.44f, 0.22f}},
        {ItemId::GranolaBar,        "GRANOLA BAR",    "EAT",    pkui::kTagIconGranola,       1, 0.35f, 0.00f, 0.00f, 0.00f, 0.00f, 0.15f, {0.78f, 0.56f, 0.24f}},
        {ItemId::Marshmallow,       "MARSHMALLOW",    "EAT",    pkui::kTagIconMarshmallow,   1, 0.18f, 0.00f, 0.00f, 0.00f, 0.00f, 0.10f, {0.96f, 0.94f, 0.90f}},
        {ItemId::CookedMarshmallow, "ROASTED MALLOW", "EAT",    pkui::kTagIconMarshmallow,   1, 0.52f, 0.00f, 0.28f, 0.00f, 0.00f, 0.42f, {0.82f, 0.52f, 0.22f}},
        {ItemId::Coconut,           "COCONUT HALF",   "EAT",    pkui::kTagIconCoconut,       2, 0.30f, 0.00f, 0.00f, 0.00f, 0.12f, 0.18f, {0.42f, 0.28f, 0.16f}},
        {ItemId::AppleBerry,        "CRISP BERRY",    "EAT",    pkui::kTagIconBerry,         1, 0.22f, 0.00f, 0.00f, 0.00f, 0.10f, 0.12f, {0.85f, 0.18f, 0.18f}},
        {ItemId::Bandage,           "BANDAGES",       "HEAL",   pkui::kTagIconBandage,       1, 0.00f, 0.35f, 0.00f, 0.00f, 0.00f, 0.00f, {0.92f, 0.90f, 0.86f}},
        {ItemId::FirstAidKit,       "FIRST AID KIT",  "HEAL",   pkui::kTagIconMedkit,        3, 0.00f, 0.85f, 0.00f, 0.35f, 0.00f, 0.15f, {0.90f, 0.20f, 0.18f}},
        {ItemId::EnergyDrink,       "ENERGY DRINK",   "DRINK",  pkui::kTagIconEnergyDrink,   1, 0.05f, 0.00f, 0.00f, 0.00f, 0.15f, 0.60f, {0.20f, 0.82f, 0.35f}},
        {ItemId::SportsDrink,       "SPORTS DRINK",   "DRINK",  pkui::kTagIconSportsDrink,   1, 0.10f, 0.00f, 0.00f, 0.00f, 0.45f, 0.48f, {0.18f, 0.62f, 0.96f}},
        {ItemId::Antidote,          "ANTIDOTE",       "CURE",   pkui::kTagIconAntidote,      1, 0.00f, 0.00f, 0.00f, 1.00f, 0.00f, 0.05f, {0.55f, 0.26f, 0.88f}},
        {ItemId::CureAll,           "CURE-ALL",       "CURE",   pkui::kTagIconCureAll,       2, 0.15f, 1.00f, 1.00f, 1.00f, 1.00f, 0.25f, {0.96f, 0.82f, 0.28f}},
        {ItemId::Piton,             "CLIMBING PITON", "ANCHOR", pkui::kTagIconPiton,         2, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, {0.65f, 0.68f, 0.72f}},
        {ItemId::RopeSpool,         "ROPE SPOOL",     "DEPLOY", pkui::kTagIconPiton,         3, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, 0.00f, {0.74f, 0.60f, 0.36f}},
        {ItemId::Flare,             "SIGNAL FLARE",   "IGNITE", pkui::kTagIconFlare,         1, 0.00f, 0.00f, 0.25f, 0.00f, 0.00f, 0.00f, {0.95f, 0.22f, 0.16f}},
        {ItemId::Lantern,           "CAMP LANTERN",   "WARM",   pkui::kTagIconLantern,       2, 0.00f, 0.00f, 0.35f, 0.00f, 0.00f, 0.00f, {0.95f, 0.68f, 0.20f}},
    };
    uint8_t idx = static_cast<uint8_t>(id);
    if (idx >= static_cast<uint8_t>(ItemId::Count)) return kDefs[0];
    return kDefs[idx];
}

// Exact Ascent difficulty modifiers from PEAK Ascents.cs
inline float ascentFallDamageMul(int ascent) { return (ascent >= 1) ? 2.0f : (ascent < 0 ? 0.5f : 1.0f); }
inline float ascentHungerRateMul(int ascent) { return (ascent < 0) ? 0.7f : (ascent >= 2 ? 1.6f : 1.0f); }
inline int   ascentWeightMod(int ascent)     { return (ascent >= 3) ? 1 : 0; }
inline bool  ascentNightCold(int ascent)     { return ascent >= 5; }

struct LuggageLidPart {
    uint32_t instIdx = 0;
    float origMat[16] = {};
};

struct LuggageState {
    m3d::Vec3 pos;
    uint32_t kind = 0;
    uint32_t seed = 1;
    bool opened = false;
    float openAnim = 0.0f; // 0 = closed, 1 = lid swung open (~104 deg)
    m3d::Vec3 hingePivot{0.0f, 0.0f, 0.0f};
    m3d::Vec3 hingeAxis{1.0f, 0.0f, 0.0f};
    m3d::Vec3 trayCenter{0.0f, 0.0f, 0.0f};
    std::vector<LuggageLidPart> lidParts;
};

struct CampfireState {
    m3d::Vec3 pos;
    uint32_t biomeIdx = 0;
    bool lit = false;
};

struct DroppedItem {
    m3d::Vec3 pos;
    ItemId id = ItemId::None;
    float restYaw = 0.0f;
    float popTimer = 0.0f; // >0 only during brief suitcase pop-out arc
};

// Rotate a column-major 4x4 transform around world pivot & unit axis by angleRad (Rodrigues)
inline m3d::Mat4 makeHingeRotatedMat(const float origMat[16], const m3d::Vec3& pivot,
                                     const m3d::Vec3& axis, float angleRad) {
    float c = std::cos(angleRad), s = std::sin(angleRad), t = 1.0f - c;
    float x = axis.x, y = axis.y, z = axis.z;
    m3d::Mat4 rot = m3d::Mat4::identity();
    rot.m[0]  = t * x * x + c;     rot.m[4]  = t * x * y - s * z; rot.m[8]  = t * x * z + s * y;
    rot.m[1]  = t * x * y + s * z; rot.m[5]  = t * y * y + c;     rot.m[9]  = t * y * z - s * x;
    rot.m[2]  = t * x * z - s * y; rot.m[6]  = t * y * z + s * x; rot.m[10] = t * z * z + c;

    m3d::Mat4 toOrig = m3d::Mat4::identity();
    toOrig.m[12] = -pivot.x; toOrig.m[13] = -pivot.y; toOrig.m[14] = -pivot.z;
    m3d::Mat4 toPiv = m3d::Mat4::identity();
    toPiv.m[12] = pivot.x; toPiv.m[13] = pivot.y; toPiv.m[14] = pivot.z;

    m3d::Mat4 orig{};
    std::memcpy(orig.m, origMat, sizeof(orig.m));
    return m3d::Mat4::mul(toPiv, m3d::Mat4::mul(rot, m3d::Mat4::mul(toOrig, orig)));
}

struct DeployedRope {
    m3d::Vec3 topPos;
    float length = 18.0f; // Hangs downward along -Y from topPos
};

struct PlacedPiton {
    m3d::Vec3 pos;
    m3d::Vec3 normal;
};

struct ActiveFlare {
    m3d::Vec3 pos;
    float timeLeft = 45.0f;
};

struct HazardState {
    m3d::Vec3 pos;
    uint32_t kind = 0;        // pkwo::HazardKind
    uint32_t statusType = 3;  // exact CharacterAfflictions.STATUSTYPE
    float damage = 0.05f;     // exact serialized damage amount
    float baseCooldown = 1.0f;// exact serialized cooldown (s)
    float radius = 1.8f;      // world trigger radius (m)
    float cooldown = 0.0f;    // live runtime cooldown timer
};

struct WorldData {
    std::vector<LuggageState> luggage;
    std::vector<CampfireState> campfires;
    std::vector<pkwo::BiomeDesc> biomes;
    std::vector<HazardState> hazards;
    m3d::Vec3 peakPos{-2.8f, 1058.8f, 1330.7f};
    bool loaded = false;

    void clear() {
        luggage.clear();
        campfires.clear();
        biomes.clear();
        hazards.clear();
        loaded = false;
    }

    void initFallbackBiomes() {
        biomes.clear();
        auto makeB = [](const char* nm, float minY,
                        float st0, float st1, float st2,
                        float sm0, float sm1, float sm2,
                        float sh0, float sh1, float sh2,
                        float su0, float su1, float su2,
                        float am0, float am1, float am2,
                        float fmul, float cold, uint32_t mus, uint32_t amb) {
            pkwo::BiomeDesc b{};
            std::strncpy(b.name, nm, sizeof(b.name) - 1);
            b.min_y = minY; b.min_z = -9999.0f;
            b.sky_top[0] = st0; b.sky_top[1] = st1; b.sky_top[2] = st2;
            b.sky_mid[0] = sm0; b.sky_mid[1] = sm1; b.sky_mid[2] = sm2;
            b.sky_hor[0] = sh0; b.sky_hor[1] = sh1; b.sky_hor[2] = sh2;
            b.sun_col[0] = su0; b.sun_col[1] = su1; b.sun_col[2] = su2;
            b.amb_sky[0] = am0; b.amb_sky[1] = am1; b.amb_sky[2] = am2;
            b.fog_mul = fmul; b.cold_rate = cold;
            b.music_clip = mus; b.amb_clip = amb;
            return b;
        };
        biomes.push_back(makeB("SHORE",   -50.0f, 0.40f,0.78f,0.80f, 0.64f,0.89f,0.87f, 0.86f,0.95f,0.91f, 1.68f,1.48f,1.06f, 0.36f,0.45f,0.47f, 1.00f, 0.0000f, 4, 2));
        biomes.push_back(makeB("TROPICS", 307.7f, 0.30f,0.72f,0.68f, 0.56f,0.86f,0.76f, 0.78f,0.92f,0.82f, 1.58f,1.46f,1.02f, 0.30f,0.44f,0.38f, 0.86f, 0.0000f, 5, 9));
        biomes.push_back(makeB("ALPINE",  586.9f, 0.28f,0.56f,0.82f, 0.58f,0.78f,0.92f, 0.86f,0.92f,0.97f, 1.55f,1.48f,1.32f, 0.34f,0.44f,0.56f, 0.78f, 0.0018f, 6, 10));
        biomes.push_back(makeB("CALDERA", 878.8f, 0.46f,0.24f,0.22f, 0.76f,0.42f,0.26f, 0.90f,0.62f,0.38f, 1.75f,1.15f,0.72f, 0.42f,0.28f,0.24f, 0.72f, 0.0000f, 7, 36));
        biomes.push_back(makeB("THE PEAK",953.8f, 0.34f,0.70f,0.88f, 0.72f,0.90f,0.96f, 0.94f,0.96f,0.92f, 1.78f,1.62f,1.24f, 0.40f,0.48f,0.54f, 1.25f, 0.0012f, 8, 11));
    }

    bool load(const char* path) {
        clear();
        FILE* f = std::fopen(path, "rb");
        if (!f) {
            initFallbackBiomes();
            return false;
        }
        pkwo::Header hdr{};
        if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 ||
            std::memcmp(hdr.magic, "PKWO", 4) != 0 ||
            (hdr.version < 1 || hdr.version > pkwo::kVersion)) {
            std::fclose(f);
            initFallbackBiomes();
            return false;
        }
        peakPos = {hdr.peak_pos[0], hdr.peak_pos[1], hdr.peak_pos[2]};
        std::vector<pkwo::LuggageDesc> lds(hdr.luggage_count);
        if (hdr.luggage_count > 0) std::fread(lds.data(), sizeof(pkwo::LuggageDesc), hdr.luggage_count, f);
        std::vector<pkwo::CampfireDesc> cds(hdr.campfire_count);
        if (hdr.campfire_count > 0) std::fread(cds.data(), sizeof(pkwo::CampfireDesc), hdr.campfire_count, f);
        biomes.resize(hdr.biome_count);
        if (hdr.biome_count > 0) std::fread(biomes.data(), sizeof(pkwo::BiomeDesc), hdr.biome_count, f);
        if (hdr.version == 2) {
            pkwo::HazardTail ht{};
            if (std::fread(&ht, sizeof(ht), 1, f) == 1 && ht.hazard_count > 0 && ht.hazard_count <= 2048) {
                std::vector<pkwo::HazardDesc> hds(ht.hazard_count);
                if (std::fread(hds.data(), sizeof(pkwo::HazardDesc), ht.hazard_count, f) == ht.hazard_count) {
                    hazards.reserve(hds.size());
                    for (const auto& h : hds) {
                        uint32_t st = (h.kind == pkwo::kHazardGeyser) ? pkwo::kStatusHot : (h.kind == pkwo::kHazardSpikes ? pkwo::kStatusInjury : pkwo::kStatusPoison);
                        float dmg = (h.kind == pkwo::kHazardJellyfish) ? 0.05f : (h.kind == pkwo::kHazardGeyser ? 0.30f : 0.15f);
                        float cd = (h.kind == pkwo::kHazardJellyfish) ? 3.0f : 1.0f;
                        hazards.push_back({{h.pos[0], h.pos[1], h.pos[2]}, h.kind, st, dmg, cd, h.radius, 0.0f});
                    }
                }
            }
        } else if (hdr.version >= 3) {
            pkwo::HazardTail ht{};
            if (std::fread(&ht, sizeof(ht), 1, f) == 1 && ht.hazard_count > 0 && ht.hazard_count <= 2048) {
                std::vector<pkwo::HazardDescV3> hds(ht.hazard_count);
                if (std::fread(hds.data(), sizeof(pkwo::HazardDescV3), ht.hazard_count, f) == ht.hazard_count) {
                    hazards.reserve(hds.size());
                    for (const auto& h : hds) {
                        hazards.push_back({{h.pos[0], h.pos[1], h.pos[2]}, h.kind, h.status_type, h.damage, h.cooldown, h.radius, 0.0f});
                    }
                }
            }
        }
        std::fclose(f);

        luggage.reserve(lds.size());
        for (const auto& l : lds) {
            LuggageState ls{};
            ls.pos = {l.pos[0], l.pos[1], l.pos[2]};
            ls.kind = l.kind;
            ls.seed = l.seed;
            ls.trayCenter = {l.pos[0], l.pos[1] + 0.35f, l.pos[2]};
            luggage.push_back(std::move(ls));
        }
        campfires.reserve(cds.size());
        for (const auto& c : cds) {
            campfires.push_back({{c.pos[0], c.pos[1], c.pos[2]}, c.biome_idx, false});
        }
        if (biomes.empty()) initFallbackBiomes();
        loaded = true;
        return true;
    }

    int biomeIndexForAltitude(float y) const {
        int best = 0;
        for (size_t i = 0; i < biomes.size(); ++i) {
            if (y >= biomes[i].min_y) best = static_cast<int>(i);
        }
        return best;
    }
};

struct SkyPalette {
    float skyTop[3] = {0.40f, 0.78f, 0.80f};
    float skyMid[3] = {0.64f, 0.89f, 0.87f};
    float skyHor[3] = {0.86f, 0.95f, 0.91f};
    float sunCol[3] = {1.68f, 1.48f, 1.06f};
    float ambSky[3] = {0.36f, 0.45f, 0.47f};
    float fogMul = 1.0f;
    float nightFactor = 0.0f;

    void lerpToward(const pkwo::BiomeDesc& target, float dayWarmth, float nightF, float t) {
        auto mix3 = [&](float dst[3], const float src[3], float rMul, float gMul, float bMul) {
            dst[0] += (src[0] * rMul - dst[0]) * t;
            dst[1] += (src[1] * gMul - dst[1]) * t;
            dst[2] += (src[2] * bMul - dst[2]) * t;
        };
        nightFactor += (nightF - nightFactor) * t;
        float nDim = 1.0f - nightF * 0.72f;
        float wR = 1.0f + dayWarmth * 0.16f;
        float wG = 1.0f - dayWarmth * 0.08f;
        float wB = 1.0f - dayWarmth * 0.24f;
        mix3(skyTop, target.sky_top, nDim * wR, nDim * wG, nDim * (0.95f + nightF * 0.42f) * wB);
        mix3(skyMid, target.sky_mid, nDim * wR, nDim * wG, nDim * (0.95f + nightF * 0.30f) * wB);
        mix3(skyHor, target.sky_hor, nDim * wR, nDim * wG, nDim * wB);
        float sunDim = 1.0f - nightF * 0.84f;
        mix3(sunCol, target.sun_col, sunDim * wR, sunDim * wG, sunDim * wB);
        mix3(ambSky, target.amb_sky, 1.0f - nightF * 0.56f, 1.0f - nightF * 0.52f, 1.0f - nightF * 0.26f);
        fogMul += (target.fog_mul - fogMul) * t;
    }
};

struct SurvivalState {
    // Afflictions (0..1 each, matching CharacterAfflictions.cs)
    float injury = 0.0f;
    float hunger = 0.0f;
    float cold = 0.0f;
    float poison = 0.0f;
    float heat = 0.0f;
    float weight = 0.0f;
    float extraStamina = 0.0f;
    float poisonCooldown = 0.0f;
    float heatCooldown = 0.0f;

    // 3-slot PEAK hotbar (items 1..3) + Slot 4 Backpack (4 stow slots!)
    ItemId slots[3] = {ItemId::None, ItemId::None, ItemId::None};
    ItemId backpack[4] = {ItemId::None, ItemId::None, ItemId::None, ItemId::None};
    bool hasBackpack = true;
    int activeSlot = 0; // 0..2 = hand slots

    // Dynamic 3D world entities spawned during climb
    std::vector<DroppedItem> droppedItems;
    std::vector<DeployedRope> ropes;
    std::vector<PlacedPiton> pitons;
    std::vector<ActiveFlare> flares;

    // Run progression & interactable state
    int currentAscent = 0;
    int currentBiome = 0;
    float runElapsedSec = 0.0f;
    float timeOfDay = 9.0f; // 9:00 AM spawn like DayNightManager.startingTimeOfDay
    float maxAltitude = 0.0f;
    int luggageOpened = 0;
    int campfiresLit = 0;
    int fallInjuries = 0;

    // Checkpoint, pass-out, piton, lantern, rope, & victory state
    bool hasCheckpoint = false;
    m3d::Vec3 checkpointPos{0.0f, 0.0f, 0.0f};
    float pitonRestTimer = 0.0f;
    float energyBoostTimer = 0.0f;
    bool lanternOn = false;
    bool onRope = false;
    float passOutTimer = 0.0f;
    bool summitReached = false;
    bool flareFired = false;

    // Proximity prompts & toast banners
    int nearLuggageIdx = -1;
    int nearCampfireIdx = -1;
    int nearDroppedIdx = -1;
    int nearPitonIdx = -1;
    bool nearSummit = false;
    bool nearLitCampfire = false;
    std::string toastText;
    float toastTimer = 0.0f;
    std::string biomeBanner;
    float biomeBannerTimer = 0.0f;
    float hurtFlashTimer = 0.0f;
    float stepAccum = 0.0f;

    SkyPalette sky{};

    void resetForRun(int ascent, const m3d::Vec3& spawnPos) {
        injury = hunger = cold = poison = heat = weight = 0.0f;
        extraStamina = 0.0f;
        poisonCooldown = 0.0f;
        heatCooldown = 0.0f;
        slots[0] = (ascent < 4) ? ItemId::Flare : ItemId::None; // Ascent 4+: no starting flare!
        slots[1] = ItemId::TrailMix;
        slots[2] = ItemId::RopeSpool;
        for (int i = 0; i < 4; ++i) backpack[i] = ItemId::None;
        backpack[0] = ItemId::Bandage;
        hasBackpack = true;
        activeSlot = 0;
        droppedItems.clear();
        ropes.clear();
        pitons.clear();
        flares.clear();
        currentAscent = ascent;
        currentBiome = 0;
        runElapsedSec = 0.0f;
        timeOfDay = 9.0f;
        maxAltitude = spawnPos.y;
        luggageOpened = 0;
        campfiresLit = 0;
        fallInjuries = 0;
        hasCheckpoint = true;
        checkpointPos = spawnPos;
        pitonRestTimer = 0.0f;
        energyBoostTimer = 0.0f;
        lanternOn = false;
        onRope = false;
        passOutTimer = 0.0f;
        summitReached = false;
        flareFired = false;
        nearLuggageIdx = -1;
        nearCampfireIdx = -1;
        nearDroppedIdx = -1;
        nearPitonIdx = -1;
        nearSummit = false;
        toastText.clear();
        toastTimer = 0.0f;
        biomeBanner = "SHORE";
        biomeBannerTimer = 3.2f;
        hurtFlashTimer = 0.0f;
        stepAccum = 0.0f;
        sky = SkyPalette{};
        recomputeWeight();
    }

    void showToast(const std::string& msg, float dur = 2.6f) {
        toastText = msg;
        toastTimer = dur;
    }

    int backpackCount() const {
        int c = 0;
        for (int i = 0; i < 4; ++i) if (backpack[i] != ItemId::None) c++;
        return c;
    }

    void recomputeWeight() {
        int units = 0;
        int mod = ascentWeightMod(currentAscent);
        for (int i = 0; i < 3; ++i) {
            if (slots[i] != ItemId::None) {
                units += std::max(1, getItemDef(slots[i]).weightUnits + mod);
            }
        }
        if (hasBackpack) {
            // Backpack items add slightly reduced weight per slot just like PEAK's pack
            for (int i = 0; i < 4; ++i) {
                if (backpack[i] != ItemId::None) {
                    units += std::max(1, getItemDef(backpack[i]).weightUnits + mod);
                }
            }
        }
        weight = std::clamp(units * 0.020f, 0.0f, 0.48f);
    }

    float totalHardAfflictions() const {
        return injury + hunger + cold + poison + heat;
    }

    float maxStamina() const {
        return std::clamp(1.0f - (injury + hunger + cold + poison + heat + weight), 0.0f, 1.0f);
    }

    // Drain stamina, consuming golden extraStamina first (exact PEAK mechanic)
    void consumeStamina(float& baseStam, float amount) {
        if (amount <= 0.0f) return;
        if (extraStamina > 0.0f) {
            float take = std::min(extraStamina, amount);
            extraStamina -= take;
            amount -= take;
        }
        baseStam = std::max(0.0f, baseStam - amount);
    }

    // Exact CharacterMovement.cs CheckFallDamage math!
    float applyFallDamage(float fallTimeSec, float impactDownSpeed) {
        constexpr float kFallDamageTime = 1.5f;
        if (fallTimeSec <= kFallDamageTime || impactDownSpeed <= 10.0f) return 0.0f;
        float tNorm = std::clamp((fallTimeSec - kFallDamageTime) / (3.0f - kFallDamageTime), 0.0f, 1.0f);
        float fallFactor = std::max(std::pow(tNorm, 1.5f), 0.05f);
        float vNorm = std::clamp((impactDownSpeed - 10.0f) / 10.0f, 0.0f, 1.0f);
        float maxVelDmg = std::pow(vNorm, 1.5f);
        float dmg = std::min(fallFactor, maxVelDmg) * ascentFallDamageMul(currentAscent);
        if (dmg < 0.025f) return 0.0f;
        injury = std::clamp(injury + dmg, 0.0f, 1.0f);
        fallInjuries++;
        hurtFlashTimer = 0.45f;
        return dmg;
    }

    bool hasSpaceForItem() const {
        for (int i = 0; i < 3; ++i) if (slots[i] == ItemId::None) return true;
        if (hasBackpack) {
            for (int i = 0; i < 4; ++i) if (backpack[i] == ItemId::None) return true;
        }
        return false;
    }

    bool addItem(ItemId item) {
        if (item == ItemId::None) return false;
        for (int i = 0; i < 3; ++i) {
            if (slots[i] == ItemId::None) {
                slots[i] = item;
                recomputeWeight();
                return true;
            }
        }
        if (hasBackpack) {
            for (int i = 0; i < 4; ++i) {
                if (backpack[i] == ItemId::None) {
                    backpack[i] = item;
                    recomputeWeight();
                    return true;
                }
            }
        }
        return false;
    }

    // Open a suitcase like Luggage.cs: swings the real 3D lid open & spawns 2-3 physical 3D items inside to choose from!
    int openLuggageAndSpawn(LuggageState& lug) {
        if (lug.opened) return 0;
        lug.opened = true;
        lug.openAnim = 0.001f;
        luggageOpened++;

        int count = (lug.kind == 0) ? 2 : 3;
        m3d::Vec3 base = (lug.trayCenter.x != 0.0f || lug.trayCenter.y != 0.0f || lug.trayCenter.z != 0.0f)
            ? lug.trayCenter : m3d::Vec3{lug.pos.x, lug.pos.y + 0.35f, lug.pos.z};
        m3d::Vec3 spreadDir = lug.hingeAxis;
        float sl = std::sqrt(spreadDir.x * spreadDir.x + spreadDir.z * spreadDir.z);
        spreadDir = (sl > 1e-4f) ? m3d::Vec3{spreadDir.x / sl, 0.0f, spreadDir.z / sl} : m3d::Vec3{1.0f, 0.0f, 0.0f};

        for (int i = 0; i < count; ++i) {
            ItemId id = rollLuggageLoot(lug.kind, lug.seed + static_cast<uint32_t>(i + 1) * 7919u);
            float off = (static_cast<float>(i) - 0.5f * static_cast<float>(count - 1)) * 0.44f;
            m3d::Vec3 p = {base.x + spreadDir.x * off, base.y, base.z + spreadDir.z * off};
            float yaw = static_cast<float>((lug.seed + i * 31u) % 628u) * 0.01f;
            droppedItems.push_back({p, id, yaw, 0.36f});
        }
        showToast("OPENED LUGGAGE - AIM AT ITEMS TO PICK UP", 2.2f);
        return count;
    }

    // Crosshair ray/cone picker for physical 3D items sitting inside open suitcases or on the ground
    int pickAimedItem(const m3d::Vec3& eyePos, const m3d::Vec3& camFwd) const {
        int best = -1;
        float bestScore = -1e9f;
        for (size_t i = 0; i < droppedItems.size(); ++i) {
            m3d::Vec3 to = droppedItems[i].pos - eyePos;
            float d2 = m3d::dot(to, to);
            if (d2 > 3.6f * 3.6f || d2 < 1e-5f) continue;
            float dist = std::sqrt(d2);
            float cosAng = m3d::dot(to, camFwd) / dist;
            float minCos = (dist < 1.35f) ? 0.65f : 0.84f;
            if (cosAng < minCos) continue;
            float score = cosAng - dist * 0.025f;
            if (score > bestScore) {
                bestScore = score;
                best = static_cast<int>(i);
            }
        }
        return best;
    }

    // Take an aimed 3D item into an open slot, or swap it with the held hotbar slot if pack is full!
    ItemId takeOrSwapDroppedItem(int idx) {
        if (idx < 0 || static_cast<size_t>(idx) >= droppedItems.size()) return ItemId::None;
        ItemId want = droppedItems[idx].id;
        if (addItem(want)) {
            droppedItems.erase(droppedItems.begin() + idx);
            showToast(std::string("PICKED UP ") + getItemDef(want).name, 1.8f);
            return want;
        }
        // Pack full: swap with currently held hand slot right in place inside the suitcase!
        ItemId prev = slots[activeSlot];
        if (prev == ItemId::Lantern) lanternOn = false;
        slots[activeSlot] = want;
        droppedItems[idx].id = prev;
        droppedItems[idx].popTimer = 0.18f;
        recomputeWeight();
        showToast(std::string("SWAPPED FOR ") + getItemDef(want).name, 1.8f);
        return want;
    }

    // Swap active hotbar slot with backpack slot idx (0..3)
    bool swapWithBackpack(int bpIdx) {
        if (!hasBackpack || bpIdx < 0 || bpIdx >= 4) return false;
        if (slots[activeSlot] == ItemId::Lantern) lanternOn = false;
        std::swap(slots[activeSlot], backpack[bpIdx]);
        recomputeWeight();
        return true;
    }

    ItemId dropActiveItem(const m3d::Vec3& dropPos) {
        ItemId dropped = slots[activeSlot];
        if (dropped != ItemId::None) {
            slots[activeSlot] = ItemId::None;
            if (dropped == ItemId::Lantern) lanternOn = false;
            recomputeWeight();
            droppedItems.push_back({dropPos, dropped, static_cast<float>(droppedItems.size()) * 1.3f, 0.20f});
            showToast(std::string("DROPPED ") + getItemDef(dropped).name, 1.8f);
        }
        return dropped;
    }

    static ItemId rollLuggageLoot(uint32_t kind, uint32_t seed) {
        uint32_t h = seed ^ (seed >> 16);
        h *= 0x7feb352du;
        h ^= (h >> 15);
        if (kind == 3) { // Medical luggage
            static constexpr ItemId kMed[] = {ItemId::Bandage, ItemId::FirstAidKit, ItemId::Antidote, ItemId::CureAll};
            return kMed[h % 4];
        }
        if (kind == 2) { // Rare / Explorer / Ancient luggage
            static constexpr ItemId kRare[] = {
                ItemId::CureAll, ItemId::FirstAidKit, ItemId::EnergyDrink,
                ItemId::SportsDrink, ItemId::RopeSpool, ItemId::Piton, ItemId::Lantern, ItemId::Flare
            };
            return kRare[h % 8];
        }
        static constexpr ItemId kStd[] = {
            ItemId::TrailMix, ItemId::GranolaBar, ItemId::Marshmallow,
            ItemId::Coconut, ItemId::AppleBerry, ItemId::Bandage,
            ItemId::EnergyDrink, ItemId::SportsDrink, ItemId::Antidote,
            ItemId::Piton, ItemId::RopeSpool, ItemId::Lantern
        };
        return kStd[h % 12];
    }

    enum class UseResult {
        None,
        AteFood,
        DrankEnergy,
        HealedInjury,
        PlacedPiton,
        DeployedRope,
        ToggledLantern,
        FiredFlare,
        SummitFlareWin,
    };

    UseResult useActiveItem(bool isClimbing, const m3d::Vec3& playerPos,
                            const m3d::Vec3& forwardDir, const m3d::Vec3& climbNormal,
                            float& baseStamina) {
        ItemId id = slots[activeSlot];
        if (id == ItemId::None) return UseResult::None;
        const auto& def = getItemDef(id);

        if (id == ItemId::Lantern) {
            lanternOn = !lanternOn;
            showToast(lanternOn ? "LANTERN LIT (WARMTH + LIGHT)" : "LANTERN OFF", 1.8f);
            return UseResult::ToggledLantern;
        }
        if (id == ItemId::Piton) {
            if (!isClimbing) {
                showToast("GRAB A WALL [ZR] TO PLACE PITON", 2.0f);
                return UseResult::None;
            }
            slots[activeSlot] = ItemId::None;
            recomputeWeight();
            pitonRestTimer = 5.0f;
            baseStamina = maxStamina();
            pitons.push_back({{playerPos.x, playerPos.y + 1.15f, playerPos.z}, climbNormal});
            showToast("PITON ANCHORED! RESTING...", 2.5f);
            return UseResult::PlacedPiton;
        }
        if (id == ItemId::RopeSpool) {
            slots[activeSlot] = ItemId::None;
            recomputeWeight();
            m3d::Vec3 anchor = {playerPos.x + forwardDir.x * 1.1f, playerPos.y + 1.0f, playerPos.z + forwardDir.z * 1.1f};
            ropes.push_back({anchor, 18.0f});
            showToast("ROPE DEPLOYED! (18m CLIMBABLE LINE)", 2.5f);
            return UseResult::DeployedRope;
        }
        if (id == ItemId::Flare) {
            slots[activeSlot] = ItemId::None;
            recomputeWeight();
            flareFired = true;
            cold = std::max(0.0f, cold - def.coldHeal);
            flares.push_back({{playerPos.x + forwardDir.x * 1.4f, playerPos.y + 0.35f, playerPos.z + forwardDir.z * 1.4f}, 45.0f});
            if (nearSummit) {
                summitReached = true;
                showToast("RESCUE FLARE IGNITED - PEAK CONQUERED!", 4.0f);
                return UseResult::SummitFlareWin;
            }
            showToast("SIGNAL FLARE IGNITED!", 2.4f);
            return UseResult::FiredFlare;
        }

        // Standard food / drink / medical consumable
        hunger = std::max(0.0f, hunger - def.hungerHeal);
        injury = std::max(0.0f, injury - def.injuryHeal);
        cold   = std::max(0.0f, cold   - def.coldHeal);
        poison = std::max(0.0f, poison - def.poisonHeal);
        heat   = std::max(0.0f, heat   - def.heatHeal);
        extraStamina = std::clamp(extraStamina + def.extraStamGain, 0.0f, 1.0f);
        if (id == ItemId::EnergyDrink || id == ItemId::SportsDrink) energyBoostTimer = 12.0f;

        slots[activeSlot] = ItemId::None;
        recomputeWeight();
        baseStamina = std::min(maxStamina(), baseStamina + 0.15f);

        if (def.injuryHeal > 0.0f || def.poisonHeal > 0.0f) {
            showToast(std::string("USED ") + def.name, 2.0f);
            return UseResult::HealedInjury;
        }
        if (id == ItemId::EnergyDrink || id == ItemId::SportsDrink) {
            showToast(std::string(def.name) + "! +EXTRA STAMINA", 2.2f);
            return UseResult::DrankEnergy;
        }
        showToast(std::string("ATE ") + def.name, 2.0f);
        return UseResult::AteFood;
    }

    // Check if player is right beside a deployed climbable rope
    bool isNearRope(const m3d::Vec3& playerPos) const {
        for (const auto& r : ropes) {
            float dx = playerPos.x - r.topPos.x;
            float dz = playerPos.z - r.topPos.z;
            if (dx * dx + dz * dz < 1.65f * 1.65f &&
                playerPos.y <= r.topPos.y + 0.8f &&
                playerPos.y >= r.topPos.y - r.length - 1.2f) {
                return true;
            }
        }
        return false;
    }

    // Compute the strongest nearby dynamic 3D point light (Camp Lantern / Active Flare / Lit Campfire)
    void computePointLight(const m3d::Vec3& playerPos, const WorldData& world, float t,
                           float outPosRad[4], float outColNight[4]) const {
        outPosRad[0] = outPosRad[1] = outPosRad[2] = 0.0f;
        outPosRad[3] = 0.0f;
        outColNight[0] = outColNight[1] = outColNight[2] = 0.0f;
        outColNight[3] = sky.nightFactor;

        float flicker = 0.90f + 0.10f * std::sin(t * 13.7f) * std::cos(t * 7.3f);

        // 1. Held lit Camp Lantern (warm amber glow right around the player!)
        if (lanternOn) {
            outPosRad[0] = playerPos.x; outPosRad[1] = playerPos.y + 1.35f; outPosRad[2] = playerPos.z;
            outPosRad[3] = 22.0f;
            outColNight[0] = 2.6f * flicker; outColNight[1] = 1.65f * flicker; outColNight[2] = 0.72f * flicker;
            return;
        }

        // 2. Nearest active Signal Flare (vivid crimson beacon light!)
        float bestD2 = 36.0f * 36.0f;
        int bestFlare = -1;
        for (size_t i = 0; i < flares.size(); ++i) {
            m3d::Vec3 d = flares[i].pos - playerPos;
            float d2 = m3d::dot(d, d);
            if (d2 < bestD2) { bestD2 = d2; bestFlare = static_cast<int>(i); }
        }
        if (bestFlare >= 0) {
            const auto& fl = flares[bestFlare];
            float f2 = 0.85f + 0.15f * std::sin(t * 21.0f);
            outPosRad[0] = fl.pos.x; outPosRad[1] = fl.pos.y + 0.6f; outPosRad[2] = fl.pos.z;
            outPosRad[3] = 28.0f;
            outColNight[0] = 3.4f * f2; outColNight[1] = 0.45f * f2; outColNight[2] = 0.30f * f2;
            return;
        }

        // 3. Nearest lit Campfire (warm roaring orange firelight!)
        bestD2 = 42.0f * 42.0f;
        int bestCf = -1;
        for (size_t i = 0; i < world.campfires.size(); ++i) {
            if (!world.campfires[i].lit) continue;
            m3d::Vec3 d = world.campfires[i].pos - playerPos;
            float d2 = m3d::dot(d, d);
            if (d2 < bestD2) { bestD2 = d2; bestCf = static_cast<int>(i); }
        }
        if (bestCf >= 0) {
            const auto& cf = world.campfires[bestCf];
            outPosRad[0] = cf.pos.x; outPosRad[1] = cf.pos.y + 1.4f; outPosRad[2] = cf.pos.z;
            outPosRad[3] = 32.0f;
            outColNight[0] = 3.2f * flicker; outColNight[1] = 1.45f * flicker; outColNight[2] = 0.42f * flicker;
        }
    }

    enum class HazardHit {
        None,
        JellyfishSlip,
        UrchinSting,
        PoisonSpore,
        SpikeHurt,
        GeyserLaunch,
        ColdTouch,
        BounceMushroom,
    };

    HazardHit checkHazards(float dt, const m3d::Vec3& playerPos, WorldData& world, m3d::Vec3& outPushDir) {
        outPushDir = {0.0f, 0.0f, 0.0f};
        if (passOutTimer > 0.0f) return HazardHit::None;
        HazardHit hit = HazardHit::None;
        for (auto& h : world.hazards) {
            if (h.cooldown > 0.0f) {
                h.cooldown = std::max(0.0f, h.cooldown - dt);
                continue;
            }
            // Check closest point on player's vertical capsule [feet..head] so flat Shore jellyfish
            // under feet AND spiky urchins on ledges both trigger cleanly!
            float py = std::clamp(h.pos.y, playerPos.y, playerPos.y + 1.45f);
            m3d::Vec3 d = {playerPos.x - h.pos.x, py - h.pos.y, playerPos.z - h.pos.z};
            float r = std::max(1.0f, h.radius);
            float d2 = m3d::dot(d, d);
            if (d2 > r * r) continue;

            h.cooldown = std::max(0.4f, h.baseCooldown);
            float horizLen = std::sqrt(d.x * d.x + d.z * d.z);
            outPushDir = (horizLen > 1e-4f) ? m3d::Vec3{d.x / horizLen, 0.0f, d.z / horizLen} : m3d::Vec3{0.0f, 0.0f, 1.0f};

            // Apply exact serialized PEAK status type & damage amount from BuildPlayer-Level_N!
            if (h.statusType == pkwo::kStatusPoison && h.damage > 0.0f) {
                poison = std::clamp(poison + h.damage, 0.0f, 1.0f);
                poisonCooldown = 30.0f; // Exact Character.prefab poisonReductionCooldown
            } else if (h.statusType == pkwo::kStatusInjury && h.damage > 0.0f) {
                injury = std::clamp(injury + h.damage, 0.0f, 1.0f);
            } else if (h.statusType == pkwo::kStatusHot && h.damage > 0.0f) {
                heat = std::clamp(heat + h.damage, 0.0f, 1.0f);
                heatCooldown = 8.0f; // Exact Character.prefab hotReductionCooldown
            } else if (h.statusType == pkwo::kStatusCold && h.damage > 0.0f) {
                cold = std::clamp(cold + h.damage, 0.0f, 1.0f);
            }

            if (h.kind == pkwo::kHazardJellyfish) {
                hurtFlashTimer = 0.35f;
                showToast("SLIPPED ON JELLYFISH! (+5% POISON)", 2.2f);
                hit = HazardHit::JellyfishSlip;
            } else if (h.kind == pkwo::kHazardSeaUrchin) {
                hurtFlashTimer = 0.42f;
                showToast("SEA URCHIN! (+10% POISON)", 2.2f);
                hit = HazardHit::UrchinSting;
            } else if (h.kind == pkwo::kHazardPoisonSpore) {
                hurtFlashTimer = 0.42f;
                showToast("POISON SPORE CLOUD! (+20% POISON)", 2.2f);
                hit = HazardHit::PoisonSpore;
            } else if (h.kind == pkwo::kHazardGeyser) {
                hurtFlashTimer = 0.35f;
                showToast("VOLCANIC GEYSER! (+30% HEAT)", 2.2f);
                hit = HazardHit::GeyserLaunch;
            } else if (h.kind == pkwo::kHazardSpikes) {
                hurtFlashTimer = 0.45f;
                showToast("THORNS / SPIKES! (+INJURY)", 2.2f);
                hit = HazardHit::SpikeHurt;
            } else if (h.kind == pkwo::kHazardColdRock) {
                hit = HazardHit::ColdTouch;
            } else if (h.kind == pkwo::kHazardBounceMush) {
                showToast("BOUNCE MUSHROOM!", 1.5f);
                hit = HazardHit::BounceMushroom;
            }
            break;
        }
        return hit;
    }

    // Per-frame tick in Level_0: hunger, cold, heat, poison decay, day/night sky, proximity checks
    bool update(float dt, const m3d::Vec3& playerPos, WorldData& world, float& baseStamina, bool& passedOutNow) {
        passedOutNow = false;
        if (toastTimer > 0.0f) toastTimer = std::max(0.0f, toastTimer - dt);
        if (biomeBannerTimer > 0.0f) biomeBannerTimer = std::max(0.0f, biomeBannerTimer - dt);
        if (hurtFlashTimer > 0.0f) hurtFlashTimer = std::max(0.0f, hurtFlashTimer - dt);
        if (energyBoostTimer > 0.0f) energyBoostTimer = std::max(0.0f, energyBoostTimer - dt);
        // Exact Character.prefab decay: 30s cooldown then 0.004/s for Poison; 8s cooldown then 0.013/s for Hot
        if (poisonCooldown > 0.0f) poisonCooldown = std::max(0.0f, poisonCooldown - dt);
        else if (poison > 0.0f) poison = std::max(0.0f, poison - 0.004f * dt);
        if (heatCooldown > 0.0f) heatCooldown = std::max(0.0f, heatCooldown - dt);

        if (pitonRestTimer > 0.0f) {
            pitonRestTimer = std::max(0.0f, pitonRestTimer - dt);
            baseStamina = std::min(maxStamina(), baseStamina + 0.45f * dt);
        }

        // Update burning flares & item pop-out settle timers
        for (size_t i = flares.size(); i > 0; --i) {
            flares[i - 1].timeLeft -= dt;
            if (flares[i - 1].timeLeft <= 0.0f) flares.erase(flares.begin() + (i - 1));
        }
        for (auto& di : droppedItems) {
            if (di.popTimer > 0.0f) di.popTimer = std::max(0.0f, di.popTimer - dt);
        }

        if (summitReached) return false;
        if (passOutTimer > 0.0f) {
            passOutTimer = std::max(0.0f, passOutTimer - dt);
            return false;
        }

        runElapsedSec += dt;
        maxAltitude = std::max(maxAltitude, playerPos.y);

        // Gentle 12-minute PEAK day/night cycle (1 game hour every 30s)
        timeOfDay = std::fmod(timeOfDay + dt * (24.0f / 720.0f), 24.0f);
        bool isNight = (timeOfDay < 5.5f || timeOfDay > 20.5f);

        // Hunger accumulation (exact CharacterAfflictions.cs 0.0005/s * Ascent multiplier)
        hunger = std::clamp(hunger + 0.0005f * ascentHungerRateMul(currentAscent) * dt, 0.0f, 1.0f);

        // Biome detection & smooth lighting transition
        bool biomeChanged = false;
        int bIdx = world.biomeIndexForAltitude(playerPos.y);
        if (bIdx != currentBiome && bIdx >= 0 && bIdx < static_cast<int>(world.biomes.size())) {
            currentBiome = bIdx;
            biomeBanner = world.biomes[bIdx].name;
            biomeBannerTimer = 3.6f;
            biomeChanged = true;
        }

        float coldDelta = 0.0f;
        float heatDelta = (heatCooldown > 0.0f) ? 0.0f : -0.013f; // Exact Character.prefab hotReductionPerSecond
        if (currentBiome >= 0 && currentBiome < static_cast<int>(world.biomes.size())) {
            const auto& b = world.biomes[currentBiome];
            coldDelta += b.cold_rate;
            if (currentBiome == 3) heatDelta = 0.0022f; // Caldera volcanic ambient heat!
            float sunset = std::max(
                1.0f - std::min(1.0f, std::fabs(timeOfDay - 18.5f) / 2.2f),
                1.0f - std::min(1.0f, std::fabs(timeOfDay - 6.2f) / 2.0f));
            float nightF = 0.0f;
            if (timeOfDay > 19.5f) nightF = std::clamp((timeOfDay - 19.5f) / 2.0f, 0.0f, 1.0f);
            else if (timeOfDay < 5.5f) nightF = 1.0f;
            else if (timeOfDay < 7.0f) nightF = std::clamp((7.0f - timeOfDay) / 1.5f, 0.0f, 1.0f);
            sky.lerpToward(b, sunset, nightF, std::min(1.0f, dt * 1.4f));
        }
        if (isNight && ascentNightCold(currentAscent)) coldDelta += 0.002f;
        if (lanternOn) coldDelta -= 0.015f;

        // Proximity checks: Luggage, Campfires, Dropped Items, Placed Pitons, Ropes, Summit
        nearLuggageIdx = -1;
        float bestLugD2 = 3.4f * 3.4f;
        for (size_t i = 0; i < world.luggage.size(); ++i) {
            if (world.luggage[i].opened) continue;
            m3d::Vec3 d = world.luggage[i].pos - playerPos;
            float d2 = m3d::dot(d, d);
            if (d2 < bestLugD2) { bestLugD2 = d2; nearLuggageIdx = static_cast<int>(i); }
        }

        nearCampfireIdx = -1;
        float bestCfD2 = 5.2f * 5.2f;
        bool warmedByFire = false;
        for (size_t i = 0; i < world.campfires.size(); ++i) {
            m3d::Vec3 d = world.campfires[i].pos - playerPos;
            float d2 = m3d::dot(d, d);
            if (d2 < bestCfD2) { bestCfD2 = d2; nearCampfireIdx = static_cast<int>(i); }
            if (world.campfires[i].lit && d2 < 10.0f * 10.0f) warmedByFire = true;
        }
        if (warmedByFire) coldDelta -= 0.06f;
        nearLitCampfire = warmedByFire;

        nearDroppedIdx = -1;
        float bestDropD2 = 2.8f * 2.8f;
        for (size_t i = 0; i < droppedItems.size(); ++i) {
            m3d::Vec3 d = droppedItems[i].pos - playerPos;
            float d2 = m3d::dot(d, d);
            if (d2 < bestDropD2) { bestDropD2 = d2; nearDroppedIdx = static_cast<int>(i); }
        }

        nearPitonIdx = -1;
        for (size_t i = 0; i < pitons.size(); ++i) {
            m3d::Vec3 d = pitons[i].pos - m3d::Vec3{playerPos.x, playerPos.y + 1.1f, playerPos.z};
            if (m3d::dot(d, d) < 2.0f * 2.0f) { nearPitonIdx = static_cast<int>(i); break; }
        }

        onRope = isNearRope(playerPos);

        cold = std::clamp(cold + coldDelta * dt, 0.0f, 1.0f);
        heat = std::clamp(heat + heatDelta * dt, 0.0f, 1.0f);

        m3d::Vec3 toPeak = world.peakPos - playerPos;
        float peakDist2 = m3d::dot(toPeak, toPeak);
        nearSummit = (peakDist2 < 45.0f * 45.0f) || (playerPos.y >= world.peakPos.y - 8.0f && peakDist2 < 120.0f * 120.0f);
        if (peakDist2 < 16.0f * 16.0f) summitReached = true;

        baseStamina = std::min(baseStamina, maxStamina());

        if (totalHardAfflictions() >= 0.995f) {
            passOutTimer = 2.6f;
            passedOutNow = true;
            showToast("PASSED OUT! RESPAWNING AT CAMPFIRE...", 2.6f);
        }
        return biomeChanged;
    }

    void completePassOutRespawn(float& baseStamina) {
        injury = std::min(injury, 0.15f);
        hunger *= 0.5f;
        cold = 0.0f;
        poison = 0.0f;
        heat = 0.0f;
        baseStamina = maxStamina();
        extraStamina = 0.15f;
    }
};

} // namespace game
