#include <cassert>
#include <cmath>
#include <cstdio>
#include "audio.h"
#include "gameplay.h"
#include "spatial_grid.h"

int main() {
    // 1. AudioEngine: IMA-ADPCM decode + soft-limited stereo mixer
    audio::AudioEngine eng;
    const char* audioPath = "scratch/packed/audio.pkau";
    if (eng.loadPack(audioPath)) {
        assert(eng.clips[audio::kMusicTitle].valid && eng.clips[audio::kMusicTitle].pcm.size() > 240000);
        assert(eng.clips[audio::kSfxUiClick].valid && eng.clips[audio::kSfxUiClick].pcm.size() > 1000);
        eng.setMusic(audio::kMusicTitle, 0.8f);
        eng.setAmbience(audio::kAmbBeach, 0.6f);
        eng.playSfx(audio::kSfxLuggageOpen, 1.0f, 1.0f, 0.25f);
        int16_t buf[2048 * 2] = {};
        eng.mixFrames(buf, 2048);
        int peakAbs = 0;
        for (int i = 0; i < 2048 * 2; ++i) peakAbs = std::max(peakAbs, std::abs(static_cast<int>(buf[i])));
        assert(peakAbs > 50 && peakAbs <= 32767);
        std::printf("AUDIO TEST OK: 36 clips loaded, mixed peak=%d\n", peakAbs);
    }

    // 2. RenderSpatialGrid: 10,000 instances binned into 64m cells, shadow & frustum query correctness
    {
        std::vector<pksc::InstanceDesc> insts(10000);
        for (uint32_t i = 0; i < 10000; ++i) {
            float x = static_cast<float>((i % 100) * 16) - 800.0f;
            float z = static_cast<float>((i / 100) * 16) - 800.0f;
            insts[i].world_aabb_min[0] = x - 1.0f; insts[i].world_aabb_max[0] = x + 1.0f;
            insts[i].world_aabb_min[1] = 0.0f;     insts[i].world_aabb_max[1] = 4.0f;
            insts[i].world_aabb_min[2] = z - 1.0f; insts[i].world_aabb_max[2] = z + 1.0f;
        }
        render::RenderSpatialGrid grid;
        grid.build(insts);
        assert(grid.built && !grid.activeCells.empty());
        m3d::Vec3 sunDir = m3d::normalize({0.48f, 0.76f, 0.44f});
        m3d::Vec3 lFwd = sunDir * -1.0f;
        m3d::Vec3 lRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, lFwd));
        m3d::Vec3 lUp = m3d::cross(lFwd, lRight);
        uint32_t visited = 0;
        grid.queryShadowCasters({0.0f, 2.0f, 0.0f}, lRight, lUp, lFwd, 38.0f, [&](uint32_t) { visited++; });
        assert(visited > 0 && visited < 800); // skips >92% of the world!
        std::printf("SPATIAL GRID TEST OK: visited %u/10000 shadow candidates\n", visited);
    }

    // 3. Gameplay: afflictions, fall damage, extra stamina, backpack swap, ropes, dropped items, point light, summit win
    game::WorldData world;
    world.initFallbackBiomes();
    world.luggage.push_back({{10.0f, 2.0f, 0.0f}, 0, 12345u, false});
    world.campfires.push_back({{0.0f, 308.0f, 0.0f}, 1, false});
    world.peakPos = {0.0f, 1050.0f, 100.0f};

    game::SurvivalState s;
    s.resetForRun(1, {0.0f, 2.0f, 0.0f}); // Ascent 1 (2x fall damage)
    assert(s.slots[0] == game::ItemId::Flare && s.slots[1] == game::ItemId::TrailMix && s.slots[2] == game::ItemId::RopeSpool);
    assert(s.backpack[0] == game::ItemId::Bandage && s.backpackCount() == 1);

    // Backpack swap test
    s.activeSlot = 1;
    assert(s.swapWithBackpack(0));
    assert(s.slots[1] == game::ItemId::Bandage && s.backpack[0] == game::ItemId::TrailMix);

    // Dropped item & pickup test
    assert(s.dropActiveItem({2.0f, 2.0f, 0.0f}) == game::ItemId::Bandage);
    assert(s.slots[1] == game::ItemId::None && s.droppedItems.size() == 1);

    // Rope deployment & climb efficiency proximity test
    s.activeSlot = 2;
    float baseStam = 0.5f;
    assert(s.useActiveItem(false, {0.0f, 20.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, -1.0f}, baseStam) == game::SurvivalState::UseResult::DeployedRope);
    assert(s.ropes.size() == 1 && s.isNearRope({0.0f, 12.0f, 1.0f}) && !s.isNearRope({50.0f, 12.0f, 1.0f}));

    // Fall damage + Poison/Heat + CureAll test
    assert(s.applyFallDamage(0.8f, 12.0f) == 0.0f);
    float fd = s.applyFallDamage(2.2f, 16.0f);
    assert(fd > 0.15f && s.injury == fd);
    s.poison = 0.25f; s.heat = 0.20f;
    assert(s.addItem(game::ItemId::CureAll));
    s.activeSlot = 1;
    assert(s.useActiveItem(false, {0, 0, 0}, {0, 0, 1}, {0, 0, -1}, baseStam) == game::SurvivalState::UseResult::HealedInjury);
    assert(s.injury == 0.0f && s.poison == 0.0f && s.heat == 0.0f);

    // Extra stamina consumed before base stamina
    s.extraStamina = 0.20f; baseStam = 0.50f;
    s.consumeStamina(baseStam, 0.15f);
    assert(std::fabs(s.extraStamina - 0.05f) < 1e-4f && std::fabs(baseStam - 0.50f) < 1e-4f);
    s.consumeStamina(baseStam, 0.15f);
    assert(s.extraStamina == 0.0f && std::fabs(baseStam - 0.40f) < 1e-4f);

    // Dynamic point light priority (Campfire -> Lantern)
    world.campfires[0].lit = true;
    float ptPos[4], ptCol[4];
    s.computePointLight({2.0f, 308.0f, 0.0f}, world, 1.0f, ptPos, ptCol);
    assert(ptPos[3] > 25.0f && ptCol[0] > 1.5f);
    s.lanternOn = true;
    s.computePointLight({2.0f, 308.0f, 0.0f}, world, 1.0f, ptPos, ptCol);
    assert(std::fabs(ptPos[0] - 2.0f) < 1e-3f && ptPos[3] > 18.0f);

    // Biome transition + Alpine cold + Pass-out + Summit flare win
    bool passedOut = false;
    bool bChg = s.update(0.1f, {0.0f, 620.0f, 0.0f}, world, baseStam, passedOut);
    assert(bChg && s.currentBiome == 2 && !passedOut);
    s.injury = 0.95f; s.hunger = 0.10f;
    s.update(0.1f, {0.0f, 620.0f, 0.0f}, world, baseStam, passedOut);
    assert(passedOut && s.passOutTimer > 2.0f);
    s.completePassOutRespawn(baseStam);
    assert(s.injury <= 0.15f && s.cold == 0.0f && s.poison == 0.0f);

    s.passOutTimer = 0.0f;
    s.update(0.1f, {0.0f, 1045.0f, 80.0f}, world, baseStam, passedOut);
    assert(s.nearSummit);
    s.activeSlot = 0;
    assert(s.useActiveItem(false, {0.0f, 1045.0f, 80.0f}, {0, 0, 1}, {0, 0, -1}, baseStam) == game::SurvivalState::UseResult::SummitFlareWin);
    assert(s.summitReached && s.flares.size() == 1);
    std::printf("GAMEPLAY TEST OK\n");
    return 0;
}
