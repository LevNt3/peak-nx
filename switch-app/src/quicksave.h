#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <vector>
#include <sys/stat.h>

#include "math3d.h"
#include "gameplay.h"

namespace save {

static constexpr const char* kProfilePath = "sdmc:/switch/peak-nx/profile.cfg";
static constexpr const char* kQuicksavePath = "sdmc:/switch/peak-nx/quicksave.dat";
static constexpr uint32_t kQuicksaveVersion = 2;

enum BadgeBits : uint32_t {
    kBadgeFirstSummit  = 1u << 0, // Reach the Peak
    kBadgeNoFalls      = 1u << 1, // Summit with 0 fall injuries
    kBadgeCampChef     = 1u << 2, // Light 3+ campfires in a single climb
    kBadgeLootHoarder  = 1u << 3, // Open 10+ luggage in a single climb
    kBadgeAscentMaster = 1u << 4, // Summit on Ascent 1+
    kBadgeWallClimber  = 1u << 5, // Airport climbing wall under 20s
};

struct ScoutSkin {
    const char* name;
    float rgb[3]; // Linear RGB for 3D Chubby Hand & UI swatch
};

inline constexpr int kScoutSkinCount = 8;
inline const ScoutSkin& getScoutSkin(int idx) {
    static constexpr ScoutSkin kSkins[kScoutSkinCount] = {
        {"PEACH",    {0.76f, 0.50f, 0.34f}},
        {"SUN TAN",  {0.58f, 0.36f, 0.22f}},
        {"CHESTNUT", {0.38f, 0.22f, 0.14f}},
        {"UMBER",    {0.20f, 0.12f, 0.08f}},
        {"MINT",     {0.34f, 0.72f, 0.54f}},
        {"CORAL",    {0.86f, 0.36f, 0.34f}},
        {"SKY BLUE", {0.32f, 0.62f, 0.88f}},
        {"SUNFLOWER",{0.90f, 0.74f, 0.24f}},
    };
    return kSkins[std::clamp(idx, 0, kScoutSkinCount - 1)];
}

struct ScoutProfile {
    int skinIdx = 0;
    int totalSummits = 0;
    float bestSummitSec = 0.0f;
    float bestWallSec = 0.0f;
    int totalLuggage = 0;
    int totalCampfires = 0;
    uint32_t badges = 0;

    bool load(const char* path = kProfilePath) {
        FILE* f = std::fopen(path, "r");
        if (!f) return false;
        char key[64];
        float val = 0.0f;
        while (std::fscanf(f, "%63[^=]=%f\n", key, &val) == 2) {
            if (std::strcmp(key, "skin_idx") == 0) skinIdx = std::clamp(static_cast<int>(val), 0, kScoutSkinCount - 1);
            else if (std::strcmp(key, "total_summits") == 0) totalSummits = std::max(0, static_cast<int>(val));
            else if (std::strcmp(key, "best_summit_sec") == 0) bestSummitSec = std::max(0.0f, val);
            else if (std::strcmp(key, "best_wall_sec") == 0) bestWallSec = std::max(0.0f, val);
            else if (std::strcmp(key, "total_luggage") == 0) totalLuggage = std::max(0, static_cast<int>(val));
            else if (std::strcmp(key, "total_campfires") == 0) totalCampfires = std::max(0, static_cast<int>(val));
            else if (std::strcmp(key, "badges") == 0) badges = static_cast<uint32_t>(std::max(0.0f, val));
        }
        std::fclose(f);
        return true;
    }

    bool save(const char* path = kProfilePath) const {
        mkdir("sdmc:/switch", 0755);
        mkdir("sdmc:/switch/peak-nx", 0755);
        FILE* f = std::fopen(path, "w");
        if (!f) return false;
        std::fprintf(f, "skin_idx=%d\n", skinIdx);
        std::fprintf(f, "total_summits=%d\n", totalSummits);
        std::fprintf(f, "best_summit_sec=%.2f\n", bestSummitSec);
        std::fprintf(f, "best_wall_sec=%.2f\n", bestWallSec);
        std::fprintf(f, "total_luggage=%d\n", totalLuggage);
        std::fprintf(f, "total_campfires=%d\n", totalCampfires);
        std::fprintf(f, "badges=%u\n", badges);
        std::fflush(f);
        std::fclose(f);
        return true;
    }

    int badgeCount() const {
        int c = 0;
        for (int i = 0; i < 6; ++i) if (badges & (1u << i)) c++;
        return c;
    }
};

struct QuicksaveHeader {
    char magic[4];
    uint32_t version;
    int32_t islandIdx;
    int32_t ascent;
    float feetPos[3];
    float yaw;
    float pitch;
    float stamina;

    float injury;
    float hunger;
    float cold;
    float poison;
    float heat;
    float extraStamina;

