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
    Piton,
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
    float extraStamGain;
    bool consumable;
};

inline const ItemDef& getItemDef(ItemId id) {
    static constexpr ItemDef kDefs[] = {
        {ItemId::None,              "",                   "",      0,                          0, 0.00f, 0.00f, 0.00f, 0.00f, false},
        {ItemId::TrailMix,          "TRAIL MIX",          "EAT",   pkui::kTagIconTrailMix,     1, 0.25f, 0.00f, 0.00f, 0.20f, true},
        {ItemId::GranolaBar,        "GRANOLA BAR",        "EAT",   pkui::kTagIconGranola,      1, 0.35f, 0.00f, 0.00f, 0.15f, true},
        {ItemId::Marshmallow,       "MARSHMALLOW",        "EAT",   pkui::kTagIconMarshmallow,  1, 0.18f, 0.00f, 0.00f, 0.10f, true},
        {ItemId::CookedMarshmallow, "ROASTED MALLOW",     "EAT",   pkui::kTagIconMarshmallow,  1, 0.50f, 0.00f, 0.25f, 0.40f, true},
        {ItemId::Coconut,           "COCONUT HALF",       "EAT",   pkui::kTagIconCoconut,      2, 0.30f, 0.00f, 0.00f, 0.18f, true},
        {ItemId::AppleBerry,        "CRISP BERRY",        "EAT",   pkui::kTagIconBerry,        1, 0.22f, 0.00f, 0.00f, 0.12f, true},
        {ItemId::Bandage,           "BANDAGES",           "HEAL",  pkui::kTagIconBandage,      1, 0.00f, 0.35f, 0.00f, 0.00f, true},
        {ItemId::FirstAidKit,       "FIRST AID KIT",      "HEAL",  pkui::kTagIconMedkit,       3, 0.00f, 0.85f, 0.00f, 0.15f, true},
        {ItemId::EnergyDrink,       "ENERGY DRINK",       "DRINK", pkui::kTagIconEnergyDrink,  1, 0.05f, 0.00f, 0.00f, 0.60f, true},
        {ItemId::Piton,             "CLIMBING PITON",     "ANCHOR",pkui::kTagIconPiton,        2, 0.00f, 0.00f, 0.00f, 0.00f, true},
        {ItemId::Flare,             "SIGNAL FLARE",       "IGNITE",pkui::kTagIconFlare,        1, 0.00f, 0.00f, 0.20f, 0.00f, true},
        {ItemId::Lantern,           "CAMP LANTERN",       "WARM",  pkui::kTagIconLantern,      2, 0.00f, 0.00f, 0.35f, 0.00f, false},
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

struct LuggageState {
    m3d::Vec3 pos;
    uint32_t kind = 0;
    uint32_t seed = 1;
    bool opened = false;
};

struct CampfireState {
    m3d::Vec3 pos;
    uint32_t biomeIdx = 0;
    bool lit = false;
};

struct WorldData {
    std::vector<LuggageState> luggage;
    std::vector<CampfireState> campfires;
    std::vector<pkwo::BiomeDesc> biomes;
    m3d::Vec3 peakPos{0.0f, 950.0f, 1400.0f};
    bool loaded = false;

    void clear() {
        luggage.clear();
        campfires.clear();
        biomes.clear();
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
        biomes.push_back(makeB("TROPICS", 165.0f, 0.30f,0.72f,0.68f, 0.56f,0.86f,0.76f, 0.78f,0.92f,0.82f, 1.58f,1.46f,1.02f, 0.30f,0.44f,0.38f, 0.86f, 0.0000f, 5, 9));
        biomes.push_back(makeB("ALPINE",  370.0f, 0.28f,0.56f,0.82f, 0.58f,0.78f,0.92f, 0.86f,0.92f,0.97f, 1.55f,1.48f,1.32f, 0.34f,0.44f,0.56f, 0.78f, 0.0018f, 6, 10));
        biomes.push_back(makeB("CALDERA", 600.0f, 0.46f,0.24f,0.22f, 0.76f,0.42f,0.26f, 0.90f,0.62f,0.38f, 1.75f,1.15f,0.72f, 0.42f,0.28f,0.24f, 0.72f, 0.0000f, 7, 10));
        biomes.push_back(makeB("THE PEAK",820.0f, 0.34f,0.70f,0.88f, 0.72f,0.90f,0.96f, 0.94f,0.96f,0.92f, 1.78f,1.62f,1.24f, 0.40f,0.48f,0.54f, 1.25f, 0.0012f, 8, 11));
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
            hdr.version != pkwo::kVersion) {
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
        std::fclose(f);

        luggage.reserve(lds.size());
        for (const auto& l : lds) {
            luggage.push_back({{l.pos[0], l.pos[1], l.pos[2]}, l.kind, l.seed, false});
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

    void lerpToward(const pkwo::BiomeDesc& target, float dayWarmth, float nightFactor, float t) {
        auto mix3 = [&](float dst[3], const float src[3], float rMul, float gMul, float bMul) {
            dst[0] += (src[0] * rMul - dst[0]) * t;
            dst[1] += (src[1] * gMul - dst[1]) * t;
            dst[2] += (src[2] * bMul - dst[2]) * t;
        };
        float nDim = 1.0f - nightFactor * 0.65f;
        float wR = 1.0f + dayWarmth * 0.16f;
        float wG = 1.0f - dayWarmth * 0.08f;
        float wB = 1.0f - dayWarmth * 0.24f;
        mix3(skyTop, target.sky_top, nDim * wR, nDim * wG, nDim * (0.95f + nightFactor * 0.35f) * wB);
        mix3(skyMid, target.sky_mid, nDim * wR, nDim * wG, nDim * (0.95f + nightFactor * 0.25f) * wB);
        mix3(skyHor, target.sky_hor, nDim * wR, nDim * wG, nDim * wB);
        float sunDim = 1.0f - nightFactor * 0.78f;
        mix3(sunCol, target.sun_col, sunDim * wR, sunDim * wG, sunDim * wB);
        mix3(ambSky, target.amb_sky, 1.0f - nightFactor * 0.48f, 1.0f - nightFactor * 0.45f, 1.0f - nightFactor * 0.22f);
        fogMul += (target.fog_mul - fogMul) * t;
    }
};

struct SurvivalState {
    // Afflictions (0..1 each, matching CharacterAfflictions.cs)
    float injury = 0.0f;
    float hunger = 0.0f;
    float cold = 0.0f;
    float weight = 0.0f;
    float extraStamina = 0.0f;

    // 3-slot PEAK hotbar (items 1..3)
    ItemId slots[3] = {ItemId::None, ItemId::None, ItemId::None};
    int activeSlot = 0;

    // Run progression & interactable state
    int currentAscent = 0;
    int currentBiome = 0;
    float runElapsedSec = 0.0f;
    float timeOfDay = 9.0f; // 9:00 AM spawn like DayNightManager.startingTimeOfDay
    float maxAltitude = 0.0f;
    int luggageOpened = 0;
    int campfiresLit = 0;

    // Checkpoint, pass-out, piton, lantern, & victory state
    bool hasCheckpoint = false;
    m3d::Vec3 checkpointPos{0.0f, 0.0f, 0.0f};
    float pitonRestTimer = 0.0f;
    float energyBoostTimer = 0.0f;
    bool lanternOn = false;
    float passOutTimer = 0.0f;
    bool summitReached = false;
    bool flareFired = false;

    // Proximity prompts & toast banners
    int nearLuggageIdx = -1;
    int nearCampfireIdx = -1;
    bool nearSummit = false;
    std::string toastText;
    float toastTimer = 0.0f;
    std::string biomeBanner;
    float biomeBannerTimer = 0.0f;
    float hurtFlashTimer = 0.0f;
    float stepAccum = 0.0f;

    SkyPalette sky{};

    void resetForRun(int ascent, const m3d::Vec3& spawnPos) {
        injury = hunger = cold = weight = 0.0f;
        extraStamina = 0.0f;
        slots[0] = (ascent < 4) ? ItemId::Flare : ItemId::None; // Ascent 4+: no starting flare!
        slots[1] = ItemId::TrailMix;
        slots[2] = ItemId::None;
        activeSlot = 0;
        currentAscent = ascent;
        currentBiome = 0;
        runElapsedSec = 0.0f;
        timeOfDay = 9.0f;
        maxAltitude = spawnPos.y;
        luggageOpened = 0;
        campfiresLit = 0;
        hasCheckpoint = true;
        checkpointPos = spawnPos;
        pitonRestTimer = 0.0f;
        energyBoostTimer = 0.0f;
        lanternOn = false;
        passOutTimer = 0.0f;
        summitReached = false;
        flareFired = false;
        nearLuggageIdx = -1;
        nearCampfireIdx = -1;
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

    void recomputeWeight() {
        int units = 0;
        int mod = ascentWeightMod(currentAscent);
        for (int i = 0; i < 3; ++i) {
            if (slots[i] != ItemId::None) {
                units += std::max(1, getItemDef(slots[i]).weightUnits + mod);
            }
        }
        weight = std::clamp(units * 0.025f, 0.0f, 0.45f);
    }

    float totalHardAfflictions() const {
        return injury + hunger + cold;
    }

    float maxStamina() const {
        return std::clamp(1.0f - (injury + hunger + cold + weight), 0.0f, 1.0f);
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
        hurtFlashTimer = 0.45f;
        return dmg;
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
        return false;
    }

    ItemId dropActiveItem() {
        ItemId dropped = slots[activeSlot];
        if (dropped != ItemId::None) {
            slots[activeSlot] = ItemId::None;
            if (dropped == ItemId::Lantern) lanternOn = false;
            recomputeWeight();
            showToast(std::string("DROPPED ") + getItemDef(dropped).name, 1.8f);
        }
        return dropped;
    }

    static ItemId rollLuggageLoot(uint32_t kind, uint32_t seed) {
        uint32_t h = seed ^ (seed >> 16);
        h *= 0x7feb352du;
        h ^= (h >> 15);
        if (kind == 3) { // Medical luggage
            return (h % 3 == 0) ? ItemId::FirstAidKit : ItemId::Bandage;
        }
        if (kind == 2) { // Rare / Explorer luggage
            static constexpr ItemId kRare[] = {
                ItemId::FirstAidKit, ItemId::EnergyDrink, ItemId::Piton, ItemId::Lantern, ItemId::Flare
            };
            return kRare[h % 5];
        }
        static constexpr ItemId kStd[] = {
            ItemId::TrailMix, ItemId::GranolaBar, ItemId::Marshmallow,
            ItemId::Coconut, ItemId::AppleBerry, ItemId::Bandage,
            ItemId::EnergyDrink, ItemId::Piton, ItemId::Lantern
        };
        return kStd[h % 9];
    }

    enum class UseResult {
        None,
        AteFood,
        DrankEnergy,
        HealedInjury,
        PlacedPiton,
        ToggledLantern,
        FiredFlare,
        SummitFlareWin,
    };

    UseResult useActiveItem(bool isClimbing, float& baseStamina) {
        ItemId id = slots[activeSlot];
        if (id == ItemId::None) return UseResult::None;
        const auto& def = getItemDef(id);

        if (id == ItemId::Lantern) {
            lanternOn = !lanternOn;
            showToast(lanternOn ? "LANTERN LIT (WARMTH)" : "LANTERN OFF", 1.8f);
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
            showToast("PITON ANCHORED! RESTING...", 2.5f);
            return UseResult::PlacedPiton;
        }
        if (id == ItemId::Flare) {
            slots[activeSlot] = ItemId::None;
            recomputeWeight();
            flareFired = true;
            cold = std::max(0.0f, cold - def.coldHeal);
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
        cold = std::max(0.0f, cold - def.coldHeal);
        extraStamina = std::clamp(extraStamina + def.extraStamGain, 0.0f, 1.0f);
        if (id == ItemId::EnergyDrink) energyBoostTimer = 12.0f;

        slots[activeSlot] = ItemId::None;
        recomputeWeight();
        baseStamina = std::min(maxStamina(), baseStamina + 0.15f);

        if (def.injuryHeal > 0.0f) {
            showToast(std::string("USED ") + def.name + " (-INJURY)", 2.0f);
            return UseResult::HealedInjury;
        }
        if (id == ItemId::EnergyDrink) {
            showToast("ENERGY DRINK! +EXTRA STAMINA", 2.2f);
            return UseResult::DrankEnergy;
        }
        showToast(std::string("ATE ") + def.name, 2.0f);
        return UseResult::AteFood;
    }

    // Per-frame tick in Level_0: hunger, biome cold, day/night sky, campfire warmth, proximity checks
    // Returns true if a new biome was entered (caller can switch music/ambience)
    bool update(float dt, const m3d::Vec3& playerPos, WorldData& world, float& baseStamina, bool& passedOutNow) {
        passedOutNow = false;
        if (toastTimer > 0.0f) toastTimer = std::max(0.0f, toastTimer - dt);
        if (biomeBannerTimer > 0.0f) biomeBannerTimer = std::max(0.0f, biomeBannerTimer - dt);
        if (hurtFlashTimer > 0.0f) hurtFlashTimer = std::max(0.0f, hurtFlashTimer - dt);
        if (energyBoostTimer > 0.0f) energyBoostTimer = std::max(0.0f, energyBoostTimer - dt);
        if (pitonRestTimer > 0.0f) {
            pitonRestTimer = std::max(0.0f, pitonRestTimer - dt);
            baseStamina = std::min(maxStamina(), baseStamina + 0.45f * dt);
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
        if (currentBiome >= 0 && currentBiome < static_cast<int>(world.biomes.size())) {
            const auto& b = world.biomes[currentBiome];
            coldDelta += b.cold_rate;
            // Warm sunset/sunrise tint + night darkening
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

        // Proximity checks: Luggage, Campfires, Summit Peak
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
        if (warmedByFire) {
            coldDelta -= 0.06f;
        }

        if (coldDelta >= 0.0f) cold = std::clamp(cold + coldDelta * dt, 0.0f, 1.0f);
        else cold = std::max(0.0f, cold + coldDelta * dt);

        // Summit Peak proximity check
        m3d::Vec3 toPeak = world.peakPos - playerPos;
        float peakDist2 = m3d::dot(toPeak, toPeak);
        nearSummit = (peakDist2 < 45.0f * 45.0f) || (playerPos.y >= world.peakPos.y - 8.0f && peakDist2 < 120.0f * 120.0f);
        if (peakDist2 < 16.0f * 16.0f) {
            summitReached = true;
        }

        // Cap base stamina to remaining un-afflicted bar
        baseStamina = std::min(baseStamina, maxStamina());

        // Pass-out trigger when hard afflictions fill 100% of the bar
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
        baseStamina = maxStamina();
        extraStamina = 0.15f;
    }
};

} // namespace game
