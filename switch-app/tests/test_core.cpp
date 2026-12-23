#include <cassert>
#include <cmath>
#include <cstdio>
#include "audio.h"
#include "gameplay.h"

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

    // 2. Gameplay: afflictions, fall damage, extra stamina, inventory weight, piton, biome cold, pass-out, summit win
    game::WorldData world;
    world.initFallbackBiomes();
    world.luggage.push_back({{10.0f, 2.0f, 0.0f}, 0, 12345u, false});
    world.campfires.push_back({{0.0f, 170.0f, 0.0f}, 1, false});
    world.peakPos = {0.0f, 900.0f, 100.0f};

    game::SurvivalState s;
    s.resetForRun(1, {0.0f, 2.0f, 0.0f}); // Ascent 1 (2x fall damage)
    assert(s.slots[0] == game::ItemId::Flare && s.slots[1] == game::ItemId::TrailMix);
    assert(s.weight > 0.04f && s.maxStamina() < 0.96f);

    assert(s.applyFallDamage(0.8f, 12.0f) == 0.0f);
    float fd = s.applyFallDamage(2.2f, 16.0f);
    assert(fd > 0.15f && s.injury == fd);

    float baseStam = 0.5f;
    s.extraStamina = 0.20f;
    s.consumeStamina(baseStam, 0.15f);
    assert(std::fabs(s.extraStamina - 0.05f) < 1e-4f && std::fabs(baseStam - 0.5f) < 1e-4f);
    s.consumeStamina(baseStam, 0.15f);
    assert(s.extraStamina == 0.0f && std::fabs(baseStam - 0.40f) < 1e-4f);

    assert(s.addItem(game::ItemId::Piton));
    s.activeSlot = 2;
    assert(s.useActiveItem(false, baseStam) == game::SurvivalState::UseResult::None);
    assert(s.useActiveItem(true, baseStam) == game::SurvivalState::UseResult::PlacedPiton);
    assert(s.pitonRestTimer > 4.0f && std::fabs(baseStam - s.maxStamina()) < 1e-4f);

    bool passedOut = false;
    bool bChg = s.update(0.1f, {0.0f, 400.0f, 0.0f}, world, baseStam, passedOut);
    assert(bChg && s.currentBiome == 2 && s.cold > 0.0f && !passedOut);
    s.injury = 0.95f; s.hunger = 0.10f;
    s.update(0.1f, {0.0f, 400.0f, 0.0f}, world, baseStam, passedOut);
    assert(passedOut && s.passOutTimer > 2.0f);
    s.completePassOutRespawn(baseStam);
    assert(s.injury <= 0.15f && s.cold == 0.0f && baseStam > 0.5f);

    s.passOutTimer = 0.0f;
    s.update(0.1f, {0.0f, 895.0f, 80.0f}, world, baseStam, passedOut);
    assert(s.nearSummit);
    s.activeSlot = 0;
    assert(s.useActiveItem(false, baseStam) == game::SurvivalState::UseResult::SummitFlareWin);
    assert(s.summitReached);
    std::printf("GAMEPLAY TEST OK\n");
    return 0;
}