    uint8_t slots[3];
    uint8_t backpack[4];
    uint8_t hasBackpack;
    int32_t activeSlot;
    uint32_t flags; // bit0=lanternOn, bit1=hasCheckpoint

    int32_t currentBiome;
    float runElapsedSec;
    float timeOfDay;
    float maxAltitude;
    int32_t luggageOpened;
    int32_t campfiresLit;
    int32_t fallInjuries;
    float checkpointPos[3];

    uint64_t luggageMask[4]; // up to 256 luggage flags
    uint32_t campfireMask;
    uint32_t droppedCount;
    uint32_t ropeCount;
    uint32_t pitonCount;
    uint32_t flareCount;
};

struct QuicksaveSummary {
    bool exists = false;
    int islandIdx = 0;
    int ascent = 0;
    int biomeIdx = 0;
    float altitude = 0.0f;
    float elapsedSec = 0.0f;
};

inline QuicksaveSummary peekQuicksave(const char* path = kQuicksavePath) {
    QuicksaveSummary s{};
    FILE* f = std::fopen(path, "rb");
    if (!f) return s;
    QuicksaveHeader h{};
    if (std::fread(&h, sizeof(h), 1, f) == 1 &&
        std::memcmp(h.magic, "PKQS", 4) == 0 &&
        h.version == kQuicksaveVersion) {
        s.exists = true;
        s.islandIdx = std::clamp(h.islandIdx, 0, 31);
        s.ascent = std::clamp(h.ascent, -1, 7);
        s.biomeIdx = std::clamp(h.currentBiome, 0, 4);
        s.altitude = h.feetPos[1];
        s.elapsedSec = h.runElapsedSec;
    }
    std::fclose(f);
    return s;
}

inline void deleteQuicksave(const char* path = kQuicksavePath) {
    std::remove(path);
}

inline bool writeQuicksave(const char* path, int islandIdx, int ascent,
                           const m3d::Vec3& feetPos, float yaw, float pitch, float stamina,
                           const game::SurvivalState& surv, const game::WorldData& world) {
    mkdir("sdmc:/switch", 0755);
    mkdir("sdmc:/switch/peak-nx", 0755);
    FILE* f = std::fopen(path, "wb");
    if (!f) return false;

    QuicksaveHeader h{};
    std::memcpy(h.magic, "PKQS", 4);
    h.version = kQuicksaveVersion;
    h.islandIdx = islandIdx;
    h.ascent = ascent;
    h.feetPos[0] = feetPos.x; h.feetPos[1] = feetPos.y; h.feetPos[2] = feetPos.z;
    h.yaw = yaw; h.pitch = pitch; h.stamina = stamina;
    h.injury = surv.injury; h.hunger = surv.hunger; h.cold = surv.cold;
    h.poison = surv.poison; h.heat = surv.heat; h.extraStamina = surv.extraStamina;
    for (int i = 0; i < 3; ++i) h.slots[i] = static_cast<uint8_t>(surv.slots[i]);
    for (int i = 0; i < 4; ++i) h.backpack[i] = static_cast<uint8_t>(surv.backpack[i]);
    h.hasBackpack = surv.hasBackpack ? 1 : 0;
    h.activeSlot = surv.activeSlot;
    h.flags = (surv.lanternOn ? 1u : 0u) | (surv.hasCheckpoint ? 2u : 0u);
    h.currentBiome = surv.currentBiome;
    h.runElapsedSec = surv.runElapsedSec;
    h.timeOfDay = surv.timeOfDay;
    h.maxAltitude = surv.maxAltitude;
    h.luggageOpened = surv.luggageOpened;
    h.campfiresLit = surv.campfiresLit;
    h.fallInjuries = surv.fallInjuries;
    h.checkpointPos[0] = surv.checkpointPos.x;
    h.checkpointPos[1] = surv.checkpointPos.y;
    h.checkpointPos[2] = surv.checkpointPos.z;

    for (size_t i = 0; i < world.luggage.size() && i < 256; ++i) {
        if (world.luggage[i].opened) h.luggageMask[i >> 6] |= (1ULL << (i & 63));
    }
    for (size_t i = 0; i < world.campfires.size() && i < 32; ++i) {
        if (world.campfires[i].lit) h.campfireMask |= (1u << i);
    }

    h.droppedCount = static_cast<uint32_t>(std::min<size_t>(surv.droppedItems.size(), 64));
    h.ropeCount = static_cast<uint32_t>(std::min<size_t>(surv.ropes.size(), 32));
    h.pitonCount = static_cast<uint32_t>(std::min<size_t>(surv.pitons.size(), 32));
    h.flareCount = static_cast<uint32_t>(std::min<size_t>(surv.flares.size(), 16));

    bool ok = (std::fwrite(&h, sizeof(h), 1, f) == 1);
    if (ok && h.droppedCount > 0) ok = (std::fwrite(surv.droppedItems.data(), sizeof(game::DroppedItem), h.droppedCount, f) == h.droppedCount);
    if (ok && h.ropeCount > 0) ok = (std::fwrite(surv.ropes.data(), sizeof(game::DeployedRope), h.ropeCount, f) == h.ropeCount);
    if (ok && h.pitonCount > 0) ok = (std::fwrite(surv.pitons.data(), sizeof(game::PlacedPiton), h.pitonCount, f) == h.pitonCount);
    if (ok && h.flareCount > 0) ok = (std::fwrite(surv.flares.data(), sizeof(game::ActiveFlare), h.flareCount, f) == h.flareCount);
    std::fflush(f);
    std::fclose(f);
    return ok;
}

inline bool loadQuicksave(const char* path, int& islandIdx, int& ascent,
                          m3d::Vec3& feetPos, float& yaw, float& pitch, float& stamina,
                          game::SurvivalState& surv, game::WorldData& world) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    QuicksaveHeader h{};
    if (std::fread(&h, sizeof(h), 1, f) != 1 ||
        std::memcmp(h.magic, "PKQS", 4) != 0 ||
        h.version != kQuicksaveVersion) {
        std::fclose(f);
        return false;
    }

