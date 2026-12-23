#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include "audio.h"
#include "collision.h"
#include "gameplay.h"
#include "quicksave.h"
#include "spatial_grid.h"

int main() {
    // 1. AudioEngine: IMA-ADPCM decode + soft-limited stereo mixer
    audio::AudioEngine eng;
    const char* audioPath = "scratch/packed/audio.pkau";
    if (eng.loadPack(audioPath)) {
        assert(eng.clips[audio::kMusicTitle].valid && eng.clips[audio::kMusicTitle].pcm.size() > 240000);
        assert(eng.clips[audio::kSfxUiClick].valid && eng.clips[audio::kSfxUiClick].pcm.size() > 1000);
        assert(eng.clips[audio::kAmbVolcano].valid && eng.clips[audio::kSfxHazardSting].valid);
        eng.setMusic(audio::kMusicTitle, 0.8f);
        eng.setAmbience(audio::kAmbBeach, 0.6f);
        eng.playSfx(audio::kSfxLuggageOpen, 1.0f, 1.0f, 0.25f);
        int16_t buf[2048 * 2] = {};
        eng.mixFrames(buf, 2048);
        int peakAbs = 0;
        for (int i = 0; i < 2048 * 2; ++i) peakAbs = std::max(peakAbs, std::abs(static_cast<int>(buf[i])));
        assert(peakAbs > 50 && peakAbs <= 32767);
        std::printf("AUDIO TEST OK: %u clips loaded, mixed peak=%d\n", audio::kClipCount, peakAbs);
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
    {
        game::LuggageState l0{};
        l0.pos = {10.0f, 2.0f, 0.0f}; l0.kind = 1; l0.seed = 12345u;
        l0.trayCenter = {10.0f, 2.35f, 0.0f}; l0.hingeAxis = {1.0f, 0.0f, 0.0f};
        world.luggage.push_back(std::move(l0));
    }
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

    // Real Luggage open -> spawns 3 physical 3D items inside suitcase (no auto-give!) + crosshair aim-to-pick + hinge rotation
    {
        size_t beforeItems = s.droppedItems.size();
        int spawned = s.openLuggageAndSpawn(world.luggage[0]);
        assert(spawned == 3 && world.luggage[0].opened && s.droppedItems.size() == beforeItems + 3);
        // Aiming directly at spawned item #2 picks that exact item!
        m3d::Vec3 targetPos = s.droppedItems[beforeItems + 2].pos;
        m3d::Vec3 eye = {targetPos.x, targetPos.y + 1.0f, targetPos.z - 1.5f};
        m3d::Vec3 fwd = m3d::normalize(targetPos - eye);
        int aimed = s.pickAimedItem(eye, fwd);
        assert(aimed == static_cast<int>(beforeItems + 2));
        // Hinge rotation swings lid center upward (+Y) around back hinge
        m3d::Mat4 idM = m3d::Mat4::identity();
        idM.m[12] = 0.0f; idM.m[13] = 1.0f; idM.m[14] = 1.0f;
        m3d::Vec3 piv{0.0f, 1.0f, 0.0f};
        m3d::Vec3 ax{-1.0f, 0.0f, 0.0f};
        if (m3d::cross(ax, m3d::Vec3{0.0f, 0.0f, 1.0f}).y < 0.0f) ax = ax * -1.0f;
        m3d::Mat4 swung = game::makeHingeRotatedMat(idM.m, piv, ax, 1.5707963f);
        assert(swung.m[13] > 1.95f && std::fabs(swung.m[14]) < 0.05f);
    }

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

    // Exact serialized PEAK hazard contact tests:
    // - SlipperyJellyfish: Poison 0.05, 3.0s cooldown
    // - Purple Sea Urchin: Poison 0.10, 1.0s cooldown
    // - Volcanic Geyser:   Hot 0.30, 3.0s cooldown
    world.hazards.push_back({{20.0f, 2.0f, 0.0f}, pkwo::kHazardJellyfish, pkwo::kStatusPoison, 0.05f, 3.0f, 2.1f, 0.0f});
    world.hazards.push_back({{25.0f, 2.0f, 0.0f}, pkwo::kHazardSeaUrchin, pkwo::kStatusPoison, 0.10f, 1.0f, 1.55f, 0.0f});
    world.hazards.push_back({{30.0f, 2.5f, 0.0f}, pkwo::kHazardGeyser,    pkwo::kStatusHot,    0.30f, 3.0f, 2.4f, 0.0f});
    m3d::Vec3 pushDir{};
    s.poison = 0.0f; s.heat = 0.0f;
    assert(s.checkHazards(0.1f, {20.0f, 2.0f, 0.0f}, world, pushDir) == game::SurvivalState::HazardHit::JellyfishSlip);
    assert(std::fabs(s.poison - 0.05f) < 1e-4f);
    assert(s.checkHazards(0.1f, {20.0f, 2.0f, 0.0f}, world, pushDir) == game::SurvivalState::HazardHit::None); // 3s cooldown active
    assert(s.checkHazards(0.1f, {25.0f, 2.0f, 0.0f}, world, pushDir) == game::SurvivalState::HazardHit::UrchinSting);
    assert(std::fabs(s.poison - 0.15f) < 1e-4f); // 0.05 + 0.10 exact!
    assert(s.checkHazards(0.1f, {30.0f, 2.0f, 0.0f}, world, pushDir) == game::SurvivalState::HazardHit::GeyserLaunch);
    assert(std::fabs(s.heat - 0.30f) < 1e-4f); // exact 0.30 Hot!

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

    // 4. Quicksave & ScoutProfile round-trip serialization test
    {
        const char* qsPath = "/tmp/peak_nx_test_qs.dat";
        const char* prPath = "/tmp/peak_nx_test_prof.cfg";
        world.luggage[0].opened = true;
        world.campfires[0].lit = true;
        assert(save::writeQuicksave(qsPath, 7, 3, {12.5f, 345.0f, 89.0f}, 1.25f, -0.3f, 0.72f, s, world));
        auto sum = save::peekQuicksave(qsPath);
        assert(sum.exists && sum.islandIdx == 7 && sum.ascent == 3 && std::fabs(sum.altitude - 345.0f) < 0.01f);

        game::WorldData w2;
        w2.initFallbackBiomes();
        {
            game::LuggageState l0{};
            l0.pos = {10.0f, 2.0f, 0.0f}; l0.kind = 1; l0.seed = 12345u;
            w2.luggage.push_back(std::move(l0));
        }
        w2.campfires.push_back({{0.0f, 308.0f, 0.0f}, 1, false});
        game::SurvivalState s2;
        int outIsl = 0, outAsc = 0;
        m3d::Vec3 outPos{}; float outYaw = 0, outPitch = 0, outStam = 0;
        assert(save::loadQuicksave(qsPath, outIsl, outAsc, outPos, outYaw, outPitch, outStam, s2, w2));
        assert(outIsl == 7 && outAsc == 3 && std::fabs(outPos.y - 345.0f) < 0.01f);
        assert(w2.luggage[0].opened && w2.campfires[0].lit);
        assert(s2.ropes.size() == s.ropes.size() && s2.flares.size() == s.flares.size());
        assert(s2.fallInjuries == s.fallInjuries);
        save::deleteQuicksave(qsPath);
        assert(!save::peekQuicksave(qsPath).exists);

        save::ScoutProfile p1;
        p1.skinIdx = 5; p1.totalSummits = 3; p1.bestSummitSec = 612.5f; p1.badges = save::kBadgeFirstSummit | save::kBadgeNoFalls;
        assert(p1.save(prPath));
        save::ScoutProfile p2;
        assert(p2.load(prPath) && p2.skinIdx == 5 && p2.totalSummits == 3 && p2.badgeCount() == 2);
        std::remove(prPath);
        std::printf("QUICKSAVE & PROFILE TEST OK\n");
    }

    // 5. Real packed PKWO v3 verification if level0.pkwo exists
    {
        game::WorldData realWorld;
        if (realWorld.load("scratch/packed/level0.pkwo")) {
            assert(realWorld.luggage.size() >= 100);
            assert(realWorld.campfires.size() >= 3);
            assert(realWorld.biomes.size() == 5);
            int jellies = 0, urchins = 0;
            for (const auto& h : realWorld.hazards) {
                if (h.kind == pkwo::kHazardJellyfish) { assert(std::fabs(h.damage - 0.05f) < 1e-4f); jellies++; }
                if (h.kind == pkwo::kHazardSeaUrchin) { assert(std::fabs(h.damage - 0.10f) < 1e-4f); urchins++; }
            }
            assert(jellies >= 30 && urchins >= 40);
            std::printf("PKWO V3 TEST OK: %zu luggage, %zu campfires, %zu biomes, %zu hazards (%d jellies, %d urchins)\n",
                        realWorld.luggage.size(), realWorld.campfires.size(),
                        realWorld.biomes.size(), realWorld.hazards.size(), jellies, urchins);
        }
    }
    // 6. Scale-invariant flat 16x16 collision grid stress test (scale = 0.005 FBX mesh, 4,000 tris!)
    {
        // Build a 45x45 grid mesh = 4,050 triangles in centimeter coordinates [-200..+200] scaled by 0.005 -> [-1..+1] world meters!
        constexpr int kN = 45;
        std::vector<pksc::Vertex> verts;
        std::vector<uint32_t> idxs;
        verts.reserve((kN + 1) * (kN + 1));
        for (int z = 0; z <= kN; ++z) {
            for (int x = 0; x <= kN; ++x) {
                float lx = -200.0f + (400.0f * x) / kN;
                float lz = -200.0f + (400.0f * z) / kN;
                verts.push_back({{lx, 0.0f, lz}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f}});
            }
        }
        for (int z = 0; z < kN; ++z) {
            for (int x = 0; x < kN; ++x) {
                uint32_t a = z * (kN + 1) + x;
                uint32_t b = a + 1;
                uint32_t c = a + (kN + 1);
                uint32_t d = c + 1;
                idxs.push_back(a); idxs.push_back(c); idxs.push_back(b);
                idxs.push_back(b); idxs.push_back(c); idxs.push_back(d);
            }
        }
        pksc::MeshDesc md{};
        md.vtx_offset = 0; md.vtx_count = static_cast<uint32_t>(verts.size());
        md.idx_offset = 0; md.idx_count = static_cast<uint32_t>(idxs.size());
        md.aabb_min[0] = -200.0f; md.aabb_min[1] = -0.1f; md.aabb_min[2] = -200.0f;
        md.aabb_max[0] =  200.0f; md.aabb_max[1] =  0.1f; md.aabb_max[2] =  200.0f;
        std::vector<pksc::MeshDesc> meshes{md};
        pksc::MatDesc mat{}; mat.flags = 0;
        std::vector<pksc::MatDesc> mats{mat};
        pksc::InstanceDesc inst{};
        inst.mesh_id = 0; inst.mat_id = 0;
        inst.world_mat[0] = 0.005f; inst.world_mat[5] = 0.005f; inst.world_mat[10] = 0.005f; inst.world_mat[15] = 1.0f;
        inst.world_aabb_min[0] = -1.0f; inst.world_aabb_min[1] = -0.1f; inst.world_aabb_min[2] = -1.0f;
        inst.world_aabb_max[0] =  1.0f; inst.world_aabb_max[1] =  0.1f; inst.world_aabb_max[2] =  1.0f;
        std::vector<pksc::InstanceDesc> insts{inst};

        col::SceneCollider collider;
        collider.build(verts.data(), idxs.data(), &meshes, &mats, &insts);
        auto t0 = std::chrono::steady_clock::now();
        col::SphereResult res{};
        for (int k = 0; k < 200; ++k) {
            res = collider.resolvePlayer({0.1f, -0.05f, 0.1f}, 0.35f, 1.65f);
        }
        auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        assert(res.grounded && res.pos.y >= -0.01f);
        assert(us < 50000); // 200 resolves on 4,050-tri 0.005x scaled mesh must finish well under 50ms!
        std::printf("COLLISION SCALE-0.005 TEST OK: %.1f us/resolve (grounded=1)\n", us / 200.0);
    }
    return 0;
}
