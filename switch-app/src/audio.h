#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace audio {

static constexpr uint32_t kVersion = 1;
static constexpr uint32_t kSrcRate = 24000;
static constexpr uint32_t kOutRate = 48000;
static constexpr uint32_t kBufFrames = 2048; // 42.6ms @ 48kHz stereo
static constexpr uint32_t kNumBufs = 4;
static constexpr uint32_t kMaxVoices = 12;

enum ClipId : uint32_t {
    kSfxPretitle = 0,
    kMusicTitle = 1,
    kAmbBeach = 2,
    kMusicAirport = 3,
    kMusicShore = 4,
    kMusicTropics = 5,
    kMusicAlpine = 6,
    kMusicCaldera = 7,
    kMusicPeak = 8,
    kAmbWindLow = 9,
    kAmbWindHigh = 10,
    kAmbPeak = 11,
    kSfxUiHover = 12,
    kSfxUiClick = 13,
    kSfxBoardingOpen = 14,
    kSfxBoardingStart = 15,
    kSfxStepSand1 = 16,
    kSfxStepSand2 = 17,
    kSfxStepStone1 = 18,
    kSfxStepStone2 = 19,
    kSfxStepFloor = 20,
    kSfxJump = 21,
    kSfxClimbGrab = 22,
    kSfxClimbLunge = 23,
    kSfxNoStamina = 24,
    kSfxFallHurt = 25,
    kSfxLuggageOpen = 26,
    kSfxItemEquip = 27,
    kSfxEat = 28,
    kSfxEatGood = 29,
    kSfxDrink = 30,
    kSfxHeal = 31,
    kSfxCampfireIgnite = 32,
    kSfxFlareOn = 33,
    kSfxPiton = 34,
    kSfxSummitWin = 35,
    kAmbVolcano = 36,
    kSfxFireCrackle = 37,
    kSfxHazardSting = 38,
    kSfxStepGrass = 39,
    kSfxAirHorn = 40,
    kClipCount = 41,
};

struct Header {
    char magic[4];
    uint32_t version;
    uint32_t clip_count;
    uint32_t sample_rate;
    uint32_t data_off;
    uint32_t data_size;
    uint32_t pad[2];
};

struct ClipDesc {
    uint32_t clip_id;
    uint32_t codec; // 0 = PCM16, 1 = IMA_ADPCM
    uint32_t channels;
    uint32_t sample_frames;
    uint32_t data_off;
    uint32_t data_size;
    uint32_t flags; // 1 = loop
    uint32_t pad;
};

static_assert(sizeof(Header) == 32);
static_assert(sizeof(ClipDesc) == 32);

inline void decodeImaAdpcm(const uint8_t* src, uint32_t srcSize, uint32_t frameCount, std::vector<int16_t>& out) {
    static constexpr int8_t kIdxTab[16] = {
        -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8
    };
    static constexpr int16_t kStepTab[89] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
        253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
        1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
        3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
        12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
    };

    out.clear();
    if (srcSize < 4 || frameCount == 0) return;
    out.resize(frameCount);

    int32_t pred = static_cast<int16_t>(src[0] | (src[1] << 8));
    int32_t stepIdx = std::clamp<int32_t>(src[2], 0, 88);
    out[0] = static_cast<int16_t>(pred);

    uint32_t pos = 4;
    bool high = false;
    uint8_t curByte = 0;
    for (uint32_t i = 1; i < frameCount; ++i) {
        if (!high) {
            if (pos >= srcSize) { out[i] = static_cast<int16_t>(pred); continue; }
            curByte = src[pos++];
            high = true;
        } else {
            high = false;
        }
        uint8_t nib = high ? (curByte & 0x0Fu) : ((curByte >> 4) & 0x0Fu);
        int32_t step = kStepTab[stepIdx];
        int32_t vpdiff = step >> 3;
        if (nib & 4) vpdiff += step;
        if (nib & 2) vpdiff += step >> 1;
        if (nib & 1) vpdiff += step >> 2;
        pred = (nib & 8) ? (pred - vpdiff) : (pred + vpdiff);
        pred = std::clamp<int32_t>(pred, -32768, 32767);
        stepIdx = std::clamp<int32_t>(stepIdx + kIdxTab[nib], 0, 88);
        out[i] = static_cast<int16_t>(pred);
    }
}

struct LoadedClip {
    std::vector<int16_t> pcm; // Decoded mono 24 kHz samples (small & fast; ~10-25 MiB total RAM)
    bool loop = false;
    bool valid = false;
};

struct Voice {
    int32_t clipId = -1;
    double pos = 0.0;   // fractional index in 24 kHz clip
    float rate = 0.5f;  // 24kHz / 48kHz = 0.5 per output sample (pitchable!)
    float volL = 0.0f;
    float volR = 0.0f;
    float targetVol = 0.0f;
    bool loop = false;
    bool active = false;
};