    islandIdx = std::clamp(h.islandIdx, 0, 31);
    ascent = std::clamp(h.ascent, -1, 7);
    feetPos = {h.feetPos[0], h.feetPos[1], h.feetPos[2]};
    yaw = h.yaw; pitch = h.pitch; stamina = std::clamp(h.stamina, 0.0f, 1.0f);

    surv.resetForRun(ascent, feetPos);
    surv.injury = std::clamp(h.injury, 0.0f, 1.0f);
    surv.hunger = std::clamp(h.hunger, 0.0f, 1.0f);
    surv.cold = std::clamp(h.cold, 0.0f, 1.0f);
    surv.poison = std::clamp(h.poison, 0.0f, 1.0f);
    surv.heat = std::clamp(h.heat, 0.0f, 1.0f);
    surv.extraStamina = std::clamp(h.extraStamina, 0.0f, 1.0f);
    for (int i = 0; i < 3; ++i) {
        surv.slots[i] = (h.slots[i] < static_cast<uint8_t>(game::ItemId::Count))
            ? static_cast<game::ItemId>(h.slots[i]) : game::ItemId::None;
    }
    for (int i = 0; i < 4; ++i) {
        surv.backpack[i] = (h.backpack[i] < static_cast<uint8_t>(game::ItemId::Count))
            ? static_cast<game::ItemId>(h.backpack[i]) : game::ItemId::None;
    }
    surv.hasBackpack = (h.hasBackpack != 0);
    surv.activeSlot = std::clamp(h.activeSlot, 0, 2);
    surv.lanternOn = (h.flags & 1u) != 0;
    surv.hasCheckpoint = (h.flags & 2u) != 0;
    surv.currentBiome = std::clamp(h.currentBiome, 0, 4);
    surv.runElapsedSec = std::max(0.0f, h.runElapsedSec);
    surv.timeOfDay = std::clamp(h.timeOfDay, 0.0f, 24.0f);
    surv.maxAltitude = h.maxAltitude;
    surv.luggageOpened = std::max(0, h.luggageOpened);
    surv.campfiresLit = std::max(0, h.campfiresLit);
    surv.fallInjuries = std::max(0, h.fallInjuries);
    surv.checkpointPos = {h.checkpointPos[0], h.checkpointPos[1], h.checkpointPos[2]};

    for (size_t i = 0; i < world.luggage.size() && i < 256; ++i) {
        world.luggage[i].opened = ((h.luggageMask[i >> 6] >> (i & 63)) & 1ULL) != 0;
    }
    for (size_t i = 0; i < world.campfires.size() && i < 32; ++i) {
        world.campfires[i].lit = ((h.campfireMask >> i) & 1u) != 0;
    }

    if (h.droppedCount <= 64) {
        surv.droppedItems.resize(h.droppedCount);
        if (h.droppedCount > 0) std::fread(surv.droppedItems.data(), sizeof(game::DroppedItem), h.droppedCount, f);
    }
    if (h.ropeCount <= 32) {
        surv.ropes.resize(h.ropeCount);
        if (h.ropeCount > 0) std::fread(surv.ropes.data(), sizeof(game::DeployedRope), h.ropeCount, f);
    }
    if (h.pitonCount <= 32) {
        surv.pitons.resize(h.pitonCount);
        if (h.pitonCount > 0) std::fread(surv.pitons.data(), sizeof(game::PlacedPiton), h.pitonCount, f);
    }
    if (h.flareCount <= 16) {
        surv.flares.resize(h.flareCount);
        if (h.flareCount > 0) std::fread(surv.flares.data(), sizeof(game::ActiveFlare), h.flareCount, f);
    }
    std::fclose(f);
    surv.recomputeWeight();
    return true;
}

} // namespace save