struct AudioEngine {
    LoadedClip clips[kClipCount];
    Voice musicVoice{};
    Voice ambVoice{};
    Voice sfxVoices[kMaxVoices];
    uint32_t nextSfxSlot = 0;

    float masterVol = 0.85f;
    float musicVol = 0.55f;
    float sfxVol = 0.85f;
    bool packLoaded = false;
    bool hwReady = false;

#ifdef __SWITCH__
    AudioOutBuffer bufs[kNumBufs]{};
    int16_t* pcmBufs[kNumBufs] = {};
    bool queued[kNumBufs] = {};
#endif

    bool loadPack(const char* path) {
        FILE* f = std::fopen(path, "rb");
        if (!f) return false;
        Header hdr{};
        if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 ||
            std::memcmp(hdr.magic, "PKAU", 4) != 0 ||
            hdr.version != kVersion || hdr.clip_count == 0) {
            std::fclose(f);
            return false;
        }
        std::vector<ClipDesc> descs(hdr.clip_count);
        if (std::fread(descs.data(), sizeof(ClipDesc), hdr.clip_count, f) != hdr.clip_count) {
            std::fclose(f);
            return false;
        }
        std::vector<uint8_t> raw;
        uint32_t loaded = 0;
        for (const auto& d : descs) {
            if (d.clip_id >= kClipCount || d.data_size == 0 || d.sample_frames == 0) continue;
            raw.resize(d.data_size);
            std::fseek(f, static_cast<long>(hdr.data_off + d.data_off), SEEK_SET);
            if (std::fread(raw.data(), 1, d.data_size, f) != d.data_size) continue;
            auto& c = clips[d.clip_id];
            c.loop = (d.flags & 1u) != 0;
            if (d.codec == 0 && d.data_size == d.sample_frames * 2) {
                c.pcm.resize(d.sample_frames);
                std::memcpy(c.pcm.data(), raw.data(), d.data_size);
                c.valid = true;
                loaded++;
            } else if (d.codec == 1) {
                decodeImaAdpcm(raw.data(), d.data_size, d.sample_frames, c.pcm);
                c.valid = !c.pcm.empty();
                if (c.valid) loaded++;
            }
        }
        std::fclose(f);
        packLoaded = (loaded > 0);
        return packLoaded;
    }

    bool initHardware() {
#ifdef __SWITCH__
        if (R_FAILED(audoutInitialize())) return false;
        if (R_FAILED(audoutStartAudioOut())) {
            audoutExit();
            return false;
        }
        constexpr size_t kBytes = kBufFrames * 2 * sizeof(int16_t);
        static_assert(kBytes % 0x1000 == 0);
        for (uint32_t i = 0; i < kNumBufs; ++i) {
            pcmBufs[i] = static_cast<int16_t*>(std::aligned_alloc(0x1000, kBytes));
            if (!pcmBufs[i]) return false;
            std::memset(pcmBufs[i], 0, kBytes);
            bufs[i].next = nullptr;
            bufs[i].buffer = pcmBufs[i];
            bufs[i].buffer_size = kBytes;
            bufs[i].data_size = kBytes;
            bufs[i].data_offset = 0;
            queued[i] = false;
        }
        hwReady = true;
#endif
        return hwReady;
    }

    void shutdown() {
#ifdef __SWITCH__
        if (hwReady) {
            audoutStopAudioOut();
            audoutExit();
            for (uint32_t i = 0; i < kNumBufs; ++i) {
                std::free(pcmBufs[i]);
                pcmBufs[i] = nullptr;
            }
            hwReady = false;
        }
#endif
    }

    void setMusic(int32_t clipId, float vol = 0.55f) {
        if (musicVoice.active && musicVoice.clipId == clipId) {
            musicVoice.targetVol = vol;
            return;
        }
        if (clipId < 0 || clipId >= static_cast<int32_t>(kClipCount) || !clips[clipId].valid) {
            musicVoice.active = false;
            musicVoice.clipId = -1;
            return;
        }
        musicVoice.clipId = clipId;
        musicVoice.pos = 0.0;
        musicVoice.rate = 0.5f;
        musicVoice.volL = 0.0f;
        musicVoice.volR = 0.0f;
        musicVoice.targetVol = vol;
        musicVoice.loop = true;
        musicVoice.active = true;
    }

    void setAmbience(int32_t clipId, float vol = 0.42f) {
        if (ambVoice.active && ambVoice.clipId == clipId) {
            ambVoice.targetVol = vol;
            return;
        }
        if (clipId < 0 || clipId >= static_cast<int32_t>(kClipCount) || !clips[clipId].valid) {
            ambVoice.active = false;
            ambVoice.clipId = -1;
            return;
        }
        ambVoice.clipId = clipId;
        ambVoice.pos = 0.0;
        ambVoice.rate = 0.5f;
        ambVoice.volL = 0.0f;
        ambVoice.volR = 0.0f;
        ambVoice.targetVol = vol;
        ambVoice.loop = true;
        ambVoice.active = true;
    }

    void playSfx(int32_t clipId, float vol = 0.85f, float pitch = 1.0f, float pan = 0.0f) {
        if (!packLoaded || clipId < 0 || clipId >= static_cast<int32_t>(kClipCount) || !clips[clipId].valid) return;
        Voice& v = sfxVoices[nextSfxSlot % kMaxVoices];
        nextSfxSlot++;
        v.clipId = clipId;
        v.pos = 0.0;
        v.rate = 0.5f * std::clamp(pitch, 0.5f, 1.8f);
        float p = std::clamp(pan, -1.0f, 1.0f);
        v.volL = vol * std::sqrt(0.5f * (1.0f - p));
        v.volR = vol * std::sqrt(0.5f * (1.0f + p));
        v.targetVol = vol;
        v.loop = false;
        v.active = true;
    }

    void mixFrames(int16_t* dstStereo, uint32_t numFrames) {
        const float mScale = masterVol;
        const float musScale = mScale * musicVol;
        const float sfxScale = mScale * sfxVol;

        auto sampleVoice = [&](Voice& v, float gainMul, float& accL, float& accR) {
            if (!v.active || v.clipId < 0 || v.clipId >= static_cast<int32_t>(kClipCount)) return;
            const auto& c = clips[v.clipId];
            if (!c.valid || c.pcm.empty()) { v.active = false; return; }
            const size_t n = c.pcm.size();
            size_t i0 = static_cast<size_t>(v.pos);
            if (i0 >= n) {
                if (v.loop) {
                    v.pos = std::fmod(v.pos, static_cast<double>(n));
                    i0 = static_cast<size_t>(v.pos);
                } else {
                    v.active = false;
                    return;
                }
            }
            size_t i1 = (i0 + 1 < n) ? (i0 + 1) : (v.loop ? 0 : n - 1);
            float frac = static_cast<float>(v.pos - static_cast<double>(i0));
            float s = (static_cast<float>(c.pcm[i0]) * (1.0f - frac) + static_cast<float>(c.pcm[i1]) * frac) / 32768.0f;
            if (v.loop) {
                v.volL += (v.targetVol - v.volL) * 0.0008f;
                v.volR = v.volL;
            }
            accL += s * v.volL * gainMul;
            accR += s * v.volR * gainMul;
            v.pos += static_cast<double>(v.rate);
            if (v.pos >= static_cast<double>(n)) {
                if (v.loop) v.pos -= static_cast<double>(n);
                else v.active = false;
            }
        };

        for (uint32_t f = 0; f < numFrames; ++f) {
            float l = 0.0f, r = 0.0f;
            sampleVoice(musicVoice, musScale, l, r);
            sampleVoice(ambVoice, musScale, l, r);
            for (uint32_t i = 0; i < kMaxVoices; ++i) {
                if (sfxVoices[i].active) sampleVoice(sfxVoices[i], sfxScale, l, r);
            }
            // Soft limiter to guarantee zero harsh digital clipping
            l = std::tanh(l);
            r = std::tanh(r);
            dstStereo[f * 2 + 0] = static_cast<int16_t>(std::clamp(l * 32767.0f, -32767.0f, 32767.0f));
            dstStereo[f * 2 + 1] = static_cast<int16_t>(std::clamp(r * 32767.0f, -32767.0f, 32767.0f));
        }
    }

    void update() {
#ifdef __SWITCH__
        if (!hwReady) return;
        // Reclaim all finished buffers
        for (;;) {
            AudioOutBuffer* rel = nullptr;
            u32 cnt = 0;
            if (R_FAILED(audoutGetReleasedAudioOutBuffer(&rel, &cnt)) || cnt == 0 || !rel) break;
            for (uint32_t i = 0; i < kNumBufs; ++i) {
                if (&bufs[i] == rel) { queued[i] = false; break; }
            }
        }
        // Refill and submit all free buffers
        for (uint32_t i = 0; i < kNumBufs; ++i) {
            if (!queued[i]) {
                mixFrames(pcmBufs[i], kBufFrames);
                if (R_SUCCEEDED(audoutAppendAudioOutBuffer(&bufs[i]))) {
                    queued[i] = true;
                }
            }
        }
#endif
    }
};

} // namespace audio
