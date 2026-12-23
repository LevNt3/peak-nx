#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <ctime>
#include <vector>
#include <string>
#include <algorithm>
#include <sys/stat.h>
#include <netinet/in.h>

#include <switch.h>
#include <deko3d.h>

#include "pksc_format.h"
#include "pkui_format.h"
#include "pkwo_format.h"
#include "math3d.h"
#include "settings.h"
#include "ui_renderer.h"
#include "collision.h"
#include "audio.h"
#include "gameplay.h"
#include "quicksave.h"
#include "spatial_grid.h"
#include "world_fx.h"

namespace {

constexpr uint32_t kFbNum = 2;
constexpr uint32_t kFbWidth = 1280;
constexpr uint32_t kFbHeight = 720;
constexpr uint32_t kCodeMemSize = 256 * 1024;
constexpr uint32_t kUploadCmdSize = 64 * 1024;
constexpr uint32_t kDynCmdSliceSize = 16 * 1024 * 1024;
constexpr uint32_t kMaxImages = 2048;
constexpr uint32_t kMaxSamplers = 2; // 0 = linear repeat, 1 = linear clamp-to-edge (SDF font + UI sprites + shadow map)
constexpr uint32_t kSlotShadowMap = 63;
constexpr uint32_t kSceneTexSlotBase = 64;
constexpr uint32_t kShadowMapSize = 1536; // Sub-viewport: 0=OFF, 512=LOW, 1024=MED, 1536=HIGH
constexpr uint32_t kMaxInstPerFrame = 32768; // 2 MiB per swapchain slot for GPU hardware instancing
constexpr uint64_t kMaxImageVramBytes = 1536ULL * 1024ULL * 1024ULL;

constexpr const char* kBaseDir = "sdmc:/switch/peak-nx";
constexpr const char* kPerfLogPath = "sdmc:/switch/peak-nx/perf.log";
constexpr const char* kUiPackPath = "sdmc:/switch/peak-nx/ui.pkui";
constexpr const char* kAudioPackPath = "sdmc:/switch/peak-nx/audio.pkau";
constexpr const char* kItemsPackPath = "sdmc:/switch/peak-nx/items.pkit";
constexpr const char* kTitleScenePath = "sdmc:/switch/peak-nx/title.pkscn";
constexpr const char* kAirportScenePath = "sdmc:/switch/peak-nx/airport.pkscn";

// Canonical Unity coordinates from PEAK level1 (Title) and level3 (Airport)
// Backed out slightly to frame the whole crashed BINGBONG plane, ocean left, palms & cliff right
constexpr m3d::Vec3 kTitleCamPos{33.50f, 5.60f, -408.00f};
constexpr float kTitleCamYaw = -0.36f;
constexpr float kTitleCamPitch = 0.02f;
constexpr m3d::Vec3 kAirportKioskPos{-0.42f, 1.45f, 102.43f};
constexpr m3d::Vec3 kAirportPassportPos{-7.01f, 1.35f, 65.49f};
constexpr m3d::Vec3 kAirportPhotoboothPos{-24.37f, 1.66f, 95.89f};
constexpr m3d::Vec3 kAirportClimbWallPos{7.16f, 2.75f, 68.28f};

struct alignas(16) FrameUBO {
    float viewProj[16];
    float lightViewProj[16];
    float sunDir[4];   // xyz = sunDir, w = time
    float eyePos[4];   // xyz = eyePos, w = fogEnd
    float camRight[4]; // xyz = right, w = tanHalfFov * aspect
    float camUp[4];    // xyz = up, w = tanHalfFov
    float camFwd[4];   // xyz = fwd, w = fogStart
    float skyTop[4];   // rgb = sRGB top sky, w = fogMul
    float skyMid[4];   // rgb = sRGB mid sky
    float skyHor[4];   // rgb = sRGB horizon sky
    float sunCol[4];   // rgb = linear sun color
    float ambSky[4];   // rgb = linear sky ambient
    float pointPos[4]; // xyz = dynamic point light world pos, w = radius
    float pointCol[4]; // rgb = linear point light color, w = nightFactor
};
static_assert(sizeof(FrameUBO) <= 2 * DK_UNIFORM_BUF_ALIGNMENT);

struct alignas(16) DrawUBO {
    float baseColor[4];
    float topColor[4];
    float uvScale[4];
    uint32_t flags[4];
};
static_assert(sizeof(DrawUBO) <= DK_UNIFORM_BUF_ALIGNMENT);

enum class AppState {
    Pretitle,
    FirstTimeSetup,
    Title,
    Loading,
    Playing,
};

enum class Overlay {
    None,
    Settings,
    Credits,
    OfflineModal,
    BoardingPass,
    Pause,
    SummitVictory,
    Backpack,
    Passport,
    Controls,
};

enum class SceneKind {
    None,
    Title,
    Airport,
    Level0,
    TestMountain,
};

constexpr uint32_t alignUp(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

constexpr uint64_t alignUp64(uint64_t v, uint64_t a) {
    return (v + a - 1ULL) & ~(a - 1ULL);
}

void writeLogLine(const char* line, bool truncate = false) {
    mkdir("sdmc:/switch", 0755);
    mkdir(kBaseDir, 0755);
    FILE* f = std::fopen(kPerfLogPath, truncate ? "w" : "a");
    if (f) {
        std::fprintf(f, "%s\n", line);
        std::fflush(f);
        std::fclose(f);
    }
    std::printf("%s\n", line);
    std::fflush(stdout);
}

void onDekoDebug(void*, const char* context, DkResult result, const char* message) {
    char buf[384];
    std::snprintf(buf, sizeof(buf), "[DEKO3D] ctx=%s res=%d msg=%s",
                  context ? context : "?", static_cast<int>(result), message ? message : "");
    writeLogLine(buf);
}

void onCmdBufOutOfMem(void*, DkCmdBuf, size_t minReqSize) {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "[DEKO3D] ERROR: cmdbuf out of memory (minReqSize=%zu)", minReqSize);
    writeLogLine(buf);
}

struct SceneData {
    std::string name;
    SceneKind kind = SceneKind::None;
    bool loaded = false;

    std::vector<pksc::MeshDesc> meshes;
    std::vector<pksc::MatDesc> mats;
    std::vector<pksc::InstanceDesc> instances;
    m3d::Vec3 spawnPos{0.0f, 12.0f, -28.0f};
    float sceneMinY = -20.0f;
    uint64_t totalInstTris = 0;

    DkMemBlock vtxMem = nullptr;
    DkMemBlock idxMem = nullptr;
    DkMemBlock imgMem = nullptr;
    std::vector<DkImage> images;
    std::vector<DkResHandle> texHandles;

    col::SceneCollider collider;
    render::RenderSpatialGrid renderGrid;

    uint64_t gpuBytes = 0;
    uint32_t uploadedTexCount = 0;
    uint32_t failedTexCount = 0;
};

struct PlayerState {
    m3d::Vec3 feetPos{0.0f, 2.0f, 0.0f};
    m3d::Vec3 vel{0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;
    float pitch = 0.0f;
    bool grounded = false;
    bool climbing = false;
    bool flyMode = false;
    m3d::Vec3 climbNormal{0.0f, 0.0f, 1.0f};
    float stamina = 1.0f;
    float outOfStamTimer = 0.0f;
    float sinceClimbJump = 1.0f;
    float sinceGrounded = 0.0f;
    float walkBobPhase = 0.0f;
    bool crouching = false;
    bool nearKiosk = false;
    bool nearPassport = false;
    int currentAscent = 0;
};

struct App {
    DkDevice device = nullptr;
    DkQueue queue = nullptr;
    DkSwapchain swapchain = nullptr;

    DkMemBlock fbMem = nullptr;
    DkImage framebuffers[kFbNum];
    DkImageView fbViews[kFbNum];
    DkMemBlock depthMem = nullptr;
    DkImage depthBuffer;
    DkImageView depthView;

    DkMemBlock shadowMem = nullptr;
    DkImage shadowTex;
    DkImageView shadowRenderView;
    DkImageView shadowReadView;
    DkResHandle shadowHandle = 0;

    DkMemBlock codeMem = nullptr;
    uint32_t codeOffset = 0;
    DkShader vsh;
    DkShader fsh;
    DkShader shadowVsh;
    DkShader shadowFsh;
    DkShader skyVsh;
    DkShader skyFsh;
    DkShader uiVsh;
    DkShader uiFsh;

    DkMemBlock uploadCmdMem = nullptr;
    DkCmdBuf uploadCmd = nullptr;

    DkMemBlock dynCmdMem[kFbNum] = {};
    DkCmdBuf dynCmd[kFbNum] = {};
    DkMemBlock uiVtxMem[kFbNum] = {};
    DkMemBlock instMem[kFbNum] = {};
    DkFence frameFences[kFbNum] = {};
    bool fenceSubmitted[kFbNum] = {false, false};

    DkMemBlock uboMem = nullptr;
    DkMemBlock descMem = nullptr;
    DkImageDescriptor* imgDescs = nullptr;
    DkSamplerDescriptor* smpDescs = nullptr;
    DkGpuAddr imgDescAddr = 0;
    DkGpuAddr smpDescAddr = 0;

    DkImage fallbackTex;
    DkMemBlock fallbackTexMem = nullptr;
    DkImage sdfFontTex;
    DkMemBlock sdfFontMem = nullptr;
    DkMemBlock uiSpritesMem = nullptr;
    std::vector<DkImage> uiSpriteImgs;

    // Indices into ui.sprites for shared PEAK sprites (UI_Blur, UI_Banner)
    int32_t spriteIdxBlur = -1;

    ui::UiRenderer ui;
    UserSettings settings;
    save::ScoutProfile profile;
    save::QuicksaveSummary quicksaveInfo;
    std::vector<int> availableIslands;
    int selectedIslandPos = 0;
    int activeIslandIdx = 0;
    bool pendingLoadQuicksave = false;
    SceneData scene;
    PlayerState player;
    audio::AudioEngine audio;
    game::WorldData world;
    game::SurvivalState survival;
    fx::WorldFxMeshes worldFx;
    std::string playerName = "SWITCH SCOUT";
    int backpackCursor = 0;
    bool pretitleSfxPlayed = false;
    bool noStaminaPlayed = false;
    bool wasGrounded = true;
    float preLandVelY = 0.0f;
    bool prevPassOutActive = false;
    bool wallTimerActive = false;
    float wallTimerSec = 0.0f;
    std::string wallFinishMsg;
    float wallFinishTimer = 0.0f;
    float fireCrackleTimer = 0.0f;
    float itemUseAnim = 0.0f;
    bool inWater = false;

    AppState state = AppState::Pretitle;
    Overlay overlay = Overlay::None;
    Overlay overlayReturn = Overlay::None;
    bool shouldQuit = false;

    float stateTime = 0.0f;
    float navRepeatTimer = 0.0f;

    int titleCursor = 2; // 0..6 -> HOST, JOIN, PLAY OFFLINE (default), SETTINGS, CREDITS, DISCORD, QUIT
    int settingsCursor = 0;
    int pauseCursor = 0;
    int boardingAscent = 0;
    float creditsScroll = 0.0f;

    std::string modalTitle;
    std::string modalBody;
    std::string missingAssetWarning;

    SceneKind pendingScene = SceneKind::None;
    AppState pendingNextState = AppState::Title;
    std::string loadingTitle;
    std::string loadingSubtitle;
    int loadingFrames = 0;

    bool loggedFirstFrame = false;
    uint64_t framesInWindow = 0;
    uint64_t windowStartTick = 0;
    float lastFps = 0.0f;
    float lastFrameMs = 0.0f;
    uint32_t lastDrawn = 0;
    uint32_t lastDrawCalls = 0;
    uint32_t lastCulled = 0;
    uint64_t lastTris = 0;
};

void logSnapshot(const App& app, const char* tag) {
    char buf[384];
    std::snprintf(
        buf, sizeof(buf),
        "[%s] scene=%s cull=%d fps=%.1f ms=%.2f drawn=%u/%zu calls=%u culled=%u tris=%llu gpu_mib=%.2f tex=%u(fail=%u)",
        tag,
        app.scene.name.c_str(),
        app.settings.frustumCull ? 1 : 0,
        app.lastFps,
        app.lastFrameMs,
        app.lastDrawn,
        app.scene.instances.size(),
        app.lastDrawCalls,
        app.lastCulled,
        static_cast<unsigned long long>(app.lastTris),
        app.scene.gpuBytes / (1024.0 * 1024.0),
        app.scene.uploadedTexCount,
        app.scene.failedTexCount
    );
    writeLogLine(buf);
}

void beginUploadCmd(App& app) {
    dkCmdBufClear(app.uploadCmd);
    dkCmdBufAddMemory(app.uploadCmd, app.uploadCmdMem, 0, kUploadCmdSize);
}

void submitUploadCmd(App& app) {
    DkCmdList list = dkCmdBufFinishList(app.uploadCmd);
    if (list != 0) {
        dkQueueSubmitCommands(app.queue, list);
        dkQueueWaitIdle(app.queue);
    }
}

bool loadShader(App& app, DkShader* outShader, const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[BOOT] ERROR: failed to open shader %s", path);
        writeLogLine(buf);
        return false;
    }
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::rewind(f);
    if (sz <= 0 || app.codeOffset + static_cast<uint32_t>(sz) + DK_SHADER_CODE_UNUSABLE_SIZE > kCodeMemSize) {
        std::fclose(f);
        return false;
    }
    uint32_t offset = app.codeOffset;
    uint8_t* dst = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(app.codeMem)) + offset;
    if (std::fread(dst, 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    app.codeOffset += alignUp(static_cast<uint32_t>(sz), DK_SHADER_CODE_ALIGNMENT);

    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, app.codeMem, offset);
    dkShaderInitialize(outShader, &maker);
    return dkShaderIsValid(outShader);
}

bool uploadRgba8ToSlot(App& app, DkImage* outImg, DkMemBlock* outMem, uint32_t slot,
                       uint32_t w, uint32_t h, const void* pixels) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, app.device);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = w;
    lm.dimensions[1] = h;
    lm.dimensions[2] = 1;
    lm.mipLevels = 1;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    uint32_t imgSize = alignUp(static_cast<uint32_t>(dkImageLayoutGetSize(&layout)), DK_MEMBLOCK_ALIGNMENT);

    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, imgSize);
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    *outMem = dkMemBlockCreate(&mb);
    if (!*outMem) return false;
    dkImageInitialize(outImg, &layout, *outMem, 0);

    DkImageView iv;
    dkImageViewDefaults(&iv, outImg);
    dkImageDescriptorInitialize(&app.imgDescs[slot], &iv, false, false);

    uint32_t dataBytes = w * h * 4;
    uint32_t stageSize = alignUp(std::max<uint32_t>(dataBytes, DK_MEMBLOCK_ALIGNMENT), DK_MEMBLOCK_ALIGNMENT);
    dkMemBlockMakerDefaults(&mb, app.device, stageSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
    DkMemBlock stage = dkMemBlockCreate(&mb);
    if (!stage) return false;
    std::memcpy(dkMemBlockGetCpuAddr(stage), pixels, dataBytes);

    beginUploadCmd(app);
    DkCopyBuf src = { dkMemBlockGetGpuAddr(stage), 0, 0 };
    DkImageRect rect = { 0, 0, 0, w, h, 1 };
    dkCmdBufCopyBufferToImage(app.uploadCmd, &src, &iv, &rect, 0);
    dkCmdBufBarrier(app.uploadCmd, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
    submitUploadCmd(app);
    dkMemBlockDestroy(stage);
    return true;
}

void loadPkuiPack(App& app) {
    FILE* f = std::fopen(kUiPackPath, "rb");
    if (!f) {
        writeLogLine("[UI] ERROR: sdmc:/switch/peak-nx/ui.pkui not found");
        app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/ui.pkui";
        return;
    }

    pkui::Header hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "PKUI", 4) != 0 || hdr.version != pkui::kVersion) {
        std::fclose(f);
        writeLogLine("[UI] ERROR: invalid PKUI v3 header");
        app.missingAssetWarning = "OUTDATED ui.pkui (expected PKUI v3)";
        return;
    }

    app.ui.hdr = hdr;
    if (std::fread(app.ui.glyphs, sizeof(pkui::Glyph), 95, f) != 95) {
        std::fclose(f); return;
    }
    app.ui.sprites.resize(hdr.sprite_count);
    if (hdr.sprite_count > 0 && std::fread(app.ui.sprites.data(), sizeof(pkui::Sprite), hdr.sprite_count, f) != hdr.sprite_count) {
        std::fclose(f); return;
    }
    app.ui.pages.resize(hdr.page_count);
    if (hdr.page_count > 0 && std::fread(app.ui.pages.data(), sizeof(pkui::Page), hdr.page_count, f) != hdr.page_count) {
        std::fclose(f); return;
    }
    app.ui.nodes.resize(hdr.node_count);
    if (hdr.node_count > 0 && std::fread(app.ui.nodes.data(), sizeof(pkui::Node), hdr.node_count, f) != hdr.node_count) {
        std::fclose(f); return;
    }
    app.ui.strBlob.resize(hdr.str_blob_size);
    if (hdr.str_blob_size > 0 && std::fread(app.ui.strBlob.data(), 1, hdr.str_blob_size, f) != hdr.str_blob_size) {
        std::fclose(f); return;
    }

    // Upload DarumaDropOne-Regular SDF font atlas into slot 1 (linear clamp-to-edge sampler 1)
    if (hdr.font_tex_w > 0 && hdr.font_tex_h > 0 && hdr.font_tex_size == hdr.font_tex_w * hdr.font_tex_h * 4) {
        std::vector<uint8_t> fbuf(hdr.font_tex_size);
        std::fseek(f, hdr.font_tex_off, SEEK_SET);
        if (std::fread(fbuf.data(), 1, hdr.font_tex_size, f) == hdr.font_tex_size) {
            if (uploadRgba8ToSlot(app, &app.sdfFontTex, &app.sdfFontMem, ui::kSlotFontSdf,
                                  hdr.font_tex_w, hdr.font_tex_h, fbuf.data())) {
                app.ui.sdfFontTex = dkMakeTextureHandle(ui::kSlotFontSdf, 1);
            }
        }
    }

    // Upload all exported real Unity sprites into slots [2 .. kSceneTexSlotBase-1]
    uint32_t sc = std::min<uint32_t>(hdr.sprite_count, kSceneTexSlotBase - ui::kSlotSpriteBase);
    app.ui.spriteHandles.assign(hdr.sprite_count, app.ui.whiteTex);
    std::vector<DkImageLayout> layouts(sc);
    std::vector<uint64_t> offsets(sc, 0);
    uint64_t totalBytes = 0;
    uint32_t maxData = 0;
    for (uint32_t i = 0; i < sc; ++i) {
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, app.device);
        lm.type = DkImageType_2D;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = app.ui.sprites[i].tex_w;
        lm.dimensions[1] = app.ui.sprites[i].tex_h;
        lm.dimensions[2] = 1;
        lm.mipLevels = 1;
        dkImageLayoutInitialize(&layouts[i], &lm);
        uint64_t sz = dkImageLayoutGetSize(&layouts[i]);
        uint64_t al = dkImageLayoutGetAlignment(&layouts[i]);
        offsets[i] = alignUp64(totalBytes, al);
        totalBytes = offsets[i] + sz;
        maxData = std::max(maxData, app.ui.sprites[i].data_size);
        // Locate UI_Blur (202x202 with 82px borders on all 4 sides, not UI_Blur_Arrow)
        if (app.spriteIdxBlur < 0 && app.ui.sprites[i].tex_w == 202 &&
            app.ui.sprites[i].border[0] > 70.0f && app.ui.sprites[i].border[1] > 70.0f) {
            app.spriteIdxBlur = static_cast<int32_t>(i);
        }
    }

    if (totalBytes > 0) {
        DkMemBlockMaker mb;
        dkMemBlockMakerDefaults(&mb, app.device, static_cast<uint32_t>(alignUp64(totalBytes, DK_MEMBLOCK_ALIGNMENT)));
        mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
        app.uiSpritesMem = dkMemBlockCreate(&mb);

        dkMemBlockMakerDefaults(&mb, app.device, alignUp(std::max<uint32_t>(maxData, DK_MEMBLOCK_ALIGNMENT), DK_MEMBLOCK_ALIGNMENT));
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
        DkMemBlock stage = dkMemBlockCreate(&mb);

        if (app.uiSpritesMem && stage) {
            app.uiSpriteImgs.resize(sc);
            uint8_t* stageCpu = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(stage));
            DkGpuAddr stageGpu = dkMemBlockGetGpuAddr(stage);
            for (uint32_t i = 0; i < sc; ++i) {
                std::fseek(f, app.ui.sprites[i].data_off, SEEK_SET);
                if (std::fread(stageCpu, 1, app.ui.sprites[i].data_size, f) != app.ui.sprites[i].data_size) continue;
                dkImageInitialize(&app.uiSpriteImgs[i], &layouts[i], app.uiSpritesMem, static_cast<uint32_t>(offsets[i]));
                DkImageView iv;
                dkImageViewDefaults(&iv, &app.uiSpriteImgs[i]);
                uint32_t slot = ui::kSlotSpriteBase + i;
                dkImageDescriptorInitialize(&app.imgDescs[slot], &iv, false, false);

                beginUploadCmd(app);
                DkCopyBuf src = { stageGpu, 0, 0 };
                DkImageRect rect = { 0, 0, 0, app.ui.sprites[i].tex_w, app.ui.sprites[i].tex_h, 1 };
                dkCmdBufCopyBufferToImage(app.uploadCmd, &src, &iv, &rect, 0);
                dkCmdBufBarrier(app.uploadCmd, DkBarrier_Full,
                                DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
                submitUploadCmd(app);

                // Use repeat sampler 0 for DottedLine/tiled, clamp sampler 1 for standard UI sprites
                uint32_t smp = (app.ui.sprites[i].tex_w == 219 && app.ui.sprites[i].tex_h == 115) ? 0u : 1u;
                app.ui.spriteHandles[i] = dkMakeTextureHandle(slot, smp);
            }
        }
        if (stage) dkMemBlockDestroy(stage);
    }

    std::fclose(f);
    app.ui.loadedPack = true;
    char buf[160];
    std::snprintf(buf, sizeof(buf), "[UI] loaded PKUI v3: %u sprites, %u pages, %u Unity UI nodes",
                  hdr.sprite_count, hdr.page_count, hdr.node_count);
    writeLogLine(buf);
}

bool initDescriptorsAndBaseTextures(App& app) {
    uint32_t imgDescBytes = alignUp(kMaxImages * sizeof(DkImageDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
    uint32_t smpDescBytes = alignUp(kMaxSamplers * sizeof(DkSamplerDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
    uint32_t totalDesc = alignUp(imgDescBytes + smpDescBytes, DK_MEMBLOCK_ALIGNMENT);

    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, totalDesc);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    app.descMem = dkMemBlockCreate(&mb);
    if (!app.descMem) return false;

    uint8_t* base = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(app.descMem));
    DkGpuAddr baseGpu = dkMemBlockGetGpuAddr(app.descMem);
    app.imgDescs = reinterpret_cast<DkImageDescriptor*>(base);
    app.smpDescs = reinterpret_cast<DkSamplerDescriptor*>(base + imgDescBytes);
    app.imgDescAddr = baseGpu;
    app.smpDescAddr = baseGpu + imgDescBytes;

    // Sampler 0: linear repeat (3D meshes & tiled UI)
    DkSampler s0;
    dkSamplerDefaults(&s0);
    s0.minFilter = DkFilter_Linear;
    s0.magFilter = DkFilter_Linear;
    s0.mipFilter = DkMipFilter_None;
    dkSamplerDescriptorInitialize(&app.smpDescs[0], &s0);

    // Sampler 1: linear clamp-to-edge (DarumaDropOne SDF font & UI sprites)
    DkSampler s1;
    dkSamplerDefaults(&s1);
    s1.minFilter = DkFilter_Linear;
    s1.magFilter = DkFilter_Linear;
    s1.mipFilter = DkMipFilter_None;
    s1.wrapMode[0] = DkWrapMode_ClampToEdge;
    s1.wrapMode[1] = DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize(&app.smpDescs[1], &s1);

    uint32_t white = 0xFFFFFFFFu;
    if (!uploadRgba8ToSlot(app, &app.fallbackTex, &app.fallbackTexMem, ui::kSlotWhite, 1, 1, &white)) {
        return false;
    }
    app.ui.whiteTex = dkMakeTextureHandle(ui::kSlotWhite, 0);

    // Register real-time directional sun shadow map descriptor in slot 63 (linear clamp sampler 1)
    dkImageDescriptorInitialize(&app.imgDescs[kSlotShadowMap], &app.shadowReadView, false, false);
    app.shadowHandle = dkMakeTextureHandle(kSlotShadowMap, 1);

    loadPkuiPack(app);
    return true;
}

void destroyScene(App& app) {
    if (app.queue) dkQueueWaitIdle(app.queue);
    app.scene.collider.clear();
    if (app.scene.vtxMem) dkMemBlockDestroy(app.scene.vtxMem);
    if (app.scene.idxMem) dkMemBlockDestroy(app.scene.idxMem);
    if (app.scene.imgMem) dkMemBlockDestroy(app.scene.imgMem);
    app.scene = SceneData{};
}

DkImageFormat toDkFormat(uint32_t fmt) {
    switch (fmt) {
        case pksc::kTexFmtRGBA8: return DkImageFormat_RGBA8_Unorm;
        case pksc::kTexFmtBC1:   return DkImageFormat_RGBA_BC1;
        case pksc::kTexFmtBC3:   return DkImageFormat_RGBA_BC3;
        case pksc::kTexFmtBC7:   return DkImageFormat_RGBA_BC7_Unorm;
        default:                 return DkImageFormat_None;
    }
}

void setupPlayerForScene(App& app, SceneKind kind) {
    app.player.vel = {0.0f, 0.0f, 0.0f};
    app.player.grounded = false;
    app.player.climbing = false;
    app.player.stamina = 1.0f;
    app.player.outOfStamTimer = 0.0f;
    app.player.sinceClimbJump = 1.0f;
    app.player.sinceGrounded = 0.0f;
    app.player.nearKiosk = false;
    app.player.flyMode = false;

    if (kind == SceneKind::Title) {
        app.player.feetPos = kTitleCamPos;
        app.player.yaw = kTitleCamYaw;
        app.player.pitch = kTitleCamPitch;
        return;
    }

    app.player.feetPos = app.scene.spawnPos;
    auto hit = app.scene.collider.raycast(
        {app.player.feetPos.x, app.player.feetPos.y + 1.5f, app.player.feetPos.z},
        {0.0f, -1.0f, 0.0f}, 12.0f);
    if (hit.hit) {
        app.player.feetPos.y = hit.point.y + 0.05f;
        app.player.grounded = true;
    }

    if (kind == SceneKind::Airport) {
        app.player.yaw = 0.175f;
        app.player.pitch = -0.04f;
    } else if (kind == SceneKind::Level0) {
        app.player.yaw = 0.0f;
        app.player.pitch = 0.08f;
    } else {
        app.player.yaw = 0.0f;
        app.player.pitch = -0.18f;
    }
}

bool loadPkscScene(App& app, const char* path, const char* label, SceneKind kind, bool buildCollision) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[LOAD] %s not found", path);
        writeLogLine(buf);
        return false;
    }

    pksc::Header hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "PKSC", 4) != 0 || hdr.version != pksc::kVersion) {
        std::fclose(f);
        return false;
    }
    if (hdr.vtx_blob_size == 0 || hdr.idx_blob_size == 0 || hdr.mesh_count == 0 || hdr.inst_count == 0) {
        std::fclose(f);
        return false;
    }

    destroyScene(app);
    app.scene.name = label;
    app.scene.kind = kind;
    app.scene.loaded = true;
    app.scene.spawnPos = {hdr.spawn_pos[0], hdr.spawn_pos[1], hdr.spawn_pos[2]};
    app.scene.sceneMinY = hdr.scene_min[1];

    app.scene.meshes.resize(hdr.mesh_count);
    std::fseek(f, hdr.mesh_table_off, SEEK_SET);
    std::fread(app.scene.meshes.data(), sizeof(pksc::MeshDesc), hdr.mesh_count, f);

    app.scene.mats.resize(hdr.mat_count);
    std::fseek(f, hdr.mat_table_off, SEEK_SET);
    std::fread(app.scene.mats.data(), sizeof(pksc::MatDesc), hdr.mat_count, f);

    // Fix PEAK GD/FoliageGD materials that blend _Color1/_Tint instead of raw _BaseColor in Unity ShaderGraph
    if (kind == SceneKind::Level0 || kind == SceneKind::Title) {
        for (auto& m : app.scene.mats) {
            // M_Foliage_Beach Bark: ShaderGraph blends _Color1 (0.84,0.75,0.67) + _Tint -> warm sandy-tan bark (not salmon pink)
            if (m.base_color[0] > 0.95f && std::fabs(m.base_color[1] - 0.55f) < 0.04f && std::fabs(m.base_color[2] - 0.51f) < 0.04f) {
                m.base_color[0] = 0.68f; m.base_color[1] = 0.50f; m.base_color[2] = 0.33f;
                m.flags &= ~pksc::kMatFlagAlphaClip;
            }
            // M_Foliage Generic 3 (shore beach grass): ShaderGraph uses _Color1 (0.65,0.42,0.17) warm golden wheat grass
            else if ((m.flags & pksc::kMatFlagAlphaClip) &&
                     std::fabs(m.base_color[0] - 0.18f) < 0.03f && std::fabs(m.base_color[1] - 0.11f) < 0.03f && std::fabs(m.base_color[2] - 0.07f) < 0.03f) {
                m.base_color[0] = 0.62f; m.base_color[1] = 0.42f; m.base_color[2] = 0.19f;
            }
            // M_Foliage_Palmtree 5: restore true linear _Tint (0.10, 0.27, 0.14) rich olive-green fronds
            else if ((m.flags & pksc::kMatFlagAlphaClip) &&
                     std::fabs(m.base_color[0] - 0.17f) < 0.04f && std::fabs(m.base_color[1] - 0.47f) < 0.05f && std::fabs(m.base_color[2] - 0.22f) < 0.04f) {
                m.base_color[0] = 0.11f; m.base_color[1] = 0.26f; m.base_color[2] = 0.12f;
            }
        }
    }

    std::vector<pksc::TexDesc> texDescs(hdr.tex_count);
    if (hdr.tex_count > 0) {
        std::fseek(f, hdr.tex_table_off, SEEK_SET);
        std::fread(texDescs.data(), sizeof(pksc::TexDesc), hdr.tex_count, f);
    }

    app.scene.instances.resize(hdr.inst_count);
    std::fseek(f, hdr.inst_table_off, SEEK_SET);
    std::fread(app.scene.instances.data(), sizeof(pksc::InstanceDesc), hdr.inst_count, f);

    for (const auto& inst : app.scene.instances) {
        if (inst.mesh_id < app.scene.meshes.size()) {
            app.scene.totalInstTris += app.scene.meshes[inst.mesh_id].idx_count / 3;
        }
    }

    uint32_t vbytes = alignUp(hdr.vtx_blob_size, DK_MEMBLOCK_ALIGNMENT);
    uint32_t ibytes = alignUp(hdr.idx_blob_size, DK_MEMBLOCK_ALIGNMENT);
    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, vbytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.vtxMem = dkMemBlockCreate(&mb);
    if (!app.scene.vtxMem) { std::fclose(f); destroyScene(app); return false; }
    std::fseek(f, hdr.vtx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.vtxMem), 1, hdr.vtx_blob_size, f);
    app.scene.gpuBytes += vbytes;

    dkMemBlockMakerDefaults(&mb, app.device, ibytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.idxMem = dkMemBlockCreate(&mb);
    if (!app.scene.idxMem) { std::fclose(f); destroyScene(app); return false; }
    std::fseek(f, hdr.idx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.idxMem), 1, hdr.idx_blob_size, f);
    app.scene.gpuBytes += ibytes;

    app.scene.texHandles.assign(hdr.tex_count, app.ui.whiteTex);
    uint32_t uploadCount = std::min<uint32_t>(hdr.tex_count, kMaxImages - kSceneTexSlotBase);
    std::vector<DkImageLayout> layouts(uploadCount);
    std::vector<uint64_t> offsets(uploadCount, 0);
    std::vector<bool> validTex(uploadCount, false);
    uint64_t totalImgBytes = 0;

    for (uint32_t i = 0; i < uploadCount; ++i) {
        DkImageFormat fmt = toDkFormat(texDescs[i].format);
        if (fmt == DkImageFormat_None || texDescs[i].width == 0 || texDescs[i].height == 0 || texDescs[i].data_size == 0) {
            app.scene.failedTexCount++;
            continue;
        }
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, app.device);
        lm.type = DkImageType_2D;
        lm.format = fmt;
        lm.dimensions[0] = texDescs[i].width;
        lm.dimensions[1] = texDescs[i].height;
        lm.dimensions[2] = 1;
        lm.mipLevels = 1;
        dkImageLayoutInitialize(&layouts[i], &lm);
        uint64_t sz = dkImageLayoutGetSize(&layouts[i]);
        uint64_t al = dkImageLayoutGetAlignment(&layouts[i]);
        uint64_t off = alignUp64(totalImgBytes, al);
        if (off + sz > kMaxImageVramBytes) {
            app.scene.failedTexCount++;
            continue;
        }
        offsets[i] = off;
        totalImgBytes = off + sz;
        validTex[i] = true;
    }

    if (totalImgBytes > 0) {
        uint32_t imgMemSize = static_cast<uint32_t>(alignUp64(totalImgBytes, DK_MEMBLOCK_ALIGNMENT));
        dkMemBlockMakerDefaults(&mb, app.device, imgMemSize);
        mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
        app.scene.imgMem = dkMemBlockCreate(&mb);
        if (app.scene.imgMem) {
            app.scene.gpuBytes += imgMemSize;
            app.scene.images.resize(uploadCount);
            uint32_t maxTexData = 0;
            for (uint32_t i = 0; i < uploadCount; ++i) {
                if (validTex[i]) maxTexData = std::max(maxTexData, texDescs[i].data_size);
            }
            uint32_t stageSize = alignUp(std::max<uint32_t>(maxTexData, DK_MEMBLOCK_ALIGNMENT), DK_MEMBLOCK_ALIGNMENT);
            dkMemBlockMakerDefaults(&mb, app.device, stageSize);
            mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
            DkMemBlock stage = dkMemBlockCreate(&mb);
            if (stage) {
                uint8_t* stageCpu = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(stage));
                DkGpuAddr stageGpu = dkMemBlockGetGpuAddr(stage);
                for (uint32_t i = 0; i < uploadCount; ++i) {
                    if (!validTex[i]) continue;
                    std::fseek(f, hdr.tex_blob_off + texDescs[i].data_offset, SEEK_SET);
                    if (std::fread(stageCpu, 1, texDescs[i].data_size, f) != texDescs[i].data_size) {
                        app.scene.failedTexCount++;
                        continue;
                    }
                    dkImageInitialize(&app.scene.images[i], &layouts[i], app.scene.imgMem, static_cast<uint32_t>(offsets[i]));
                    DkImageView iv;
                    dkImageViewDefaults(&iv, &app.scene.images[i]);
                    uint32_t slot = kSceneTexSlotBase + i;
                    dkImageDescriptorInitialize(&app.imgDescs[slot], &iv, false, false);

                    beginUploadCmd(app);
                    DkCopyBuf src = { stageGpu, 0, 0 };
                    DkImageRect rect = { 0, 0, 0, texDescs[i].width, texDescs[i].height, 1 };
                    dkCmdBufCopyBufferToImage(app.uploadCmd, &src, &iv, &rect, 0);
                    dkCmdBufBarrier(app.uploadCmd, DkBarrier_Full,
                                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
                    submitUploadCmd(app);

                    app.scene.texHandles[i] = dkMakeTextureHandle(slot, 0);
                    app.scene.uploadedTexCount++;
                }
                dkMemBlockDestroy(stage);
            }
        }
    }
    std::fclose(f);

    if (buildCollision) {
        app.scene.collider.build(
            static_cast<const pksc::Vertex*>(dkMemBlockGetCpuAddr(app.scene.vtxMem)),
            static_cast<const uint32_t*>(dkMemBlockGetCpuAddr(app.scene.idxMem)),
            &app.scene.meshes, &app.scene.mats, &app.scene.instances);
    }
    app.scene.renderGrid.build(app.scene.instances);

    setupPlayerForScene(app, kind);
    logSnapshot(app, "LOAD");
    return true;
}

void startSceneTransition(App& app, SceneKind target, AppState nextState, const char* title, const char* subtitle) {
    app.pendingScene = target;
    app.pendingNextState = nextState;
    app.loadingTitle = title;
    app.loadingSubtitle = subtitle;
    app.loadingFrames = 0;
    app.overlay = Overlay::None;
    app.state = AppState::Loading;
}

void syncSceneAudio(App& app) {
    if (app.scene.kind == SceneKind::Title) {
        app.audio.setMusic(audio::kMusicTitle, 0.52f);
        app.audio.setAmbience(audio::kAmbBeach, 0.34f);
    } else if (app.scene.kind == SceneKind::Airport) {
        app.audio.setMusic(audio::kMusicAirport, 0.48f);
        app.audio.setAmbience(-1);
    } else if (app.scene.kind == SceneKind::Level0) {
        int b = app.survival.currentBiome;
        if (b >= 0 && b < static_cast<int>(app.world.biomes.size())) {
            app.audio.setMusic(static_cast<int32_t>(app.world.biomes[b].music_clip), 0.42f);
            app.audio.setAmbience(static_cast<int32_t>(app.world.biomes[b].amb_clip), 0.36f);
        } else {
            app.audio.setMusic(audio::kMusicShore, 0.42f);
            app.audio.setAmbience(audio::kAmbBeach, 0.36f);
        }
    }
}

void applyLuggageLidPose(App& app, game::LuggageState& lug) {
    if (lug.lidParts.empty()) return;
    float t = std::clamp(lug.openAnim, 0.0f, 1.0f);
    // Smooth ease-out-back lid swing up to ~104 deg wide open
    float inv = 1.0f - t;
    float eased = 1.0f - inv * inv * inv;
    if (t > 0.0f && t < 1.0f) eased += 0.06f * std::sin(t * 3.14159265f);
    float angle = eased * 1.82f;
    for (const auto& lp : lug.lidParts) {
        if (lp.instIdx >= app.scene.instances.size()) continue;
        m3d::Mat4 rotM = game::makeHingeRotatedMat(lp.origMat, lug.hingePivot, lug.hingeAxis, angle);
        std::memcpy(app.scene.instances[lp.instIdx].world_mat, rotM.m, 64);
    }
}

void bindLuggageLids(App& app) {
    int boundCount = 0;
    for (auto& lug : app.world.luggage) {
        lug.lidParts.clear();
        lug.trayCenter = {lug.pos.x, lug.pos.y + 0.35f, lug.pos.z};
        lug.hingeAxis = {1.0f, 0.0f, 0.0f};
        lug.hingePivot = lug.pos;

        // Collect scene instances belonging to this suitcase (shells + latches within 1.35m)
        struct Cand { uint32_t idx; float cx, cy, cz, sx, sy, sz, minY, maxY; bool isShell; };
        std::vector<Cand> cands;
        float minShellY = 1e9f;
        float bottomMaxY = lug.pos.y + 0.25f;
        float bottomCx = lug.pos.x, bottomCz = lug.pos.z;
        int bottomCnt = 0;

        for (uint32_t k = 0; k < app.scene.instances.size(); ++k) {
            const auto& inst = app.scene.instances[k];
            float cx = 0.5f * (inst.world_aabb_min[0] + inst.world_aabb_max[0]);
            float cy = 0.5f * (inst.world_aabb_min[1] + inst.world_aabb_max[1]);
            float cz = 0.5f * (inst.world_aabb_min[2] + inst.world_aabb_max[2]);
            float dx = cx - lug.pos.x, dy = cy - lug.pos.y, dz = cz - lug.pos.z;
            if (dx * dx + dy * dy + dz * dz > 1.35f * 1.35f) continue;
            float sx = inst.world_aabb_max[0] - inst.world_aabb_min[0];
            float sy = inst.world_aabb_max[1] - inst.world_aabb_min[1];
            float sz = inst.world_aabb_max[2] - inst.world_aabb_min[2];
            float maxXZ = std::max(sx, sz);
            if (maxXZ > 3.6f || sy > 1.4f) continue; // skip rocks/ground
            bool isShell = (maxXZ >= 1.25f);
            if (isShell && cy < minShellY) minShellY = cy;
            cands.push_back({k, cx, cy, cz, sx, sy, sz, inst.world_aabb_min[1], inst.world_aabb_max[1], isShell});
        }
        if (minShellY > 1e8f) continue;

        float lidCx = 0.0f, lidCy = 0.0f, lidCz = 0.0f;
        float lidSx = 0.0f, lidSy = 0.0f, lidSz = 0.0f;
        int lidShellCnt = 0;
        uint32_t firstLidIdx = UINT32_MAX;

        for (const auto& c : cands) {
            if (c.cy > minShellY + 0.14f) {
                game::LuggageLidPart part{};
                part.instIdx = c.idx;
                std::memcpy(part.origMat, app.scene.instances[c.idx].world_mat, 64);
                // Expand lid AABB to cover full 104-deg open swing so frustum culling never clips the raised lid
                auto& inst = app.scene.instances[c.idx];
                inst.world_aabb_min[0] -= 1.2f; inst.world_aabb_max[0] += 1.2f;
                inst.world_aabb_max[1] += 1.8f;
                inst.world_aabb_min[2] -= 1.2f; inst.world_aabb_max[2] += 1.2f;
                lug.lidParts.push_back(part);
                if (c.isShell) {
                    lidCx += c.cx; lidCy += c.cy; lidCz += c.cz;
                    lidSx = std::max(lidSx, c.sx); lidSy = std::max(lidSy, c.sy); lidSz = std::max(lidSz, c.sz);
                    if (firstLidIdx == UINT32_MAX) firstLidIdx = c.idx;
                    lidShellCnt++;
                }
            } else if (c.isShell) {
                bottomCx += c.cx; bottomCz += c.cz;
                bottomMaxY = std::max(bottomMaxY, c.maxY);
                bottomCnt++;
            }
        }
        if (lidShellCnt == 0 || firstLidIdx == UINT32_MAX) {
            lug.lidParts.clear();
            continue;
        }
        lidCx /= lidShellCnt; lidCy /= lidShellCnt; lidCz /= lidShellCnt;
        if (bottomCnt > 0) {
            bottomCx = (bottomCx - lug.pos.x) / bottomCnt;
            bottomCz = (bottomCz - lug.pos.z) / bottomCnt;
        }
        lug.trayCenter = {bottomCx, bottomMaxY - 0.08f, bottomCz};

        // Extract horizontal orientation from lid's world_mat so hinge sits cleanly along back long edge!
        const float* wm = app.scene.instances[firstLidIdx].world_mat;
        m3d::Vec3 axX = {wm[0], 0.0f, wm[2]};
        m3d::Vec3 axZ = {wm[8], 0.0f, wm[10]};
        float lenX = std::sqrt(axX.x * axX.x + axX.z * axX.z);
        float lenZ = std::sqrt(axZ.x * axZ.x + axZ.z * axZ.z);
        axX = (lenX > 1e-4f) ? m3d::Vec3{axX.x / lenX, 0.0f, axX.z / lenX} : m3d::Vec3{1.0f, 0.0f, 0.0f};
        axZ = (lenZ > 1e-4f) ? m3d::Vec3{axZ.x / lenZ, 0.0f, axZ.z / lenZ} : m3d::Vec3{0.0f, 0.0f, 1.0f};

        // Hinge runs along long horizontal axis; pivot sits along the shorter horizontal edge
        m3d::Vec3 backDir = (lidSx >= lidSz) ? axZ : axX;
        m3d::Vec3 hingeAx = (lidSx >= lidSz) ? axX : axZ;
        float halfShort = 0.42f * std::min(lidSx, lidSz);
        m3d::Vec3 lidCenter = {lidCx, lidCy, lidCz};
        lug.hingePivot = {lidCx - backDir.x * halfShort, lidCy - lidSy * 0.25f, lidCz - backDir.z * halfShort};
        // Guarantee positive angle swings the lid UPWARD (+Y) and BACK away from the suitcase tray!
        if (m3d::cross(hingeAx, lidCenter - lug.hingePivot).y < 0.0f) {
            hingeAx = hingeAx * -1.0f;
        }
        lug.hingeAxis = hingeAx;
        if (lug.opened) {
            lug.openAnim = 1.0f;
            applyLuggageLidPose(app, lug);
        }
        boundCount++;
    }
    char lbuf[96];
    std::snprintf(lbuf, sizeof(lbuf), "[WORLD] bound %d/%zu real 3D suitcase lids", boundCount, app.world.luggage.size());
    writeLogLine(lbuf);
}

void executePendingSceneLoad(App& app) {
    bool ok = false;
    if (app.pendingScene == SceneKind::Title) {
        ok = loadPkscScene(app, kTitleScenePath, "title", SceneKind::Title, false);
        if (!ok) app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/title.pkscn";
    } else if (app.pendingScene == SceneKind::Airport) {
        ok = loadPkscScene(app, kAirportScenePath, "airport", SceneKind::Airport, true);
        if (!ok) app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/airport.pkscn";
    } else if (app.pendingScene == SceneKind::Level0) {
        char scPath[128], woPath[128], lbl[32];
        int lvl = std::clamp(app.activeIslandIdx, 0, 31);
        std::snprintf(scPath, sizeof(scPath), "%s/level%d.pkscn", kBaseDir, lvl);
        std::snprintf(woPath, sizeof(woPath), "%s/level%d.pkwo", kBaseDir, lvl);
        std::snprintf(lbl, sizeof(lbl), "level%d", lvl);
        ok = loadPkscScene(app, scPath, lbl, SceneKind::Level0, true);
        if (!ok) {
            app.missingAssetWarning = std::string("MISSING ") + scPath;
        }
        app.world.load(woPath);
        if (app.pendingLoadQuicksave) {
            app.pendingLoadQuicksave = false;
            int loadedIsland = lvl, loadedAscent = app.player.currentAscent;
            if (save::loadQuicksave(save::kQuicksavePath, loadedIsland, loadedAscent,
                                    app.player.feetPos, app.player.yaw, app.player.pitch, app.player.stamina,
                                    app.survival, app.world)) {
                app.activeIslandIdx = loadedIsland;
                app.player.currentAscent = loadedAscent;
                app.survival.showToast("CLIMB RESUMED FROM QUICKSAVE", 2.5f);
                writeLogLine("[SAVE] resumed run from quicksave.dat");
            } else {
                app.survival.resetForRun(app.player.currentAscent, app.player.feetPos);
            }
        } else {
            app.survival.resetForRun(app.player.currentAscent, app.player.feetPos);
        }
        bindLuggageLids(app);
        app.prevPassOutActive = false;
        app.wasGrounded = true;
        app.preLandVelY = 0.0f;
    }
    if (app.pendingScene == SceneKind::Title) {
        app.quicksaveInfo = save::peekQuicksave();
    }
    app.pendingScene = SceneKind::None;
    app.state = app.pendingNextState;
    app.stateTime = 0.0f;
    syncSceneAudio(app);
}

bool initGraphics(App& app) {
    writeLogLine("[BOOT] creating deko3d device");
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginLowerLeft;
    dm.cbDebug = onDekoDebug;
    app.device = dkDeviceCreate(&dm);
    if (!app.device) return false;

    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, app.device);
    qm.flags = DkQueueFlags_Graphics;
    app.queue = dkQueueCreate(&qm);
    if (!app.queue) return false;

    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, app.device);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_HwCompression;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = kFbWidth;
    lm.dimensions[1] = kFbHeight;
    DkImageLayout fbLayout;
    dkImageLayoutInitialize(&fbLayout, &lm);
    uint32_t fbSize = alignUp(static_cast<uint32_t>(dkImageLayoutGetSize(&fbLayout)), dkImageLayoutGetAlignment(&fbLayout));

    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, alignUp(kFbNum * fbSize, DK_MEMBLOCK_ALIGNMENT));
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    app.fbMem = dkMemBlockCreate(&mb);
    if (!app.fbMem) return false;

    DkImage const* scImgs[kFbNum];
    for (uint32_t i = 0; i < kFbNum; ++i) {
        dkImageInitialize(&app.framebuffers[i], &fbLayout, app.fbMem, i * fbSize);
        dkImageViewDefaults(&app.fbViews[i], &app.framebuffers[i]);
        scImgs[i] = &app.framebuffers[i];
    }

    DkSwapchainMaker scm;
    dkSwapchainMakerDefaults(&scm, app.device, nwindowGetDefault(), scImgs, kFbNum);
    app.swapchain = dkSwapchainCreate(&scm);
    if (!app.swapchain) return false;

    dkImageLayoutMakerDefaults(&lm, app.device);
    lm.flags = DkImageFlags_UsageRender | DkImageFlags_HwCompression;
    lm.format = DkImageFormat_Z24S8;
    lm.dimensions[0] = kFbWidth;
    lm.dimensions[1] = kFbHeight;
    DkImageLayout depthLayout;
    dkImageLayoutInitialize(&depthLayout, &lm);
    uint32_t depthSize = alignUp(static_cast<uint32_t>(dkImageLayoutGetSize(&depthLayout)), DK_MEMBLOCK_ALIGNMENT);
    dkMemBlockMakerDefaults(&mb, app.device, depthSize);
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    app.depthMem = dkMemBlockCreate(&mb);
    if (!app.depthMem) return false;
    dkImageInitialize(&app.depthBuffer, &depthLayout, app.depthMem, 0);
    dkImageViewDefaults(&app.depthView, &app.depthBuffer);

    // 1024x1024 directional sun shadow map (Z24S8 depth texture)
    dkImageLayoutMakerDefaults(&lm, app.device);
    lm.type = DkImageType_2D;
    lm.flags = DkImageFlags_UsageRender;
    lm.format = DkImageFormat_Z24S8;
    lm.dimensions[0] = kShadowMapSize;
    lm.dimensions[1] = kShadowMapSize;
    lm.dimensions[2] = 1;
    lm.mipLevels = 1;
    DkImageLayout shadowLayout;
    dkImageLayoutInitialize(&shadowLayout, &lm);
    uint32_t shadowSize = alignUp(static_cast<uint32_t>(dkImageLayoutGetSize(&shadowLayout)), DK_MEMBLOCK_ALIGNMENT);
    dkMemBlockMakerDefaults(&mb, app.device, shadowSize);
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    app.shadowMem = dkMemBlockCreate(&mb);
    if (!app.shadowMem) return false;
    dkImageInitialize(&app.shadowTex, &shadowLayout, app.shadowMem, 0);
    dkImageViewDefaults(&app.shadowRenderView, &app.shadowTex);
    dkImageViewDefaults(&app.shadowReadView, &app.shadowTex);
    app.shadowReadView.swizzle[0] = DkImageSwizzle_Red;
    app.shadowReadView.swizzle[1] = DkImageSwizzle_Red;
    app.shadowReadView.swizzle[2] = DkImageSwizzle_Red;
    app.shadowReadView.swizzle[3] = DkImageSwizzle_One;

    dkMemBlockMakerDefaults(&mb, app.device, kCodeMemSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    app.codeMem = dkMemBlockCreate(&mb);
    if (!app.codeMem) return false;

    if (!loadShader(app, &app.vsh, "romfs:/shaders/basic_vsh.dksh") ||
        !loadShader(app, &app.fsh, "romfs:/shaders/basic_fsh.dksh") ||
        !loadShader(app, &app.shadowVsh, "romfs:/shaders/shadow_vsh.dksh") ||
        !loadShader(app, &app.shadowFsh, "romfs:/shaders/shadow_fsh.dksh") ||
        !loadShader(app, &app.skyVsh, "romfs:/shaders/sky_vsh.dksh") ||
        !loadShader(app, &app.skyFsh, "romfs:/shaders/sky_fsh.dksh") ||
        !loadShader(app, &app.uiVsh, "romfs:/shaders/ui_vsh.dksh") ||
        !loadShader(app, &app.uiFsh, "romfs:/shaders/ui_fsh.dksh")) {
        return false;
    }

    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, app.device);
    cbm.cbAddMem = onCmdBufOutOfMem;
    app.uploadCmd = dkCmdBufCreate(&cbm);
    dkMemBlockMakerDefaults(&mb, app.device, kUploadCmdSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.uploadCmdMem = dkMemBlockCreate(&mb);
    if (!app.uploadCmd || !app.uploadCmdMem) return false;

    uint32_t uiVtxBytes = alignUp(ui::kMaxQuads * 6 * sizeof(ui::UiVertex), DK_MEMBLOCK_ALIGNMENT);
    uint32_t instBytes = alignUp(kMaxInstPerFrame * 16 * sizeof(float), DK_MEMBLOCK_ALIGNMENT);
    for (uint32_t i = 0; i < kFbNum; ++i) {
        app.dynCmd[i] = dkCmdBufCreate(&cbm);
        dkMemBlockMakerDefaults(&mb, app.device, kDynCmdSliceSize);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        app.dynCmdMem[i] = dkMemBlockCreate(&mb);

        dkMemBlockMakerDefaults(&mb, app.device, uiVtxBytes);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
        app.uiVtxMem[i] = dkMemBlockCreate(&mb);

        dkMemBlockMakerDefaults(&mb, app.device, instBytes);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
        app.instMem[i] = dkMemBlockCreate(&mb);
        if (!app.dynCmd[i] || !app.dynCmdMem[i] || !app.uiVtxMem[i] || !app.instMem[i]) return false;
    }

    dkMemBlockMakerDefaults(&mb, app.device, alignUp(3 * DK_UNIFORM_BUF_ALIGNMENT, DK_MEMBLOCK_ALIGNMENT));
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    app.uboMem = dkMemBlockCreate(&mb);
    if (!app.uboMem) return false;

    if (!initDescriptorsAndBaseTextures(app)) return false;
    app.worldFx.init(app.device);
    if (app.worldFx.loadItemPack(app.device, kItemsPackPath)) {
        writeLogLine("[FX] loaded real 3D PEAK items.pkit");
    }
    writeLogLine("[BOOT] initGraphics complete");
    return true;
}

void shutdownGraphics(App& app) {
    if (app.queue) dkQueueWaitIdle(app.queue);
    app.worldFx.shutdown();
    destroyScene(app);
    if (app.uiSpritesMem) dkMemBlockDestroy(app.uiSpritesMem);
    if (app.sdfFontMem) dkMemBlockDestroy(app.sdfFontMem);
    if (app.fallbackTexMem) dkMemBlockDestroy(app.fallbackTexMem);
    if (app.descMem) dkMemBlockDestroy(app.descMem);
    if (app.uboMem) dkMemBlockDestroy(app.uboMem);
    for (uint32_t i = 0; i < kFbNum; ++i) {
        if (app.instMem[i]) dkMemBlockDestroy(app.instMem[i]);
        if (app.uiVtxMem[i]) dkMemBlockDestroy(app.uiVtxMem[i]);
        if (app.dynCmd[i]) dkCmdBufDestroy(app.dynCmd[i]);
        if (app.dynCmdMem[i]) dkMemBlockDestroy(app.dynCmdMem[i]);
    }
    if (app.uploadCmd) dkCmdBufDestroy(app.uploadCmd);
    if (app.uploadCmdMem) dkMemBlockDestroy(app.uploadCmdMem);
    if (app.codeMem) dkMemBlockDestroy(app.codeMem);
    if (app.shadowMem) dkMemBlockDestroy(app.shadowMem);
    if (app.depthMem) dkMemBlockDestroy(app.depthMem);
    if (app.swapchain) dkSwapchainDestroy(app.swapchain);
    if (app.fbMem) dkMemBlockDestroy(app.fbMem);
    if (app.queue) dkQueueDestroy(app.queue);
    if (app.device) dkDeviceDestroy(app.device);
}

void readNav(u64 kDown, float ly, float lx, float dt, float& repeatTimer, int& dy, int& dx) {
    dy = 0; dx = 0;
    if (kDown & HidNpadButton_Up) dy = -1;
    else if (kDown & HidNpadButton_Down) dy = 1;
    if (kDown & HidNpadButton_Left) dx = -1;
    else if (kDown & HidNpadButton_Right) dx = 1;

    if (dy == 0 && dx == 0 && (std::fabs(ly) > 0.55f || std::fabs(lx) > 0.55f)) {
        repeatTimer -= dt;
        if (repeatTimer <= 0.0f) {
            if (std::fabs(ly) >= std::fabs(lx)) dy = (ly > 0.0f) ? -1 : 1;
            else dx = (lx > 0.0f) ? 1 : -1;
            repeatTimer = 0.22f;
        }
    } else if (std::fabs(ly) <= 0.35f && std::fabs(lx) <= 0.35f) {
        repeatTimer = 0.0f;
    }
}

void updateGameplay(App& app, float dt, u64 kDown, u64 kHeld, float lx, float ly, float rx, float ry) {
    auto& p = app.player;

    if (kDown & HidNpadButton_StickR) {
        p.flyMode = !p.flyMode;
        p.climbing = false;
        p.vel = {0.0f, 0.0f, 0.0f};
    }

    float sens = 1.9f * app.settings.sensitivity;
    float sx = app.settings.invertX ? -rx : rx;
    float sy = app.settings.invertY ? -ry : ry;
    p.yaw += sx * sens * dt;
    p.pitch = std::clamp(p.pitch + sy * sens * 0.85f * dt, -1.45f, 1.45f);

    float cp = std::cos(p.pitch), sp = std::sin(p.pitch);
    float cy = std::cos(p.yaw), syaw = std::sin(p.yaw);
    m3d::Vec3 camForward = m3d::normalize({syaw * cp, sp, cy * cp});
    m3d::Vec3 flatForward = m3d::normalize({syaw, 0.0f, cy});
    m3d::Vec3 flatRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, flatForward));

    p.nearKiosk = false;
    p.nearPassport = false;
    if (app.scene.kind == SceneKind::Airport) {
        if (app.wallFinishTimer > 0.0f) app.wallFinishTimer = std::max(0.0f, app.wallFinishTimer - dt);
        m3d::Vec3 eye = {p.feetPos.x, p.feetPos.y + 1.52f, p.feetPos.z};
        m3d::Vec3 toK = kAirportKioskPos - eye;
        if (m3d::dot(toK, toK) < 36.0f) {
            p.nearKiosk = true;
            if (kDown & HidNpadButton_A) {
                app.boardingAscent = std::clamp(p.currentAscent, -1, 7);
                app.overlay = Overlay::BoardingPass;
                app.audio.playSfx(audio::kSfxBoardingOpen, 0.9f);
                return;
            }
        }
        m3d::Vec3 toPass = kAirportPassportPos - eye;
        m3d::Vec3 toPhoto = kAirportPhotoboothPos - eye;
        if (m3d::dot(toPass, toPass) < 20.0f || m3d::dot(toPhoto, toPhoto) < 25.0f) {
            p.nearPassport = true;
            if (kDown & HidNpadButton_A) {
                app.overlayReturn = Overlay::None;
                app.overlay = Overlay::Passport;
                app.audio.playSfx(audio::kSfxBoardingOpen, 0.85f);
                return;
            }
        }
        // Airport Climbing Wall Timed Challenge (real level3 wall at (7.16, *, 68.28))
        float wx = p.feetPos.x - kAirportClimbWallPos.x;
        float wz = p.feetPos.z - kAirportClimbWallPos.z;
        bool nearWall = (wx * wx + wz * wz) < (9.5f * 9.5f);
        if (!app.wallTimerActive) {
            if (nearWall && p.climbing && p.feetPos.y >= 2.2f && p.feetPos.y < 5.5f) {
                app.wallTimerActive = true;
                app.wallTimerSec = 0.0f;
                app.audio.playSfx(audio::kSfxUiHover, 0.85f, 1.2f);
            }
        } else {
            app.wallTimerSec += dt;
            if (!nearWall || (p.grounded && p.feetPos.y < 2.0f && app.wallTimerSec > 0.8f)) {
                app.wallTimerActive = false;
            } else if (p.feetPos.y >= 6.8f) {
                float finish = app.wallTimerSec;
                app.wallTimerActive = false;
                bool isPb = (app.profile.bestWallSec <= 0.0f || finish < app.profile.bestWallSec);
                if (isPb) app.profile.bestWallSec = finish;
                bool gotBadge = false;
                if (finish < 20.0f && !(app.profile.badges & save::kBadgeWallClimber)) {
                    app.profile.badges |= save::kBadgeWallClimber;
                    gotBadge = true;
                }
                app.profile.save();
                char wbuf[96];
                std::snprintf(wbuf, sizeof(wbuf), "WALL CLEARED IN %.2fs!%s%s",
                              finish, isPb ? "  NEW PB!" : "", gotBadge ? "  [GYM RAT BADGE]" : "");
                app.wallFinishMsg = wbuf;
                app.wallFinishTimer = 4.5f;
                app.audio.playSfx(audio::kSfxSummitWin, 0.90f);
            }
        }
    } else {
        app.wallTimerActive = false;
    }

    const bool isLevel0 = (app.scene.kind == SceneKind::Level0);

    // Level_0 survival tick, hotbar, interactables, pass-out, & summit win!
    if (isLevel0) {
        bool passedOutNow = false;
        bool biomeChanged = app.survival.update(dt, p.feetPos, app.world, p.stamina, passedOutNow);
        if (biomeChanged) {
            syncSceneAudio(app);
            app.audio.playSfx(audio::kSfxBoardingOpen, 0.55f, 1.15f);
        }
        if (passedOutNow) {
            p.climbing = false;
            app.audio.playSfx(audio::kSfxNoStamina, 0.95f, 0.85f);
            app.prevPassOutActive = true;
        }
        if (app.prevPassOutActive && app.survival.passOutTimer <= 0.0f) {
            app.prevPassOutActive = false;
            p.feetPos = app.survival.checkpointPos;
            p.vel = {0.0f, 0.0f, 0.0f};
            p.climbing = false;
            app.survival.completePassOutRespawn(p.stamina);
            app.audio.playSfx(audio::kSfxHeal, 0.75f);
        }
        if (app.survival.summitReached && app.overlay == Overlay::None) {
            if (p.currentAscent >= app.settings.maxUnlockedAscent && app.settings.maxUnlockedAscent < 7) {
                app.settings.maxUnlockedAscent = std::min(7, p.currentAscent + 1);
                app.settings.save();
            }
            // Update Scout Profile stats & award earned PEAK badges
            app.profile.totalSummits++;
            app.profile.totalLuggage += app.survival.luggageOpened;
            app.profile.totalCampfires += app.survival.campfiresLit;
            if (app.profile.bestSummitSec <= 0.0f || app.survival.runElapsedSec < app.profile.bestSummitSec) {
                app.profile.bestSummitSec = app.survival.runElapsedSec;
            }
            app.profile.badges |= save::kBadgeFirstSummit;
            if (app.survival.fallInjuries == 0) app.profile.badges |= save::kBadgeNoFalls;
            if (app.survival.campfiresLit >= 3) app.profile.badges |= save::kBadgeCampChef;
            if (app.survival.luggageOpened >= 10) app.profile.badges |= save::kBadgeLootHoarder;
            if (p.currentAscent >= 1) app.profile.badges |= save::kBadgeAscentMaster;
            app.profile.save();
            save::deleteQuicksave();
            app.quicksaveInfo = save::QuicksaveSummary{};
            app.audio.playSfx(audio::kSfxSummitWin, 0.95f);
            app.overlay = Overlay::SummitVictory;
            return;
        }
        if (app.survival.passOutTimer > 0.0f) {
            return;
        }

        // Exact serialized PEAK hazards: SlipperyJellyfish (0.05 Poison + slip), Sea Urchins (0.10 Poison + knockback),
        // Thorns/Spikes (0.15 Injury), Volcanic Geysers (0.30 Hot + launch), Cold Rocks (0.01 Cold), Bounce Mushrooms!
        m3d::Vec3 hazPush{};
        auto hhit = app.survival.checkHazards(dt, p.feetPos, app.world, hazPush);
        if (hhit == game::SurvivalState::HazardHit::JellyfishSlip) {
            app.audio.playSfx(audio::kSfxHazardSting, 0.85f, 1.15f);
            p.climbing = false;
            p.grounded = false;
            // SlipperyJellyfish.cs: upward hip launch + forward foot slip
            p.vel.x = flatForward.x * 7.2f;
            p.vel.z = flatForward.z * 7.2f;
            p.vel.y = 6.5f;
        } else if (hhit == game::SurvivalState::HazardHit::UrchinSting ||
                   hhit == game::SurvivalState::HazardHit::PoisonSpore ||
                   hhit == game::SurvivalState::HazardHit::SpikeHurt) {
            app.audio.playSfx(audio::kSfxHazardSting, 0.92f);
            p.climbing = false;
            p.grounded = false;
            p.vel.x = hazPush.x * 5.2f;
            p.vel.z = hazPush.z * 5.2f;
            p.vel.y = std::max(p.vel.y, 4.6f);
        } else if (hhit == game::SurvivalState::HazardHit::GeyserLaunch) {
            app.audio.playSfx(audio::kSfxCampfireIgnite, 0.65f, 1.35f);
            app.audio.playSfx(audio::kSfxJump, 0.85f, 0.72f);
            p.climbing = false;
            p.grounded = false;
            p.vel.y = 16.5f;
        } else if (hhit == game::SurvivalState::HazardHit::BounceMushroom) {
            app.audio.playSfx(audio::kSfxJump, 0.92f, 1.28f);
            p.climbing = false;
            p.grounded = false;
            p.vel.y = 17.5f;
            p.stamina = std::min(app.survival.maxStamina(), p.stamina + 0.10f);
        }

        // Subtle periodic campfire crackle when standing beside a lit campfire
        if (app.survival.nearLitCampfire) {
            app.fireCrackleTimer -= dt;
            if (app.fireCrackleTimer <= 0.0f) {
                app.fireCrackleTimer = 1.65f;
                app.audio.playSfx(audio::kSfxFireCrackle, 0.36f, 0.92f + 0.16f * std::sin(app.stateTime));
            }
        } else {
            app.fireCrackleTimer = 0.25f;
        }

        // Hotbar cycling (D-Pad Left/Right), Backpack (D-Pad Down), Use (Y), Drop (X)
        if (kDown & HidNpadButton_Left) {
            app.survival.activeSlot = (app.survival.activeSlot + 2) % 3;
            app.audio.playSfx(audio::kSfxItemEquip, 0.65f, 0.95f);
        } else if (kDown & HidNpadButton_Right) {
            app.survival.activeSlot = (app.survival.activeSlot + 1) % 3;
            app.audio.playSfx(audio::kSfxItemEquip, 0.65f, 1.05f);
        } else if ((kDown & HidNpadButton_Down) && app.survival.hasBackpack) {
            app.backpackCursor = 0;
            app.overlay = Overlay::Backpack;
            app.audio.playSfx(audio::kSfxLuggageOpen, 0.60f, 1.15f);
            return;
        }
        if (kDown & HidNpadButton_X) {
            m3d::Vec3 dropPos = {p.feetPos.x + flatForward.x * 1.1f, p.feetPos.y + 0.30f, p.feetPos.z + flatForward.z * 1.1f};
            if (app.survival.dropActiveItem(dropPos) != game::ItemId::None) {
                app.audio.playSfx(audio::kSfxUiHover, 0.7f, 0.85f);
            }
        }
        if (app.itemUseAnim > 0.0f) app.itemUseAnim = std::max(0.0f, app.itemUseAnim - dt * 3.2f);
        if (kDown & HidNpadButton_Y) {
            auto ur = app.survival.useActiveItem(p.climbing, p.feetPos, flatForward, p.climbNormal, p.stamina);
            if (ur != game::SurvivalState::UseResult::None) app.itemUseAnim = 1.0f;
            switch (ur) {
                case game::SurvivalState::UseResult::AteFood:
                    app.audio.playSfx(audio::kSfxEat, 0.85f);
                    app.audio.playSfx(audio::kSfxEatGood, 0.65f);
                    break;
                case game::SurvivalState::UseResult::DrankEnergy:
                    app.audio.playSfx(audio::kSfxDrink, 0.90f);
                    break;
                case game::SurvivalState::UseResult::HealedInjury:
                    app.audio.playSfx(audio::kSfxHeal, 0.90f);
                    break;
                case game::SurvivalState::UseResult::PlacedPiton:
                    app.audio.playSfx(audio::kSfxPiton, 0.90f);
                    break;
                case game::SurvivalState::UseResult::DeployedRope:
                    app.audio.playSfx(audio::kSfxClimbGrab, 0.90f, 0.90f);
                    break;
                case game::SurvivalState::UseResult::ToggledLantern:
                    app.audio.playSfx(audio::kSfxUiClick, 0.75f);
                    break;
                case game::SurvivalState::UseResult::FiredFlare:
                    app.audio.playSfx(audio::kSfxFlareOn, 0.95f);
                    break;
                case game::SurvivalState::UseResult::SummitFlareWin:
                    app.audio.playSfx(audio::kSfxFlareOn, 0.95f);
                    app.audio.playSfx(audio::kSfxSummitWin, 0.95f);
                    if (p.currentAscent >= app.settings.maxUnlockedAscent && app.settings.maxUnlockedAscent < 7) {
                        app.settings.maxUnlockedAscent = std::min(7, p.currentAscent + 1);
                        app.settings.save();
                    }
                    app.overlay = Overlay::SummitVictory;
                    return;
                default: break;
            }
        }

        // Smoothly animate any opening 3D suitcase lids
        for (auto& lug : app.world.luggage) {
            if (lug.opened && lug.openAnim < 1.0f) {
                lug.openAnim = std::min(1.0f, lug.openAnim + dt / 0.42f);
                applyLuggageLidPose(app, lug);
            }
        }
        // Aimed 3D item picker (crosshair ray onto items resting inside open suitcases or on ground)
        m3d::Vec3 eyePos = {p.feetPos.x, p.feetPos.y + (p.crouching ? 1.05f : 1.52f), p.feetPos.z};
        app.survival.nearDroppedIdx = app.survival.pickAimedItem(eyePos, camForward);

        // Context interact [A]: Aimed 3D Item / Campfire / Open Luggage / Placed Piton / Summit
        if (kDown & HidNpadButton_A) {
            if (app.survival.nearDroppedIdx >= 0 && static_cast<size_t>(app.survival.nearDroppedIdx) < app.survival.droppedItems.size()) {
                app.survival.takeOrSwapDroppedItem(app.survival.nearDroppedIdx);
                app.survival.nearDroppedIdx = -1;
                app.audio.playSfx(audio::kSfxItemEquip, 0.85f);
                return;
            } else if (app.survival.nearCampfireIdx >= 0) {
                auto& cf = app.world.campfires[app.survival.nearCampfireIdx];
                if (!cf.lit) {
                    cf.lit = true;
                    app.survival.campfiresLit++;
                    app.survival.checkpointPos = {cf.pos.x, cf.pos.y + 1.2f, cf.pos.z};
                    app.survival.injury = std::max(0.0f, app.survival.injury - 0.20f);
                    app.survival.cold = 0.0f;
                    app.survival.extraStamina = std::clamp(app.survival.extraStamina + 0.25f, 0.0f, 1.0f);
                    p.stamina = app.survival.maxStamina();
                    app.survival.showToast("CAMPFIRE LIT! CHECKPOINT SAVED (+MORALE)", 3.0f);
                    app.audio.playSfx(audio::kSfxCampfireIgnite, 0.95f);
                } else if (app.survival.slots[app.survival.activeSlot] == game::ItemId::Marshmallow) {
                    app.survival.slots[app.survival.activeSlot] = game::ItemId::CookedMarshmallow;
                    app.survival.showToast("ROASTED MARSHMALLOW!", 2.2f);
                    app.audio.playSfx(audio::kSfxCampfireIgnite, 0.7f, 1.25f);
                } else {
                    app.survival.cold = 0.0f;
                    app.survival.showToast("WARMING BY THE CAMPFIRE", 1.8f);
                    app.audio.playSfx(audio::kSfxHeal, 0.55f);
                }
                return;
            } else if (app.survival.nearLuggageIdx >= 0) {
                auto& lug = app.world.luggage[app.survival.nearLuggageIdx];
                if (!lug.opened) {
                    app.survival.openLuggageAndSpawn(lug);
                    applyLuggageLidPose(app, lug);
                    app.audio.playSfx(audio::kSfxLuggageOpen, 0.90f);
                }
                return;
            } else if (app.survival.nearPitonIdx >= 0 && p.climbing) {
                app.survival.pitonRestTimer = 4.0f;
                p.stamina = app.survival.maxStamina();
                app.survival.showToast("RESTING ON PITON...", 2.0f);
                app.audio.playSfx(audio::kSfxPiton, 0.75f);
                return;
            } else if (app.survival.nearSummit) {
                app.survival.summitReached = true;
                if (p.currentAscent >= app.settings.maxUnlockedAscent && app.settings.maxUnlockedAscent < 7) {
                    app.settings.maxUnlockedAscent = std::min(7, p.currentAscent + 1);
                    app.settings.save();
                }
                app.audio.playSfx(audio::kSfxFlareOn, 0.95f);
                app.audio.playSfx(audio::kSfxSummitWin, 0.95f);
                app.overlay = Overlay::SummitVictory;
                return;
            }
        }
    }

    if (p.flyMode) {
        float speed = (kHeld & (HidNpadButton_L | HidNpadButton_R)) ? 65.0f : 20.0f;
        p.feetPos = p.feetPos + camForward * (ly * speed * dt) + flatRight * (lx * speed * dt);
        if (kHeld & HidNpadButton_ZR) p.feetPos.y += speed * dt;
        if (kHeld & HidNpadButton_ZL) p.feetPos.y -= speed * dt;
        return;
    }

    constexpr float kRadius = 0.42f;
    constexpr float kHeight = 1.75f;
    const bool climbHeld = (kHeld & (HidNpadButton_ZR | HidNpadButton_R)) != 0;
    const bool sprintHeld = (kHeld & (HidNpadButton_L | HidNpadButton_StickL)) != 0;
    p.crouching = (!p.climbing && (kHeld & HidNpadButton_ZL) != 0);
    const bool hasInteract = p.nearKiosk || (isLevel0 && (app.survival.nearDroppedIdx >= 0 || app.survival.nearCampfireIdx >= 0 || app.survival.nearLuggageIdx >= 0 || app.survival.nearSummit));
    const bool jumpPressed = (kDown & HidNpadButton_B) || (!hasInteract && (kDown & HidNpadButton_A));
    const float maxStam = isLevel0 ? app.survival.maxStamina() : 1.0f;
    const float speedBoost = (isLevel0 && app.survival.energyBoostTimer > 0.0f) ? 1.28f : 1.0f;
    p.sinceClimbJump += dt;

    if (!p.climbing && (p.stamina + (isLevel0 ? app.survival.extraStamina : 0.0f)) > 0.04f) {
        bool wantClimb = climbHeld || (app.settings.jumpToClimb && jumpPressed && !p.grounded && p.sinceGrounded > 0.1f);
        if (wantClimb) {
            if (isLevel0 && app.survival.onRope) {
                // Grabbing a deployed climbable rope works even in mid-air / sheer overhangs!
                p.climbing = true;
                p.climbNormal = flatForward * -1.0f;
                p.vel = {0.0f, 0.0f, 0.0f};
                p.outOfStamTimer = 0.0f;
                app.noStaminaPlayed = false;
                app.audio.playSfx(audio::kSfxClimbGrab, 0.80f, 1.1f);
            } else {
                m3d::Vec3 chest = {p.feetPos.x, p.feetPos.y + 1.1f, p.feetPos.z};
                auto hit = app.scene.collider.raycast(chest, flatForward, 1.55f);
                if (!hit.hit) hit = app.scene.collider.raycast(chest, camForward, 1.55f);
                if (hit.hit && std::fabs(hit.normal.y) < 0.72f) {
                    p.climbing = true;
                    p.climbNormal = hit.normal;
                    p.vel = {0.0f, 0.0f, 0.0f};
                    p.outOfStamTimer = 0.0f;
                    app.noStaminaPlayed = false;
                    app.audio.playSfx(audio::kSfxClimbGrab, 0.75f);
                }
            }
        }
    }

    if (p.climbing) {
        const bool climbingRope = (isLevel0 && app.survival.onRope);
        if (!climbingRope) {
            m3d::Vec3 chest = {p.feetPos.x, p.feetPos.y + 1.1f, p.feetPos.z};
            m3d::Vec3 intoWall = p.climbNormal * -1.0f;
            auto hit = app.scene.collider.raycast(chest, intoWall, 1.4f);
            if (!hit.hit) {
                auto ledge = app.scene.collider.raycast({chest.x, chest.y + 0.5f, chest.z}, intoWall, 1.4f);
                if (!ledge.hit) {
                    // Smooth ledge mantle vault onto top of cliff
                    p.climbing = false;
                    p.vel = {intoWall.x * 4.0f, 6.2f, intoWall.z * 4.0f};
                    app.audio.playSfx(audio::kSfxJump, 0.65f, 1.15f);
                }
            } else {
                p.climbNormal = hit.normal;
                m3d::Vec3 desired = hit.point + p.climbNormal * 0.52f;
                p.feetPos.x += (desired.x - chest.x) * std::min(1.0f, dt * 10.0f);
                p.feetPos.z += (desired.z - chest.z) * std::min(1.0f, dt * 10.0f);
            }
        }

        if (p.climbing) {
            const bool anchored = isLevel0 && app.survival.pitonRestTimer > 0.0f;
            m3d::Vec3 wallRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, p.climbNormal));
            m3d::Vec3 wallUp = climbingRope ? m3d::Vec3{0.0f, 1.0f, 0.0f} : m3d::normalize(m3d::cross(p.climbNormal, wallRight));
            float inMag = std::min(1.0f, std::sqrt(lx * lx + ly * ly));
            if (!anchored) {
                float climbSpeed = (climbingRope ? 4.4f : 3.2f) * speedBoost;
                p.feetPos = p.feetPos + (wallUp * ly + wallRight * (-lx)) * (climbSpeed * dt);
                p.walkBobPhase += inMag * dt * 7.5f;
                float angleDeg = std::acos(std::clamp(p.climbNormal.y, -1.0f, 1.0f)) * 57.29578f;
                float angleT = std::clamp((angleDeg - 40.0f) / 20.0f, 0.0f, 1.0f);
                float drain = std::clamp(0.18f * inMag, 0.022f, 0.18f) * (0.25f + 0.75f * angleT);
                if (climbingRope) drain *= 0.33f; // Deployed ropes drain 3x less stamina!
                if (isLevel0) app.survival.consumeStamina(p.stamina, drain * dt);
                else p.stamina = std::max(0.0f, p.stamina - drain * dt);
            }

            float availStam = p.stamina + (isLevel0 ? app.survival.extraStamina : 0.0f);
            if (!anchored && (kDown & HidNpadButton_L) && p.sinceClimbJump > 0.7f && availStam > 0.15f && ly > 0.1f) {
                if (isLevel0) app.survival.consumeStamina(p.stamina, 0.16f);
                else p.stamina = std::max(0.0f, p.stamina - 0.16f);
                p.sinceClimbJump = 0.0f;
                p.feetPos = p.feetPos + wallUp * 1.4f;
                app.audio.playSfx(audio::kSfxClimbLunge, 0.85f);
            }
            if (!anchored && availStam <= 0.001f) {
                if (!app.noStaminaPlayed) {
                    app.noStaminaPlayed = true;
                    app.audio.playSfx(audio::kSfxNoStamina, 0.80f);
                }
                p.outOfStamTimer += dt;
                p.feetPos.y -= 1.2f * dt;
                if (p.outOfStamTimer > 0.65f) {
                    p.climbing = false;
                    p.vel = p.climbNormal * 2.0f;
                }
            }
            if (!anchored && !climbHeld && !app.settings.jumpToClimb) p.climbing = false;
            else if (kDown & HidNpadButton_B) {
                p.climbing = false;
                if (isLevel0) app.survival.pitonRestTimer = 0.0f;
                p.vel = p.climbNormal * 4.2f + m3d::Vec3{0.0f, 7.2f, 0.0f};
                app.audio.playSfx(audio::kSfxJump, 0.75f);
            }
        }
    } else {
        float inMag = std::min(1.0f, std::sqrt(lx * lx + ly * ly));
        float availStam = p.stamina + (isLevel0 ? app.survival.extraStamina : 0.0f);
        bool sprinting = sprintHeld && !p.crouching && inMag > 0.15f && availStam > 0.02f;
        float speed = (p.crouching ? 3.2f : (sprinting ? 9.6f : 6.0f)) * speedBoost;
        if (sprinting) {
            if (isLevel0) app.survival.consumeStamina(p.stamina, 0.065f * dt);
            else p.stamina = std::max(0.0f, p.stamina - 0.065f * dt);
        } else if (p.grounded) {
            p.stamina = std::min(maxStam, p.stamina + 0.32f * dt);
        }

        m3d::Vec3 wish = (flatForward * ly + flatRight * lx) * speed;
        float accel = p.grounded ? 14.0f : 4.5f;
        p.vel.x += (wish.x - p.vel.x) * std::min(1.0f, accel * dt);
        p.vel.z += (wish.z - p.vel.z) * std::min(1.0f, accel * dt);

        // Coyote-time jump grace (0.14s) for responsive PEAK platforming
        bool canJump = p.grounded || p.sinceGrounded < 0.14f;
        if (jumpPressed && canJump && p.vel.y <= 1.0f) {
            p.vel.y = 8.4f;
            p.grounded = false;
            p.sinceGrounded = 0.2f;
            app.audio.playSfx(audio::kSfxJump, 0.72f);
            if (sprinting) {
                if (isLevel0) app.survival.consumeStamina(p.stamina, 0.05f);
                else p.stamina = std::max(0.0f, p.stamina - 0.05f);
            }
        }

        p.vel.y = std::max(-26.0f, p.vel.y - 22.0f * dt);
        p.feetPos = p.feetPos + p.vel * dt;

        // Grounded footstep rhythm SFX + smooth view bob
        if (p.grounded && inMag > 0.2f) {
            float horizSpeed = std::sqrt(p.vel.x * p.vel.x + p.vel.z * p.vel.z);
            p.walkBobPhase += horizSpeed * dt * 1.45f;
            app.survival.stepAccum += horizSpeed * dt;
            if (app.survival.stepAccum >= 2.35f) {
                app.survival.stepAccum = 0.0f;
                static int stepToggle = 0;
                stepToggle ^= 1;
                float pitch = 0.94f + stepToggle * 0.12f;
                if (app.scene.kind == SceneKind::Airport) {
                    app.audio.playSfx(audio::kSfxStepFloor, 0.48f, pitch);
                } else if (app.survival.currentBiome == 1) {
                    app.audio.playSfx(audio::kSfxStepGrass, 0.52f, pitch);
                } else if (p.feetPos.y < 35.0f) {
                    app.audio.playSfx(stepToggle ? audio::kSfxStepSand1 : audio::kSfxStepSand2, 0.55f, pitch);
                } else {
                    app.audio.playSfx(stepToggle ? audio::kSfxStepStone1 : audio::kSfxStepStone2, 0.45f, pitch);
                }
            }
        }
    }

    if (!p.grounded && !p.climbing) {
        app.preLandVelY = std::min(app.preLandVelY, p.vel.y);
    }

    auto res = app.scene.collider.resolvePlayer(p.feetPos, kRadius, kHeight);
    p.feetPos = res.pos;
    if (!p.climbing) {
        if (res.grounded) {
            if (!app.wasGrounded && isLevel0) {
                float dmg = app.survival.applyFallDamage(p.sinceGrounded, -app.preLandVelY);
                if (dmg > 0.0f) {
                    app.audio.playSfx(audio::kSfxFallHurt, 0.90f);
                } else if (p.sinceGrounded > 0.45f) {
                    app.audio.playSfx(audio::kSfxStepStone1, 0.55f, 0.85f);
                }
            }
            p.grounded = true;
            app.wasGrounded = true;
            p.sinceGrounded = 0.0f;
            app.preLandVelY = 0.0f;
            if (p.vel.y < 0.0f) p.vel.y = 0.0f;
        } else {
            p.grounded = false;
            app.wasGrounded = false;
            p.sinceGrounded += dt;
        }
    } else {
        app.wasGrounded = true;
        p.sinceGrounded = 0.0f;
        app.preLandVelY = 0.0f;
    }

    if (p.feetPos.y < app.scene.sceneMinY - 25.0f) {
        if (isLevel0 && app.survival.hasCheckpoint) {
            p.feetPos = app.survival.checkpointPos;
            p.vel = {0.0f, 0.0f, 0.0f};
        } else {
            setupPlayerForScene(app, app.scene.kind);
        }
    }

    // Real Shore ocean water buoyancy & wading/swimming (now that kMatFlagWater is non-solid!)
    app.inWater = false;
    if (isLevel0 && !p.flyMode && p.feetPos.y < -0.95f) {
        app.inWater = true;
        constexpr float kWaterLevel = -1.25f;
        if (p.feetPos.y < kWaterLevel) {
            p.feetPos.y += (kWaterLevel - p.feetPos.y) * std::min(1.0f, dt * 6.0f);
            if (p.vel.y < 0.0f) p.vel.y *= 0.5f;
        }
        p.vel.x *= std::max(0.0f, 1.0f - dt * 3.2f);
        p.vel.z *= std::max(0.0f, 1.0f - dt * 3.2f);
        // Gentle cold chill when swimming in ocean water
        app.survival.cold = std::clamp(app.survival.cold + 0.008f * dt, 0.0f, 1.0f);
        if (kDown & HidNpadButton_B) {
            p.vel.y = 6.2f; // Splash hop out of water onto shore rocks
            app.audio.playSfx(audio::kSfxJump, 0.65f, 0.88f);
        }
    }
}

void drawBlurPanel(App& app, float x, float y, float w, float h, float r, float g, float b, float a) {
    float o[2] = {x, y}, ax[2] = {w, 0}, ay[2] = {0, h};
    if (app.spriteIdxBlur >= 0) {
        // Use Scouts/UI mode 2.0 for razor-sharp SDF pill corners (never fuzzy!)
        app.ui.drawSpriteSliced(app.spriteIdxBlur, o, ax, ay, 3.0f, 2.0f, r, g, b, a);
    } else {
        app.ui.drawRect(x, y, w, h, r, g, b, a);
    }
}

void buildUI(App& app) {
    auto& u = app.ui;
    u.begin();

    ui::UiPageRenderState st{};
    st.versionStr = "v3.2.0";
    st.devMsgStr = "PEAK-NX Switch Offline! Walk to the Gate Kiosk in the Airport to board!";
    st.bpPlayerName = app.playerName.c_str();
    st.staminaFrac = app.player.stamina;

    if (app.state == AppState::Pretitle) {
        float t = app.stateTime;
        // Exact level0 Pretitle Canvas sequence: MadeWithUnity -> Landfall+Aggro -> LandCrab
        if (t < 2.6f) {
            st.preAlphaUnity = std::min(1.0f, t / 0.5f) * std::min(1.0f, (2.6f - t) / 0.5f);
        } else if (t < 5.2f) {
            float lt = t - 2.6f;
            float a = std::min(1.0f, lt / 0.5f) * std::min(1.0f, (2.6f - lt) / 0.5f);
            st.preAlphaLandfall = a;
            st.preAlphaAggro = a;
        } else {
            float ct = t - 5.2f;
            float a = std::min(1.0f, ct / 0.5f) * std::min(1.0f, (2.8f - ct) / 0.6f);
            st.preAlphaCombined = a;
            st.preAlphaStar = a * 0.25f;
        }
        u.renderUnityPage(pkui::kPagePretitle, st);
        return;
    }

    if (app.state == AppState::Loading) {
        u.drawRect(0, 0, 1280, 720, 0.05f, 0.06f, 0.08f, 1.0f);
        u.drawTextSimple(0, 310, 1280, 48, 36.0f, 2, app.loadingTitle.c_str(), 0.87f, 0.86f, 0.76f, 1.0f);
        u.drawTextSimple(0, 366, 1280, 32, 22.0f, 2, app.loadingSubtitle.c_str(), 0.76f, 0.80f, 0.84f, 0.9f);
        return;
    }

    if (app.state == AppState::FirstTimeSetup) {
        // Real Unity FirstTimeSetupPage from level1!
        st.selectedGroup = pkui::kGroupSetupContinue;
        u.renderUnityPage(pkui::kPageFirstTimeSetup, st);
        // Offline Switch notice inside the microphone dropdown area
        drawBlurPanel(app, 430, 382, 420, 46, 0.36f, 0.27f, 0.25f, 0.16f);
        u.drawTextSimple(430, 386, 420, 38, 22.0f, 2, "OFFLINE SOLO MODE (NO MIC)", 0.36f, 0.27f, 0.25f, 1.0f);
        return;
    }

    if (app.state == AppState::Title) {
        std::time_t now = std::time(nullptr);
        int rem = (86400 - static_cast<int>(now % 86400)) % 86400;
        char tbuf[32];
        std::snprintf(tbuf, sizeof(tbuf), "%dh %dm %ds", rem / 3600, (rem % 3600) / 60, rem % 60);
        st.timerStr = tbuf;
        static const uint32_t kCursorToGroup[7] = {
            pkui::kGroupTitleHost, pkui::kGroupTitleJoin, pkui::kGroupTitleSolo,
            pkui::kGroupTitleSettings, pkui::kGroupTitleCredits, pkui::kGroupTitleDiscord,
            pkui::kGroupTitleQuit
        };
        st.selectedGroup = (app.overlay == Overlay::None) ? kCursorToGroup[app.titleCursor] : 0;
        st.disabledGroupMask = (1u << pkui::kGroupTitleHost) | (1u << pkui::kGroupTitleJoin);
        // Render PEAK's real Unity MainPage (51 real nodes: Logo, tilted UI_Blur_Arrow signs, NextLevelUI, DevMessage, studio logos)
        u.renderUnityPage(pkui::kPageTitleMain, st);
        // If a saved climb exists on SD card, offer instant 1-button Continue!
        if (app.overlay == Overlay::None && app.quicksaveInfo.exists) {
            static const char* kBioNames[5] = {"SHORE", "TROPICS", "ALPINE", "CALDERA", "THE PEAK"};
            int bi = std::clamp(app.quicksaveInfo.biomeIdx, 0, 4);
            char qbuf[112];
            std::snprintf(qbuf, sizeof(qbuf), "[Y] CONTINUE CLIMB  (LEVEL_%d | %s | %.0fm)",
                          app.quicksaveInfo.islandIdx, kBioNames[bi], app.quicksaveInfo.altitude);
            drawBlurPanel(app, 36, 650, 560, 42, 0.16f, 0.44f, 0.28f, 0.92f);
            u.drawOutlineByTag(pkui::kTagIconOutline, 34, 648, 564, 46, 4.0f, 0.95f, 0.94f, 0.80f, 0.94f);
            u.drawTextSimple(44, 654, 544, 34, 19.0f, 2, qbuf, 0.98f, 0.96f, 0.86f, 1.0f);
        }
    } else if (app.state == AppState::Playing) {
        const bool isLevel0 = (app.scene.kind == SceneKind::Level0);

        // Status screen-edge tints (Cold frost, Poison haze, Caldera heat, Ocean underwater, Hurt flash, Pass-out)
        if (isLevel0) {
            auto drawEdgeTint = [&](float r, float g, float b, float a) {
                if (a <= 0.01f) return;
                u.drawRect(0, 0, 1280, 38, r, g, b, a);
                u.drawRect(0, 682, 1280, 38, r, g, b, a);
                u.drawRect(0, 38, 46, 644, r, g, b, a * 0.85f);
                u.drawRect(1234, 38, 46, 644, r, g, b, a * 0.85f);
            };
            if (app.inWater) u.drawRect(0, 0, 1280, 720, 0.12f, 0.44f, 0.56f, 0.22f);
            if (app.survival.cold > 0.12f) drawEdgeTint(0.55f, 0.85f, 1.00f, std::min(0.42f, (app.survival.cold - 0.12f) * 0.65f));
            if (app.survival.poison > 0.08f) drawEdgeTint(0.52f, 0.18f, 0.78f, std::min(0.38f, (app.survival.poison - 0.08f) * 0.60f));
            if (app.survival.heat > 0.12f) drawEdgeTint(0.98f, 0.36f, 0.10f, std::min(0.36f, (app.survival.heat - 0.12f) * 0.55f));
        }
        if (isLevel0 && app.survival.hurtFlashTimer > 0.0f) {
            float ha = std::min(1.0f, app.survival.hurtFlashTimer / 0.45f) * 0.34f;
            u.drawRect(0, 0, 1280, 720, 0.85f, 0.12f, 0.10f, ha);
        }
        if (isLevel0 && app.survival.passOutTimer > 0.0f) {
            float pa = std::clamp(1.0f - std::fabs(app.survival.passOutTimer - 1.3f) / 1.3f, 0.0f, 1.0f);
            u.drawRect(0, 0, 1280, 720, 0.02f, 0.02f, 0.04f, pa * 0.92f);
        }

        // Reticle (expands & warms when aiming near an interactable)
        if (app.overlay == Overlay::None) {
            bool nearAct = app.player.nearKiosk || app.player.nearPassport || (isLevel0 && (app.survival.nearDroppedIdx >= 0 || app.survival.nearLuggageIdx >= 0 || app.survival.nearCampfireIdx >= 0 || app.survival.nearSummit));
            float sz = nearAct ? 8.0f : 4.0f;
            u.drawRect(640 - sz * 0.5f, 360 - sz * 0.5f, sz, sz, 1.0f, nearAct ? 0.92f : 1.0f, nearAct ? 0.42f : 1.0f, 0.88f);
        }

        // Context interact prompt (Gate Kiosk / Passport / Dropped Item / Campfire / Luggage / Piton / Summit)
        if (app.overlay == Overlay::None) {
            char dynPrompt[80] = {};
            const char* prompt = nullptr;
            if (app.player.nearKiosk) {
                prompt = "[A] GATE KIOSK - BOARD FLIGHT";
            } else if (app.player.nearPassport) {
                prompt = "[A] SCOUT PASSPORT & BADGES";
            } else if (isLevel0 && app.survival.nearDroppedIdx >= 0 && static_cast<size_t>(app.survival.nearDroppedIdx) < app.survival.droppedItems.size()) {
                const char* iname = game::getItemDef(app.survival.droppedItems[app.survival.nearDroppedIdx].id).name;
                if (app.survival.hasSpaceForItem()) {
                    std::snprintf(dynPrompt, sizeof(dynPrompt), "[A] PICK UP %s", iname);
                } else {
                    std::snprintf(dynPrompt, sizeof(dynPrompt), "[A] SWAP FOR %s", iname);
                }
                prompt = dynPrompt;
            } else if (isLevel0 && app.survival.nearCampfireIdx >= 0) {
                const auto& cf = app.world.campfires[app.survival.nearCampfireIdx];
                if (!cf.lit) prompt = "[A] LIGHT CAMPFIRE (CHECKPOINT)";
                else if (app.survival.slots[app.survival.activeSlot] == game::ItemId::Marshmallow) prompt = "[A] ROAST MARSHMALLOW";
                else prompt = "[A] WARM UP BY CAMPFIRE";
            } else if (isLevel0 && app.survival.nearLuggageIdx >= 0) {
                static const char* kLugNames[4] = {
                    "[A] OPEN SMALL LUGGAGE",
                    "[A] OPEN BIG LUGGAGE",
                    "[A] OPEN ANCIENT LUGGAGE",
                    "[A] OPEN MEDICAL LUGGAGE",
                };
                uint32_t lk = app.world.luggage[app.survival.nearLuggageIdx].kind;
                prompt = kLugNames[lk < 4 ? lk : 0];
            } else if (isLevel0 && app.survival.nearPitonIdx >= 0 && app.player.climbing) {
                prompt = "[A] REST ON PITON";
            } else if (isLevel0 && app.survival.nearSummit) {
                prompt = "[A] SIGNAL RESCUE - CLAIM PEAK!";
            }
            if (prompt) {
                drawBlurPanel(app, 425, 514, 430, 46, 0.80f, 0.66f, 0.50f, 0.96f);
                u.drawTextSimple(425, 518, 430, 38, 22.0f, 2, prompt, 0.30f, 0.22f, 0.18f, 1.0f);
            } else if (app.scene.kind == SceneKind::Airport) {
                m3d::Vec3 d = kAirportKioskPos - app.player.feetPos;
                char kbuf[48];
                std::snprintf(kbuf, sizeof(kbuf), "GATE KIOSK: %.0fm", std::sqrt(d.x * d.x + d.z * d.z));
                drawBlurPanel(app, 20, 18, 195, 36, 0.12f, 0.14f, 0.18f, 0.72f);
                u.drawTextSimple(20, 21, 195, 30, 18.0f, 2, kbuf, 0.96f, 0.90f, 0.58f, 1.0f);
                if (app.wallTimerActive) {
                    char wbuf[48];
                    std::snprintf(wbuf, sizeof(wbuf), "CLIMBING WALL: %.2fs", app.wallTimerSec);
                    drawBlurPanel(app, 490, 18, 300, 38, 0.14f, 0.36f, 0.22f, 0.88f);
                    u.drawTextSimple(490, 22, 300, 30, 20.0f, 2, wbuf, 0.98f, 0.96f, 0.78f, 1.0f);
                } else if (app.wallFinishTimer > 0.0f && !app.wallFinishMsg.empty()) {
                    float wa = std::min(1.0f, app.wallFinishTimer / 0.5f);
                    drawBlurPanel(app, 330, 68, 620, 42, 0.16f, 0.42f, 0.28f, 0.92f * wa);
                    u.drawTextSimple(330, 72, 620, 34, 21.0f, 2, app.wallFinishMsg.c_str(), 0.98f, 0.95f, 0.72f, wa);
                }
            }

            // Toast notification banner
            if (isLevel0 && app.survival.toastTimer > 0.0f && !app.survival.toastText.empty()) {
                float ta = std::min(1.0f, app.survival.toastTimer / 0.45f);
                drawBlurPanel(app, 360, 460, 560, 38, 0.10f, 0.12f, 0.16f, 0.82f * ta);
                u.drawTextSimple(360, 464, 560, 30, 19.0f, 2, app.survival.toastText.c_str(), 0.98f, 0.95f, 0.82f, ta);
            }

            // PEAK Biome Entry Banner (top-center)
            if (isLevel0 && app.survival.biomeBannerTimer > 0.0f && !app.survival.biomeBanner.empty()) {
                float ba = std::min(1.0f, app.survival.biomeBannerTimer / 0.6f);
                u.drawTextSimple(0, 82, 1280, 52, 42.0f, 2, app.survival.biomeBanner.c_str(), 0.96f, 0.95f, 0.86f, ba);
            }

            // Top-right Biome / Altitude / Peak Distance / Clock compass pill in Level_0
            if (isLevel0) {
                const char* bname = (app.survival.currentBiome >= 0 && app.survival.currentBiome < static_cast<int>(app.world.biomes.size()))
                    ? app.world.biomes[app.survival.currentBiome].name : "SHORE";
                m3d::Vec3 tp = app.world.peakPos - app.player.feetPos;
                float peakDist = std::sqrt(tp.x * tp.x + tp.y * tp.y + tp.z * tp.z);
                int hr = static_cast<int>(app.survival.timeOfDay) % 24;
                int mn = static_cast<int>((app.survival.timeOfDay - std::floor(app.survival.timeOfDay)) * 60.0f);
                char cbuf[96];
                std::snprintf(cbuf, sizeof(cbuf), "%s  |  ALT %.0fm  |  PEAK %.0fm  |  %02d:%02d",
                              bname, app.player.feetPos.y, peakDist, hr, mn);
                drawBlurPanel(app, 820, 18, 440, 34, 0.10f, 0.12f, 0.15f, 0.62f);
                u.drawTextSimple(820, 21, 440, 28, 16.0f, 2, cbuf, 0.94f, 0.93f, 0.85f, 0.96f);
            }
        }

        // ---------- Real PEAK Stamina + Afflictions Bar (hardware stencil-clipped capsule matching StaminaBar.cs!) ----------
        if (app.overlay == Overlay::None) {
            float bx = 38.0f, by = 648.0f, bw = 400.0f, bh = 28.0f;
            float baseStam = std::clamp(app.player.stamina, 0.0f, 1.0f);
            float maxStam = isLevel0 ? std::clamp(app.survival.maxStamina(), 0.0f, 1.0f) : 1.0f;
            bool outPulse = (baseStam <= 0.01f) && (std::sin(app.stateTime * 10.0f) > 0.0f);

            // 1. Stamp inner rounded pill into hardware stencil (ref=1) using Scouts/UI SDF mask
            u.curStencilMode = 1;
            drawBlurPanel(app, bx, by, bw, bh,
                          outPulse ? 0.45f : 0.09f, outPulse ? 0.12f : 0.10f, outPulse ? 0.12f : 0.12f, 0.72f);

            // 2. Draw crisp flush inner bars clipped strictly to the rounded capsule (zero 9-slice warping/gaps!)
            u.curStencilMode = 2;
            float maxW = bw * maxStam;
            if (maxW > 1.0f) {
                // Dark green-gray track showing current available max stamina cap
                u.drawRect(bx, by, maxW, bh, 0.14f, 0.22f, 0.15f, 0.72f);
            }
            float fillW = bw * std::min(baseStam, maxStam);
            if (fillW > 1.0f) {
                // PEAK lime-green stamina bar with subtle glossy top highlight
                u.drawRect(bx, by, fillW, bh, 0.32f, 0.88f, 0.22f, 0.98f);
                u.drawRect(bx, by, fillW, 5.0f, 0.56f, 0.96f, 0.42f, 0.40f);
            }

            // Right-aligned flush Affliction segments (stacked right-to-left with crisp 2px dividers, matching BarAffliction.cs)
            struct AffDraw { float frac; float r, g, b; uint32_t iconTag; float segMidX; };
            AffDraw affList[6] = {};
            int affCount = 0;
            if (isLevel0) {
                float curRight = bx + bw;
                auto pushAff = [&](float frac, float r, float g, float b, uint32_t iconTag) {
                    if (frac <= 0.004f) return;
                    float segW = std::min(curRight - bx, bw * frac);
                    if (segW < 2.0f) return;
                    float sx = curRight - segW;
                    u.drawRect(sx, by, segW, bh, r, g, b, 0.98f);
                    u.drawRect(sx, by, segW, 4.0f, std::min(1.0f, r + 0.18f), std::min(1.0f, g + 0.18f), std::min(1.0f, b + 0.18f), 0.30f);
                    if (sx > bx + 1.0f) u.drawRect(sx, by, 2.0f, bh, 0.08f, 0.08f, 0.10f, 0.65f);
                    affList[affCount++] = {frac, r, g, b, iconTag, sx + segW * 0.5f};
                    curRight = sx;
                };
                pushAff(app.survival.injury, 0.92f, 0.22f, 0.20f, pkui::kTagIconInjury);
                pushAff(app.survival.poison, 0.64f, 0.24f, 0.92f, pkui::kTagIconPoison);
                pushAff(app.survival.hunger, 0.96f, 0.72f, 0.12f, pkui::kTagIconHunger);
                pushAff(app.survival.heat,   0.98f, 0.44f, 0.12f, pkui::kTagIconHeat);
                pushAff(app.survival.cold,   0.30f, 0.76f, 0.98f, pkui::kTagIconCold);
                pushAff(app.survival.weight, 0.54f, 0.56f, 0.62f, pkui::kTagIconWeight);
            }

            // 3. Unclip stencil, draw crisp PEAK white capsule outline + non-overlapping affliction icons + separate golden Extra Stamina pill!
            u.curStencilMode = 0;
            u.drawOutlineByTag(pkui::kTagIconOutline, bx - 4, by - 4, bw + 8, bh + 8, 4.2f, 0.96f, 0.96f, 0.92f, 0.95f);

            // Space affliction icons >=24px apart so adjacent narrow statuses (e.g. Weight + Hunger) never overlap!
            float maxIconRight = bx + bw - 12.0f;
            for (int i = 0; i < affCount; ++i) {
                float cx = std::min(affList[i].segMidX, maxIconRight);
                cx = std::max(cx, bx + 12.0f);
                u.drawIconByTag(affList[i].iconTag, cx - 11.0f, by - 27.0f, 22.0f, 22.0f,
                                affList[i].r, affList[i].g, affList[i].b, 0.98f);
                maxIconRight = cx - 24.0f;
            }

            // Golden Extra Stamina bar (separate rounded pill to the right of main bar, matching StaminaBar.cs extraBar!)
            if (isLevel0 && app.survival.extraStamina > 0.005f) {
                float exW = std::max(18.0f, bw * std::clamp(app.survival.extraStamina, 0.0f, 1.0f) * 0.55f);
                float exX = bx + bw + 14.0f;
                drawBlurPanel(app, exX, by + 2, exW, bh - 4, 0.98f, 0.84f, 0.18f, 0.98f);
                u.drawOutlineByTag(pkui::kTagIconOutline, exX - 3, by - 1, exW + 6, bh + 2, 4.5f, 0.98f, 0.96f, 0.88f, 0.94f);
            }

            if (app.player.flyMode) {
                u.drawTextSimple(bx, by - 26, 220, 24, 17.0f, 1, "FREE-FLY [R3]", 0.95f, 0.92f, 0.75f, 0.95f);
            } else if (isLevel0 && app.survival.pitonRestTimer > 0.0f) {
                u.drawTextSimple(bx, by - 26, 260, 24, 17.0f, 1, "PITON RESTING", 0.98f, 0.92f, 0.55f, 0.98f);
            } else if (app.player.climbing) {
                const char* ctxt = (isLevel0 && app.survival.onRope) ? "ROPE CLIMB (3x EFFICIENCY)" :
                    ((baseStam + (isLevel0 ? app.survival.extraStamina : 0.0f)) <= 0.02f ? "SLIPPING!" : "CLIMBING");
                u.drawTextSimple(bx, by - 26, 280, 24, 17.0f, 1, ctxt, 0.95f, 0.92f, 0.75f, 0.95f);
            }
        }

        // ---------- Real PEAK 3-Slot Hotbar + Slot 4 Backpack (bottom-right, matching real game HUD!) ----------
        if (isLevel0 && (app.overlay == Overlay::None || app.overlay == Overlay::Backpack)) {
            const float slotSz = 60.0f, gap = 10.0f;
            const float bpGap = 18.0f;
            const float totalW = 4.0f * slotSz + 2.0f * gap + bpGap;
            const float startX = 1280.0f - 40.0f - totalW;
            const float slotY = 614.0f;
            for (int i = 0; i < 3; ++i) {
                bool sel = (app.survival.activeSlot == i);
                float sx = startX + i * (slotSz + gap);
                float sy = sel ? (slotY - 4.0f) : slotY;
                drawBlurPanel(app, sx, sy, slotSz, slotSz, 0.10f, 0.11f, 0.14f, sel ? 0.62f : 0.36f);
                u.drawOutlineByTag(pkui::kTagIconOutline, sx - 2, sy - 2, slotSz + 4, slotSz + 4, 4.5f,
                                   sel ? 1.0f : 0.92f, sel ? 0.96f : 0.92f, sel ? 0.72f : 0.88f, sel ? 0.98f : 0.72f);
                game::ItemId item = app.survival.slots[i];
                if (item != game::ItemId::None) {
                    const auto& def = game::getItemDef(item);
                    float tintR = (item == game::ItemId::CookedMarshmallow) ? 0.95f : 1.0f;
                    float tintG = (item == game::ItemId::CookedMarshmallow) ? 0.74f : 1.0f;
                    float tintB = (item == game::ItemId::CookedMarshmallow) ? 0.45f : 1.0f;
                    u.drawIconByTag(def.iconTag, sx + 6, sy + 6, slotSz - 12, slotSz - 12, tintR, tintG, tintB, 1.0f);
                }
                float bx2 = sx + slotSz * 0.5f - 10.0f, by2 = slotY + slotSz + 6.0f;
                drawBlurPanel(app, bx2, by2, 20.0f, 20.0f, 0.94f, 0.92f, 0.84f, sel ? 0.98f : 0.75f);
                char nb[2] = {static_cast<char>('1' + i), '\0'};
                u.drawTextSimple(bx2, by2 + 1.0f, 20.0f, 18.0f, 14.0f, 2, nb, 0.24f, 0.20f, 0.16f, 1.0f);
            }
            // Slot 4: Backpack (real PEAK Backpack icon + count + [D-PAD DOWN] open)
            if (app.survival.hasBackpack) {
                float sx4 = startX + 3.0f * (slotSz + gap) + (bpGap - gap);
                bool bpOpen = (app.overlay == Overlay::Backpack);
                drawBlurPanel(app, sx4, slotY, slotSz, slotSz, 0.12f, 0.13f, 0.16f, bpOpen ? 0.74f : 0.40f);
                u.drawOutlineByTag(pkui::kTagIconOutline, sx4 - 2, slotY - 2, slotSz + 4, slotSz + 4, 4.5f,
                                   bpOpen ? 1.0f : 0.90f, bpOpen ? 0.94f : 0.90f, bpOpen ? 0.65f : 0.86f, bpOpen ? 1.0f : 0.76f);
                u.drawIconByTag(pkui::kTagIconBackpack, sx4 + 5, slotY + 5, slotSz - 10, slotSz - 10, 1.0f, 1.0f, 1.0f, 0.96f);
                char bpCnt[16];
                std::snprintf(bpCnt, sizeof(bpCnt), "%d/4", app.survival.backpackCount());
                u.drawTextSimple(sx4, slotY + 2, slotSz - 4, 18, 12.0f, 4, bpCnt, 0.98f, 0.94f, 0.72f, 0.96f);
                float bx4 = sx4 + slotSz * 0.5f - 10.0f, by4 = slotY + slotSz + 6.0f;
                drawBlurPanel(app, bx4, by4, 20.0f, 20.0f, 0.94f, 0.92f, 0.84f, bpOpen ? 0.98f : 0.75f);
                u.drawTextSimple(bx4, by4 + 1.0f, 20.0f, 18.0f, 14.0f, 2, "4", 0.24f, 0.20f, 0.16f, 1.0f);
            }
            if (app.overlay == Overlay::None) {
                game::ItemId curItem = app.survival.slots[app.survival.activeSlot];
                if (curItem != game::ItemId::None) {
                    const auto& def = game::getItemDef(curItem);
                    char ibuf[96];
                    std::snprintf(ibuf, sizeof(ibuf), "%s  [Y] %s  [X] DROP  [DOWN] PACK", def.name, def.useVerb);
                    u.drawTextSimple(startX - 110.0f, slotY - 28.0f, totalW + 110.0f, 22.0f, 14.0f, 4, ibuf, 0.96f, 0.95f, 0.86f, 0.95f);
                } else {
                    u.drawTextSimple(startX - 40.0f, slotY - 26.0f, totalW + 40.0f, 20.0f, 14.0f, 4, "[L/R] SLOTS   [DOWN] BACKPACK", 0.88f, 0.88f, 0.82f, 0.78f);
                }
            }
        }

        if (app.settings.showPerfHud) {
            char pbuf[144];
            std::snprintf(pbuf, sizeof(pbuf), "%s | %.1f FPS | INST %u/%zu (%u CALLS) | TRIS %llu",
                          app.scene.name.c_str(), app.lastFps, app.lastDrawn, app.scene.instances.size(),
                          app.lastDrawCalls, static_cast<unsigned long long>(app.lastTris));
            u.drawTextSimple(24, 62, 760, 26, 16.0f, 1, pbuf, 0.80f, 0.96f, 0.80f, 0.95f);
        }
    }

    // ---------- Overlays (Real Unity Pages!) ----------
    if (app.overlay == Overlay::Settings) {
        st.selectedGroup = (app.settingsCursor == 11) ? static_cast<uint32_t>(pkui::kGroupSettingsBack) : 0u;
        // Real Unity SettingsPage backdrop, SETTINGS header, and red UI_Banner BACK button!
        u.renderUnityPage(pkui::kPageSettings, st);

        static const char* kShNames[4] = {"OFF", "LOW", "MED", "HIGH"};
        char vals[11][32];
        std::snprintf(vals[0],  sizeof(vals[0]),  "< %.2fx >", app.settings.sensitivity);
        std::snprintf(vals[1],  sizeof(vals[1]),  "< %s >", app.settings.invertY ? "ON" : "OFF");
        std::snprintf(vals[2],  sizeof(vals[2]),  "< %s >", app.settings.invertX ? "ON" : "OFF");
        std::snprintf(vals[3],  sizeof(vals[3]),  "< %.0f >", app.settings.fov);
        std::snprintf(vals[4],  sizeof(vals[4]),  "< %.0fm >", app.settings.renderDistance);
        std::snprintf(vals[5],  sizeof(vals[5]),  "< %s >", kShNames[std::clamp(app.settings.shadowQuality, 0, 3)]);
        std::snprintf(vals[6],  sizeof(vals[6]),  "< %.0f%% >", app.settings.masterVolume * 100.0f);
        std::snprintf(vals[7],  sizeof(vals[7]),  "< %s >", app.settings.jumpToClimb ? "ON" : "OFF");
        std::snprintf(vals[8],  sizeof(vals[8]),  "< %s >", app.settings.frustumCull ? "ON" : "OFF");
        std::snprintf(vals[9],  sizeof(vals[9]),  "< %s >", app.settings.showPerfHud ? "ON" : "OFF");
        std::snprintf(vals[10], sizeof(vals[10]), "[A]");
        static const char* kLabels[11] = {
            "LOOK SENSITIVITY", "INVERT Y AXIS", "INVERT X AXIS", "FIELD OF VIEW",
            "RENDER DISTANCE", "SHADOW QUALITY", "MASTER VOLUME", "JUMP TO CLIMB",
            "FRUSTUM CULLING", "SHOW PERF HUD", "RE-RUN FIRST-TIME SETUP"
        };
        for (int i = 0; i < 11; ++i) {
            float ry = 112.0f + i * 40.0f;
            bool sel = (app.settingsCursor == i);
            drawBlurPanel(app, 320, ry, 640, 35, sel ? 0.78f : 0.24f, sel ? 0.64f : 0.22f, sel ? 0.48f : 0.21f, sel ? 0.96f : 0.78f);
            float tr = sel ? 0.24f : 0.90f, tg = sel ? 0.18f : 0.89f, tb = sel ? 0.15f : 0.82f;
            u.drawTextSimple(344, ry + 2, 420, 30, 18.0f, 1, kLabels[i], tr, tg, tb, 1.0f);
            u.drawTextSimple(750, ry + 2, 186, 30, 18.0f, 4, vals[i], tr, tg, tb, 1.0f);
        }
    } else if (app.overlay == Overlay::Credits) {
        u.drawRect(0, 0, 1280, 720, 0.04f, 0.05f, 0.07f, 0.88f);
        u.drawTextSimple(0, 42, 1280, 48, 36.0f, 2, "CREDITS", 0.87f, 0.86f, 0.76f, 1.0f);
        static const char* kLines[] = {
            "A GAME MADE BY",
            "Nick Kaman  |  Wilhelm Nylund  |  Caelan Rashby-Pollock",
            "Galen Drew  |  Erik Skog  |  Petter Henriksson  |  Zorro Svardendahl",
            "",
            "A COLLAB BETWEEN LANDFALL & AGGRO CRAB",
            "",
            "AGGRO CRAB PUBLISHING",
            "Corey Warning  -  Paige Wilson",
            "",
            "LANDFALL PUBLISHING",
            "Hanna Fogelberg  -  Tim Kall  -  Rebecca Lautner  -  Alivia Mantel",
            "Kirsten-Lee Naidoo  -  Lisabeth Ronen  -  Josefin Devert",
            "",
            "LANDFALL HOUSE",
            "Madelene Holmen  -  Jonathan Skoogh",
            "",
            "ADDITIONAL ART, CODE & SOUND",
            "Akiko Mueller  -  Devin Miller  -  Winter McFarland  -  Felix Peaslee",
            "Arthur Bates  -  Gina Chacon",
            "",
            "THANKS FOR PLAYING!",
        };
        constexpr int kN = sizeof(kLines) / sizeof(kLines[0]);
        for (int i = 0; i < kN; ++i) {
            float y = 112.0f + i * 32.0f - app.creditsScroll;
            if (y < 96.0f || y > 640.0f) continue;
            bool hdr = (i == 0 || i == 4 || i == 6 || i == 9 || i == 13 || i == 16 || i == 20);
            u.drawTextSimple(120, y, 1040, 28, hdr ? 24.0f : 19.0f, 2, kLines[i],
                             hdr ? 0.96f : 0.88f, hdr ? 0.86f : 0.87f, hdr ? 0.56f : 0.82f, 1.0f);
        }
        u.drawTextSimple(0, 668, 1280, 28, 17.0f, 2, "[UP/DOWN] SCROLL   [B] BACK", 0.78f, 0.76f, 0.70f, 0.9f);
    } else if (app.overlay == Overlay::OfflineModal) {
        u.drawRect(0, 0, 1280, 720, 0.0f, 0.0f, 0.0f, 0.72f);
        drawBlurPanel(app, 330, 215, 620, 270, 0.87f, 0.86f, 0.76f, 0.98f);
        u.drawTextSimple(360, 244, 560, 42, 26.0f, 2, app.modalTitle.c_str(), 0.36f, 0.27f, 0.25f, 1.0f);
        u.drawTextSimple(365, 304, 550, 86, 20.0f, 2, app.modalBody.c_str(), 0.26f, 0.20f, 0.18f, 0.95f);
        drawBlurPanel(app, 540, 408, 200, 52, 0.78f, 0.64f, 0.48f, 1.0f);
        u.drawTextSimple(540, 415, 200, 38, 24.0f, 2, "OK [A]", 0.36f, 0.27f, 0.25f, 1.0f);
    } else if (app.overlay == Overlay::BoardingPass) {
        static const char* kAscTitles[9] = {
            "TENDERFOOT", "PEAK", "ASCENT 1", "ASCENT 2", "ASCENT 3",
            "ASCENT 4", "ASCENT 5", "ASCENT 6", "ASCENT 7"
        };
        static const char* kAscDescs[9] = {
            "A gentler offline climb to the Peak.",
            "The standard solo island climb.",
            "Increased fall damage.",
            "Faster hunger drain.",
            "Heavier gear and stamina management.",
            "No flare at the summit.",
            "Freezing nights.",
            "Stronger hazards on the climb.",
            "Ultimate solo scout challenge.",
        };
        int idx = std::clamp(app.boardingAscent + 1, 0, 8);
        u.drawRect(0, 0, 1280, 720, 0.0f, 0.0f, 0.0f, 0.60f);
        st.selectedGroup = pkui::kGroupBpStart;
        if (app.boardingAscent <= -1) st.disabledGroupMask |= (1u << pkui::kGroupBpDec);
        if (app.boardingAscent >= 7)  st.disabledGroupMask |= (1u << pkui::kGroupBpInc);
        st.bpAscentTitle = kAscTitles[idx];
        st.bpAscentDesc = kAscDescs[idx];
        // Real Unity BoardingPass (33 real nodes from level3, hardware stencil-masked to Panel's rounded ticket!)
        u.renderUnityPage(pkui::kPageBoardingPass, st);
        if (app.availableIslands.size() > 1) {
            int isl = app.availableIslands[std::clamp(app.selectedIslandPos, 0, static_cast<int>(app.availableIslands.size()) - 1)];
            char ibuf[80];
            std::snprintf(ibuf, sizeof(ibuf), "DESTINATION: ISLAND LEVEL_%d   ([UP/DOWN] %zu ISLANDS)",
                          isl, app.availableIslands.size());
            drawBlurPanel(app, 340, 504, 600, 34, 0.12f, 0.20f, 0.34f, 0.88f);
            u.drawTextSimple(340, 507, 600, 28, 17.0f, 2, ibuf, 0.95f, 0.94f, 0.80f, 1.0f);
        }
        drawBlurPanel(app, 310, 548, 660, 36, 0.08f, 0.10f, 0.14f, 0.78f);
        u.drawTextSimple(310, 551, 660, 30, 18.0f, 2, "[LEFT/RIGHT] CHANGE ASCENT   [A] START FLIGHT   [B] CLOSE", 0.92f, 0.90f, 0.82f, 0.98f);
    } else if (app.overlay == Overlay::Pause) {
        u.drawRect(0, 0, 1280, 720, 0.0f, 0.0f, 0.0f, 0.72f);
        drawBlurPanel(app, 420, 96, 440, 520, 0.16f, 0.14f, 0.13f, 0.95f);
        u.drawTextSimple(420, 114, 440, 42, 34.0f, 2, "PAUSED", 0.87f, 0.86f, 0.76f, 1.0f);
        const char* items[8] = {
            "RESUME",
            "SCOUT PASSPORT & BADGES",
            "SETTINGS",
            "CONTROLS GUIDE",
            app.player.flyMode ? "SWITCH TO WALK/CLIMB" : "SWITCH TO FREE-FLY",
            (app.scene.kind == SceneKind::Level0) ? "RETURN TO AIRPORT" : "WARP TO LEVEL_0",
            (app.scene.kind == SceneKind::Level0) ? "SAVE & RETURN TO TITLE" : "RETURN TO TITLE",
            "QUIT",
        };
        for (int i = 0; i < 8; ++i) {
            float ry = 166.0f + i * 54.0f;
            bool sel = (app.pauseCursor == i);
            drawBlurPanel(app, 456, ry, 368, 44, sel ? 0.78f : 0.30f, sel ? 0.64f : 0.26f, sel ? 0.48f : 0.24f, 0.96f);
            float tr = sel ? 0.26f : 0.90f, tg = sel ? 0.19f : 0.89f, tb = sel ? 0.16f : 0.82f;
            u.drawTextSimple(456, ry + 5, 368, 34, 20.0f, 2, items[i], tr, tg, tb, 1.0f);
        }
    } else if (app.overlay == Overlay::Passport) {
        u.drawRect(0, 0, 1280, 720, 0.03f, 0.04f, 0.06f, 0.74f);
        drawBlurPanel(app, 180, 74, 920, 572, 0.90f, 0.88f, 0.78f, 0.98f);
        u.drawOutlineByTag(pkui::kTagIconOutline, 178, 72, 924, 576, 4.5f, 0.36f, 0.27f, 0.24f, 0.92f);
        u.drawTextSimple(200, 96, 880, 44, 34.0f, 2, "SCOUT PASSPORT", 0.18f, 0.28f, 0.72f, 1.0f);

        // Left column: Scout Identity + Live Skin Selector + Career Stats
        const auto& sk = save::getScoutSkin(app.profile.skinIdx);
        drawBlurPanel(app, 214, 156, 390, 148, 0.82f, 0.79f, 0.68f, 0.95f);
        u.drawTextSimple(232, 168, 354, 32, 24.0f, 1, app.playerName.c_str(), 0.24f, 0.18f, 0.16f, 1.0f);
        char skLine[64];
        std::snprintf(skLine, sizeof(skLine), "SKIN: < %s >", sk.name);
        u.drawTextSimple(232, 212, 260, 28, 19.0f, 1, skLine, 0.30f, 0.22f, 0.18f, 1.0f);
        // Live skin color swatch (linear -> approx sRGB display)
        drawBlurPanel(app, 514, 202, 66, 52, std::pow(sk.rgb[0], 0.45f), std::pow(sk.rgb[1], 0.45f), std::pow(sk.rgb[2], 0.45f), 1.0f);
        u.drawOutlineByTag(pkui::kTagIconOutline, 512, 200, 70, 56, 4.0f, 0.24f, 0.18f, 0.16f, 0.95f);
        u.drawTextSimple(232, 258, 354, 24, 14.0f, 1, "[LEFT/RIGHT] CHANGE SCOUT COLOR", 0.40f, 0.32f, 0.28f, 0.92f);

        drawBlurPanel(app, 214, 320, 390, 244, 0.82f, 0.79f, 0.68f, 0.95f);
        u.drawTextSimple(232, 334, 354, 28, 21.0f, 1, "CLIMBING RECORD", 0.18f, 0.28f, 0.72f, 1.0f);
        char stBuf[6][64];
        std::snprintf(stBuf[0], sizeof(stBuf[0]), "TOTAL SUMMITS:  %d", app.profile.totalSummits);
        if (app.profile.bestSummitSec > 0.0f) {
            int bm = static_cast<int>(app.profile.bestSummitSec) / 60;
            int bs = static_cast<int>(app.profile.bestSummitSec) % 60;
            std::snprintf(stBuf[1], sizeof(stBuf[1]), "BEST SUMMIT:    %02d:%02d", bm, bs);
        } else {
            std::snprintf(stBuf[1], sizeof(stBuf[1]), "BEST SUMMIT:    --:--");
        }
        std::snprintf(stBuf[2], sizeof(stBuf[2]), "MAX ASCENT:     %d / 7", app.settings.maxUnlockedAscent);
        if (app.profile.bestWallSec > 0.0f) {
            std::snprintf(stBuf[3], sizeof(stBuf[3]), "AIRPORT WALL:   %.2fs", app.profile.bestWallSec);
        } else {
            std::snprintf(stBuf[3], sizeof(stBuf[3]), "AIRPORT WALL:   --.--s");
        }
        std::snprintf(stBuf[4], sizeof(stBuf[4]), "LUGGAGE OPENED: %d", app.profile.totalLuggage);
        std::snprintf(stBuf[5], sizeof(stBuf[5]), "CAMPFIRES LIT:  %d", app.profile.totalCampfires);
        for (int i = 0; i < 6; ++i) {
            u.drawTextSimple(232, 370.0f + i * 30.0f, 354, 26, 17.0f, 1, stBuf[i], 0.24f, 0.18f, 0.16f, 1.0f);
        }

        // Right column: All 6 PEAK Scout Badges
        drawBlurPanel(app, 624, 156, 442, 408, 0.82f, 0.79f, 0.68f, 0.95f);
        char bHdr[48];
        std::snprintf(bHdr, sizeof(bHdr), "SCOUT BADGES (%d / 6)", app.profile.badgeCount());
        u.drawTextSimple(642, 168, 406, 30, 21.0f, 1, bHdr, 0.18f, 0.28f, 0.72f, 1.0f);
        struct BadgeInfo { uint32_t bit; const char* name; const char* desc; };
        static constexpr BadgeInfo kBadges[6] = {
            {save::kBadgeFirstSummit,  "FIRST SUMMIT",    "Reach the Peak"},
            {save::kBadgeNoFalls,      "MOUNTAIN GOAT",   "Summit with 0 fall injuries"},
            {save::kBadgeCampChef,     "CAMPFIRE CHEF",   "Light all 3 campfires in 1 run"},
            {save::kBadgeLootHoarder,  "LOOT HOARDER",    "Open 10+ luggage in 1 run"},
            {save::kBadgeAscentMaster, "ASCENT MASTER",   "Summit on Ascent 1 or higher"},
            {save::kBadgeWallClimber,  "GYM RAT",         "Airport wall climb under 20s"},
        };
        for (int i = 0; i < 6; ++i) {
            bool got = (app.profile.badges & kBadges[i].bit) != 0;
            float by = 208.0f + i * 56.0f;
            drawBlurPanel(app, 640, by, 410, 48, got ? 0.20f : 0.34f, got ? 0.56f : 0.31f, got ? 0.32f : 0.28f, got ? 0.94f : 0.62f);
            u.drawTextSimple(654, by + 4, 260, 22, 17.0f, 1, kBadges[i].name, got ? 0.98f : 0.86f, got ? 0.96f : 0.84f, got ? 0.74f : 0.78f, 1.0f);
            u.drawTextSimple(654, by + 24, 320, 20, 13.0f, 1, kBadges[i].desc, 0.94f, 0.93f, 0.88f, 0.90f);
            u.drawTextSimple(934, by + 12, 106, 24, 14.0f, 4, got ? "EARNED" : "LOCKED", got ? 0.98f : 0.78f, got ? 0.90f : 0.74f, got ? 0.42f : 0.70f, 1.0f);
        }
        u.drawTextSimple(200, 594, 880, 28, 18.0f, 2, "[LEFT/RIGHT] SCOUT SKIN   [B] BACK", 0.30f, 0.22f, 0.18f, 0.95f);
    } else if (app.overlay == Overlay::Controls) {
        u.drawRect(0, 0, 1280, 720, 0.03f, 0.04f, 0.06f, 0.78f);
        drawBlurPanel(app, 180, 82, 920, 556, 0.16f, 0.14f, 0.13f, 0.96f);
        u.drawOutlineByTag(pkui::kTagIconOutline, 178, 80, 924, 560, 4.2f, 0.90f, 0.88f, 0.78f, 0.88f);
        u.drawTextSimple(200, 102, 880, 44, 34.0f, 2, "SWITCH CONTROLS", 0.94f, 0.92f, 0.82f, 1.0f);
        static const char* kColL[8] = {
            "LEFT STICK     - Move / Climb Direction",
            "RIGHT STICK    - Look Camera",
            "B BUTTON       - Jump / Ledge Mantle",
            "ZR (HOLD)      - Grab & Climb Rock / Ropes",
            "L (HOLD)       - Sprint / Climb-Boost Lunge",
            "ZL (HOLD)      - Crouch",
            "R3 (CLICK)     - Toggle Free-Fly Camera",
            "+ BUTTON       - Pause / Save & Quit",
        };
        static const char* kColR[8] = {
            "A BUTTON       - Interact / Loot / Campfire",
            "Y BUTTON       - Eat / Heal / Deploy / Ignite",
            "X BUTTON       - Drop Active Item in 3D",
            "D-PAD L / R    - Cycle Hotbar Slots 1-3",
            "D-PAD DOWN     - Open Slot 4 Backpack",
            "A ON CAMPFIRE  - Light / Roast Marshmallow",
            "A ON PITON     - Rest & Refill Stamina",
            "Y ON TITLE     - Continue Saved Climb",
        };
        for (int i = 0; i < 8; ++i) {
            float ry = 170.0f + i * 48.0f;
            drawBlurPanel(app, 212, ry, 418, 38, 0.24f, 0.22f, 0.20f, 0.88f);
            drawBlurPanel(app, 650, ry, 418, 38, 0.24f, 0.22f, 0.20f, 0.88f);
            u.drawTextSimple(226, ry + 7, 394, 24, 16.0f, 1, kColL[i], 0.94f, 0.92f, 0.84f, 1.0f);
            u.drawTextSimple(664, ry + 7, 394, 24, 16.0f, 1, kColR[i], 0.94f, 0.92f, 0.84f, 1.0f);
        }
        u.drawTextSimple(200, 584, 880, 28, 18.0f, 2, "[B] / [A] BACK", 0.88f, 0.84f, 0.72f, 0.96f);
    } else if (app.overlay == Overlay::SummitVictory) {
        u.drawRect(0, 0, 1280, 720, 0.04f, 0.06f, 0.08f, 0.72f);
        drawBlurPanel(app, 290, 118, 700, 484, 0.90f, 0.88f, 0.78f, 0.98f);
        u.drawTextSimple(310, 142, 660, 52, 42.0f, 2, "PEAK CONQUERED!", 0.19f, 0.29f, 0.82f, 1.0f);
        int mins = static_cast<int>(app.survival.runElapsedSec) / 60;
        int secs = static_cast<int>(app.survival.runElapsedSec) % 60;
        int pbM = static_cast<int>(app.profile.bestSummitSec) / 60;
        int pbS = static_cast<int>(app.profile.bestSummitSec) % 60;
        char s1[96], s2[96], s3[96], s4[96];
        std::snprintf(s1, sizeof(s1), "CLIMB TIME: %02d:%02d  (PB %02d:%02d)  |  ALT: %.0fm", mins, secs, pbM, pbS, app.survival.maxAltitude);
        std::snprintf(s2, sizeof(s2), "LUGGAGE: %d   |   CAMPFIRES: %d   |   FALLS: %d", app.survival.luggageOpened, app.survival.campfiresLit, app.survival.fallInjuries);
        std::snprintf(s3, sizeof(s3), "MAX UNLOCKED ASCENT: %d   |   TOTAL SUMMITS: %d", app.settings.maxUnlockedAscent, app.profile.totalSummits);
        std::snprintf(s4, sizeof(s4), "SCOUT BADGES EARNED: %d / 6", app.profile.badgeCount());
        u.drawTextSimple(310, 214, 660, 34, 21.0f, 2, s1, 0.26f, 0.20f, 0.18f, 1.0f);
        u.drawTextSimple(310, 256, 660, 34, 21.0f, 2, s2, 0.26f, 0.20f, 0.18f, 1.0f);
        u.drawTextSimple(310, 302, 660, 34, 22.0f, 2, s3, 0.14f, 0.50f, 0.34f, 1.0f);
        u.drawTextSimple(310, 346, 660, 34, 22.0f, 2, s4, 0.72f, 0.42f, 0.12f, 1.0f);
        drawBlurPanel(app, 420, 412, 440, 52, 0.19f, 0.29f, 0.96f, 1.0f);
        u.drawTextSimple(420, 418, 440, 40, 24.0f, 2, "[A] RETURN TO AIRPORT", 0.98f, 0.98f, 0.96f, 1.0f);
        u.drawTextSimple(320, 494, 640, 30, 18.0f, 2, "[B] KEEP EXPLORING SUMMIT", 0.36f, 0.28f, 0.24f, 0.90f);
    } else if (app.overlay == Overlay::Backpack) {
        u.drawRect(0, 0, 1280, 720, 0.0f, 0.0f, 0.0f, 0.45f);
        drawBlurPanel(app, 370, 230, 540, 250, 0.16f, 0.14f, 0.13f, 0.94f);
        u.drawOutlineByTag(pkui::kTagIconOutline, 368, 228, 544, 254, 3.8f, 0.90f, 0.88f, 0.78f, 0.90f);
        u.drawTextSimple(370, 246, 540, 34, 26.0f, 2, "SCOUT BACKPACK", 0.94f, 0.92f, 0.82f, 1.0f);
        for (int i = 0; i < 4; ++i) {
            bool sel = (app.backpackCursor == i);
            float sx = 428.0f + i * 112.0f;
            float sy = sel ? 302.0f : 308.0f;
            drawBlurPanel(app, sx, sy, 88.0f, 88.0f, sel ? 0.78f : 0.26f, sel ? 0.64f : 0.24f, sel ? 0.48f : 0.22f, 0.96f);
            u.drawOutlineByTag(pkui::kTagIconOutline, sx - 2, sy - 2, 92.0f, 92.0f, 4.2f, 0.98f, 0.95f, 0.82f, sel ? 1.0f : 0.65f);
            game::ItemId item = app.survival.backpack[i];
            if (item != game::ItemId::None) {
                u.drawIconByTag(game::getItemDef(item).iconTag, sx + 10, sy + 10, 68.0f, 68.0f);
            }
        }
        game::ItemId selBp = app.survival.backpack[app.backpackCursor];
        const char* bpNm = (selBp != game::ItemId::None) ? game::getItemDef(selBp).name : "EMPTY SLOT";
        char bphint[96];
        std::snprintf(bphint, sizeof(bphint), "%s   |   [A] SWAP WITH HAND SLOT %d   [B] CLOSE", bpNm, app.survival.activeSlot + 1);
        u.drawTextSimple(380, 424, 520, 30, 16.0f, 2, bphint, 0.94f, 0.92f, 0.84f, 0.96f);
    }

    if (!app.missingAssetWarning.empty()) {
        u.drawRect(0, 0, 1280, 36, 0.75f, 0.14f, 0.12f, 0.94f);
        u.drawTextSimple(0, 6, 1280, 26, 18.0f, 2, app.missingAssetWarning.c_str(), 1.0f, 0.96f, 0.90f, 1.0f);
    }
}

void renderFrame(App& app, float dt) {
    buildUI(app);

    int slot = dkQueueAcquireImage(app.queue, app.swapchain);
    if (app.fenceSubmitted[slot]) {
        dkFenceWait(&app.frameFences[slot], -1);
    }

    DkCmdBuf cmd = app.dynCmd[slot];
    dkCmdBufClear(cmd);
    dkCmdBufAddMemory(cmd, app.dynCmdMem[slot], 0, kDynCmdSliceSize);

    dkCmdBufBindImageDescriptorSet(cmd, app.imgDescAddr, kMaxImages);
    dkCmdBufBindSamplerDescriptorSet(cmd, app.smpDescAddr, kMaxSamplers);

    bool draw3d = (app.state == AppState::Title || app.state == AppState::FirstTimeSetup || app.state == AppState::Playing);
    DkGpuAddr uboBase = dkMemBlockGetGpuAddr(app.uboMem);
    DkGpuAddr frameUboAddr = uboBase;
    DkGpuAddr drawUboAddr = uboBase + 2 * DK_UNIFORM_BUF_ALIGNMENT;

    m3d::Vec3 camPos = app.player.feetPos;
    float yaw = app.player.yaw, pitch = app.player.pitch, fovDeg = app.settings.fov;
    if (app.state == AppState::Title || app.state == AppState::FirstTimeSetup) {
        camPos = kTitleCamPos;
        yaw = kTitleCamYaw + std::sin(app.stateTime * 0.25f) * 0.02f;
        pitch = kTitleCamPitch + std::cos(app.stateTime * 0.19f) * 0.01f;
        fovDeg = 70.0f;
    } else {
        float eyeH = app.player.crouching ? 1.05f : 1.52f;
        float bob = (app.player.grounded || app.player.climbing) ? std::sin(app.player.walkBobPhase) * 0.045f : 0.0f;
        camPos.y += eyeH + bob;
    }

    float cp = std::cos(pitch), sp = std::sin(pitch);
    float cy = std::cos(yaw), sy = std::sin(yaw);
    m3d::Vec3 forward = m3d::normalize({sy * cp, sp, cy * cp});
    m3d::Vec3 camRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, forward));
    m3d::Vec3 camUp = m3d::cross(forward, camRight);

    // Scene-specific render distance & sky-matched aerial perspective scaled from Settings Render Distance
    const float rd = std::clamp(app.settings.renderDistance, 150.0f, 700.0f);
    float fogStart = rd * 0.11f, fogEnd = rd * 0.90f, zFar = rd + 80.0f;
    if (app.scene.kind == SceneKind::Title) {
        fogStart = 65.0f; fogEnd = 520.0f; zFar = 740.0f;
    } else if (app.scene.kind == SceneKind::Airport) {
        fogStart = 180.0f; fogEnd = 680.0f; zFar = 820.0f;
    }

    float aspect = static_cast<float>(kFbWidth) / kFbHeight;
    float fovRad = fovDeg * 3.14159265f / 180.0f;
    float tanHalfFov = std::tan(fovRad * 0.5f);
    m3d::Mat4 view = m3d::Mat4::lookAtLH(camPos, camPos + forward, {0.0f, 1.0f, 0.0f});
    m3d::Mat4 proj = m3d::Mat4::perspectiveLH_ZO(fovRad, aspect, 0.20f, zFar);
    m3d::Mat4 vpMat = m3d::Mat4::mul(proj, view);
    m3d::Frustum frustum = m3d::Frustum::fromVP(vpMat);

    // True light-space texel-snapped directional sun shadow box (1024x1024 @ 38m radius = 7.4cm texels, fast & rock-solid!)
    m3d::Vec3 sunDir = m3d::normalize({0.48f, 0.76f, 0.44f});
    m3d::Vec3 lightFwd = sunDir * -1.0f;
    m3d::Vec3 lightRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, lightFwd));
    m3d::Vec3 lightUp = m3d::cross(lightFwd, lightRight);

    // Dynamic Shadow Quality sub-viewport (0=OFF, 1=512, 2=1024, 3=1536 inside 1536x1536 Z24S8)
    static constexpr uint32_t kShResTbl[4] = {0u, 512u, 1024u, 1536u};
    static constexpr float    kShRadTbl[4] = {32.0f, 32.0f, 38.0f, 46.0f};
    const int shQual = std::clamp(app.settings.shadowQuality, 0, 3);
    const uint32_t activeShadowRes = kShResTbl[shQual];
    const float kShadowRadius = kShRadTbl[shQual];
    const float kShadowTexel = (activeShadowRes > 0) ? ((2.0f * kShadowRadius) / static_cast<float>(activeShadowRes)) : 1.0f;

    m3d::Vec3 flatFwd = m3d::normalize({sy, 0.0f, cy});
    m3d::Vec3 shCenter = camPos + flatFwd * 14.0f;

    // Snap center strictly along lightRight and lightUp axes so static shadows never shift a sub-texel!
    float lsX = std::floor(m3d::dot(shCenter, lightRight) / kShadowTexel) * kShadowTexel;
    float lsY = std::floor(m3d::dot(shCenter, lightUp) / kShadowTexel) * kShadowTexel;
    float lsZ = std::floor(m3d::dot(shCenter, lightFwd));
    m3d::Vec3 snappedTarget = lightRight * lsX + lightUp * lsY + lightFwd * lsZ;

    m3d::Mat4 lightView = m3d::Mat4::lookAtLH(snappedTarget + sunDir * 220.0f, snappedTarget, {0.0f, 1.0f, 0.0f});
    m3d::Mat4 lightProj = m3d::Mat4::orthoLH_ZO(-kShadowRadius, kShadowRadius, -kShadowRadius, kShadowRadius, 1.0f, 480.0f);
    m3d::Mat4 lightVP = m3d::Mat4::mul(lightProj, lightView);

    // Dynamic biome/day-night sky palette (Shore default for Title & Airport, live interpolated for Level_0)
    game::SkyPalette skyPal{};
    if (app.scene.kind == SceneKind::Level0) {
        skyPal = app.survival.sky;
        fogStart *= skyPal.fogMul;
        fogEnd = std::max(fogStart + 40.0f, fogEnd * std::clamp(skyPal.fogMul, 0.72f, 1.15f));
    }

    FrameUBO fubo{};
    std::memcpy(fubo.viewProj, vpMat.m, sizeof(fubo.viewProj));
    std::memcpy(fubo.lightViewProj, lightVP.m, sizeof(fubo.lightViewProj));
    fubo.sunDir[0] = sunDir.x; fubo.sunDir[1] = sunDir.y; fubo.sunDir[2] = sunDir.z; fubo.sunDir[3] = app.stateTime;
    fubo.eyePos[0] = camPos.x; fubo.eyePos[1] = camPos.y; fubo.eyePos[2] = camPos.z; fubo.eyePos[3] = fogEnd;
    fubo.camRight[0] = camRight.x; fubo.camRight[1] = camRight.y; fubo.camRight[2] = camRight.z; fubo.camRight[3] = tanHalfFov * aspect;
    fubo.camUp[0] = camUp.x; fubo.camUp[1] = camUp.y; fubo.camUp[2] = camUp.z; fubo.camUp[3] = tanHalfFov;
    fubo.camFwd[0] = forward.x; fubo.camFwd[1] = forward.y; fubo.camFwd[2] = forward.z; fubo.camFwd[3] = fogStart;
    fubo.skyTop[0] = skyPal.skyTop[0]; fubo.skyTop[1] = skyPal.skyTop[1]; fubo.skyTop[2] = skyPal.skyTop[2]; fubo.skyTop[3] = skyPal.fogMul;
    fubo.skyMid[0] = skyPal.skyMid[0]; fubo.skyMid[1] = skyPal.skyMid[1]; fubo.skyMid[2] = skyPal.skyMid[2];
    fubo.skyMid[3] = static_cast<float>(activeShadowRes) / static_cast<float>(kShadowMapSize);
    fubo.skyHor[0] = skyPal.skyHor[0]; fubo.skyHor[1] = skyPal.skyHor[1]; fubo.skyHor[2] = skyPal.skyHor[2]; fubo.skyHor[3] = 1.0f;
    fubo.sunCol[0] = skyPal.sunCol[0]; fubo.sunCol[1] = skyPal.sunCol[1]; fubo.sunCol[2] = skyPal.sunCol[2]; fubo.sunCol[3] = 1.0f;
    fubo.ambSky[0] = skyPal.ambSky[0]; fubo.ambSky[1] = skyPal.ambSky[1]; fubo.ambSky[2] = skyPal.ambSky[2]; fubo.ambSky[3] = 1.0f;
    if (app.scene.kind == SceneKind::Level0) {
        app.survival.computePointLight(app.player.feetPos, app.world, app.stateTime, fubo.pointPos, fubo.pointCol);
    } else {
        fubo.pointPos[3] = 0.0f;
        fubo.pointCol[3] = 0.0f;
    }

    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, frameUboAddr, 2 * DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, frameUboAddr, 2 * DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufPushConstants(cmd, frameUboAddr, 2 * DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(fubo), &fubo);

    uint32_t drawn = 0;
    uint32_t drawCalls = 0;
    uint32_t culled = 0;
    uint64_t tris = 0;
    float* instPtr = static_cast<float*>(dkMemBlockGetCpuAddr(app.instMem[slot]));
    uint32_t instWrite = 0;
    DkGpuAddr instGpuAddr = dkMemBlockGetGpuAddr(app.instMem[slot]);
    size_t instBufSize = dkMemBlockGetSize(app.instMem[slot]);

    static const DkVtxAttribState kSceneAttribs[7] = {
        {0, 0, offsetof(pksc::Vertex, pos),    DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(pksc::Vertex, normal), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
        {0, 0, offsetof(pksc::Vertex, uv),     DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        {1, 0, 0,                              DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
        {1, 0, 16,                             DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
        {1, 0, 32,                             DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
        {1, 0, 48,                             DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
    };
    static const DkVtxBufferState kSceneVbufs[2] = {
        {sizeof(pksc::Vertex), 0},
        {64, 1},
    };

    // ---------- Pass 0: Hardware-Instanced Directional Sun Shadow Map ----------
    if (activeShadowRes > 0 && draw3d && app.scene.loaded && app.scene.vtxMem && app.scene.idxMem) {
        dkCmdBufBindRenderTargets(cmd, nullptr, 0, &app.shadowRenderView);
        DkViewport svp = {0.0f, 0.0f, static_cast<float>(activeShadowRes), static_cast<float>(activeShadowRes), 0.0f, 1.0f};
        DkScissor ssc = {0, 0, activeShadowRes, activeShadowRes};
        dkCmdBufSetViewports(cmd, 0, &svp, 1);
        dkCmdBufSetScissors(cmd, 0, &ssc, 1);
        dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0, 0);

        DkShader const* shShaders[2] = {&app.shadowVsh, &app.shadowFsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shShaders, 2);
        DkRasterizerState sRast; dkRasterizerStateDefaults(&sRast);
        sRast.frontFace = DkFrontFace_CW;
        sRast.cullMode = DkFace_None;
        sRast.depthBiasEnableMask = DkPolygonFlag_Fill;
        dkCmdBufBindRasterizerState(cmd, &sRast);
        dkCmdBufSetDepthBias(cmd, 1.5f, 0.0f, 2.0f);
        DkMultisampleState sMs; dkMultisampleStateDefaults(&sMs);
        dkCmdBufBindMultisampleState(cmd, &sMs);
        DkDepthStencilState sDs; dkDepthStencilStateDefaults(&sDs);
        dkCmdBufBindDepthStencilState(cmd, &sDs);
        DkColorState sCs; dkColorStateDefaults(&sCs);
        dkCmdBufBindColorState(cmd, &sCs);
        DkColorWriteState sCws; dkColorWriteStateDefaults(&sCws);
        sCws.masks = 0;
        dkCmdBufBindColorWriteState(cmd, &sCws);

        dkCmdBufBindVtxAttribState(cmd, kSceneAttribs, 7);
        dkCmdBufBindVtxBufferState(cmd, kSceneVbufs, 2);
        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.scene.vtxMem), dkMemBlockGetSize(app.scene.vtxMem));
        dkCmdBufBindVtxBuffer(cmd, 1, instGpuAddr, instBufSize);
        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.scene.idxMem));

        static std::vector<uint32_t> shadowList;
        shadowList.clear();
        shadowList.reserve(1024);

        auto collectShadowInst = [&](uint32_t idx) {
            const auto& inst = app.scene.instances[idx];
            const auto& mat = app.scene.mats[inst.mat_id];
            if (mat.flags & (pksc::kMatFlagTransparent | pksc::kMatFlagWater)) return;
            m3d::Vec3 c = {
                0.5f * (inst.world_aabb_min[0] + inst.world_aabb_max[0]),
                0.5f * (inst.world_aabb_min[1] + inst.world_aabb_max[1]),
                0.5f * (inst.world_aabb_min[2] + inst.world_aabb_max[2]),
            };
            float hx = 0.5f * (inst.world_aabb_max[0] - inst.world_aabb_min[0]);
            float hy = 0.5f * (inst.world_aabb_max[1] - inst.world_aabb_min[1]);
            float hz = 0.5f * (inst.world_aabb_max[2] - inst.world_aabb_min[2]);
            if (hx < 0.75f && hy < 0.75f && hz < 0.75f) return;
            // Skip low ground grass clumps from casting shadows (eliminates moving grass self-shadow acne while keeping tall palm tree shadows!)
            if ((mat.flags & pksc::kMatFlagAlphaClip) && hy < 1.35f) return;
            m3d::Vec3 rel = c - snappedTarget;
            float rx = hx * std::fabs(lightRight.x) + hy * std::fabs(lightRight.y) + hz * std::fabs(lightRight.z);
            float ry = hx * std::fabs(lightUp.x)    + hy * std::fabs(lightUp.y)    + hz * std::fabs(lightUp.z);
            float rz = hx * std::fabs(lightFwd.x)   + hy * std::fabs(lightFwd.y)   + hz * std::fabs(lightFwd.z);
            float dZ = m3d::dot(rel, lightFwd);
            if (std::fabs(m3d::dot(rel, lightRight)) > kShadowRadius + rx ||
                std::fabs(m3d::dot(rel, lightUp))    > kShadowRadius + ry ||
                dZ + rz < -220.0f || dZ - rz > 260.0f) {
                return;
            }
            shadowList.push_back(idx);
        };
        if (app.scene.renderGrid.built) {
            app.scene.renderGrid.queryShadowCasters(snappedTarget, lightRight, lightUp, lightFwd, kShadowRadius, collectShadowInst);
        } else {
            for (uint32_t i = 0; i < app.scene.instances.size(); ++i) collectShadowInst(i);
        }

        // Group solid shadow casters by mesh_id alone (material-independent!) and alpha-cutout by (mat_id, mesh_id)
        auto shKey = [&](uint32_t idx) -> uint64_t {
            const auto& inst = app.scene.instances[idx];
            bool ac = (app.scene.mats[inst.mat_id].flags & pksc::kMatFlagAlphaClip) != 0;
            uint32_t matKey = ac ? (inst.mat_id + 1u) : 0u;
            return (static_cast<uint64_t>(matKey) << 32) | inst.mesh_id;
        };
        std::sort(shadowList.begin(), shadowList.end(), [&](uint32_t a, uint32_t b) { return shKey(a) < shKey(b); });

        DkResHandle lastShTex = app.ui.whiteTex;
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, lastShTex);
        uint32_t lastShMatKey = UINT32_MAX;
        for (size_t i = 0; i < shadowList.size(); ) {
            const auto& firstInst = app.scene.instances[shadowList[i]];
            const auto& mat = app.scene.mats[firstInst.mat_id];
            bool ac = (mat.flags & pksc::kMatFlagAlphaClip) != 0;
            uint32_t matKey = ac ? (firstInst.mat_id + 1u) : 0u;
            uint32_t meshId = firstInst.mesh_id;

            uint32_t firstOut = instWrite;
            uint32_t count = 0;
            while (i < shadowList.size() && shKey(shadowList[i]) == ((static_cast<uint64_t>(matKey) << 32) | meshId)) {
                if (instWrite < kMaxInstPerFrame) {
                    std::memcpy(instPtr + instWrite * 16, app.scene.instances[shadowList[i]].world_mat, 64);
                    instWrite++;
                    count++;
                }
                i++;
            }
            if (count == 0) continue;
            if (matKey != lastShMatKey) {
                DrawUBO dubo{};
                std::memcpy(dubo.baseColor, mat.base_color, sizeof(dubo.baseColor));
                dubo.uvScale[0] = (mat.uv_scale[0] != 0.0f) ? mat.uv_scale[0] : 1.0f;
                dubo.uvScale[1] = (mat.uv_scale[1] != 0.0f) ? mat.uv_scale[1] : 1.0f;
                bool hasTex = (mat.albedo_tex_id >= 0 && static_cast<size_t>(mat.albedo_tex_id) < app.scene.texHandles.size() &&
                               app.scene.texHandles[mat.albedo_tex_id] != app.ui.whiteTex);
                dubo.flags[0] = hasTex ? 1u : 0u;
                dubo.flags[1] = ac ? mat.flags : 0u;
                dkCmdBufPushConstants(cmd, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(dubo), &dubo);
                if (ac) {
                    DkResHandle handle = hasTex ? app.scene.texHandles[mat.albedo_tex_id] : app.ui.whiteTex;
                    if (handle != lastShTex) {
                        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, handle);
                        lastShTex = handle;
                    }
                }
                lastShMatKey = matKey;
            }
            const auto& mesh = app.scene.meshes[meshId];
            dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, mesh.idx_count, count, mesh.idx_offset, static_cast<int32_t>(mesh.vtx_offset), firstOut);
        }

        // Flush shadow map writes to texture cache before main pass reads uShadowMap
        dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
    }

    // ---------- Bind Main Swapchain Render Target ----------
    dkCmdBufBindRenderTarget(cmd, &app.fbViews[slot], &app.depthView);
    DkViewport vp = {0.0f, 0.0f, static_cast<float>(kFbWidth), static_cast<float>(kFbHeight), 0.0f, 1.0f};
    DkScissor sc = {0, 0, kFbWidth, kFbHeight};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.67f, 0.85f, 0.88f, 1.0f);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);

    // ---------- Pass 1: PEAK Stylized Sky Dome + Sun + Clouds ----------
    if (draw3d) {
        DkShader const* skyShaders[2] = {&app.skyVsh, &app.skyFsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, skyShaders, 2);
        DkRasterizerState rast; dkRasterizerStateDefaults(&rast);
        rast.frontFace = DkFrontFace_CW;
        rast.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &rast);
        DkMultisampleState ms; dkMultisampleStateDefaults(&ms);
        dkCmdBufBindMultisampleState(cmd, &ms);
        DkDepthStencilState dsSky; dkDepthStencilStateDefaults(&dsSky);
        dsSky.depthTestEnable = false; dsSky.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(cmd, &dsSky);
        DkColorState cs; dkColorStateDefaults(&cs);
        dkCmdBufBindColorState(cmd, &cs);
        DkColorWriteState cws; dkColorWriteStateDefaults(&cws);
        dkCmdBufBindColorWriteState(cmd, &cws);
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
    }

    // ---------- Pass 2: 3D Scene (Shadowed + Micro-Bump + Rim + Dense Fog) ----------
    if (draw3d && app.scene.loaded && app.scene.vtxMem && app.scene.idxMem) {
        DkShader const* shaders[2] = {&app.vsh, &app.fsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);

        DkRasterizerState rast; dkRasterizerStateDefaults(&rast);
        rast.frontFace = DkFrontFace_CW;
        rast.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &rast);
        DkMultisampleState ms; dkMultisampleStateDefaults(&ms);
        dkCmdBufBindMultisampleState(cmd, &ms);
        DkDepthStencilState ds; dkDepthStencilStateDefaults(&ds);
        dkCmdBufBindDepthStencilState(cmd, &ds);
        DkColorState cs; dkColorStateDefaults(&cs);
        dkCmdBufBindColorState(cmd, &cs);
        DkColorWriteState cws; dkColorWriteStateDefaults(&cws);
        dkCmdBufBindColorWriteState(cmd, &cws);

        dkCmdBufBindVtxAttribState(cmd, kSceneAttribs, 7);
        dkCmdBufBindVtxBufferState(cmd, kSceneVbufs, 2);

        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.scene.vtxMem), dkMemBlockGetSize(app.scene.vtxMem));
        dkCmdBufBindVtxBuffer(cmd, 1, instGpuAddr, instBufSize);
        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.scene.idxMem));
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 1, app.shadowHandle);

        DkResHandle lastTex = UINT32_MAX;
        std::vector<uint32_t> transparentList;
        transparentList.reserve(256);

        auto drawBatchedList = [&](std::vector<uint32_t>& list) {
            // Sort by (mat_id, mesh_id) to collapse both GPU draw calls AND texture descriptor binds!
            std::sort(list.begin(), list.end(), [&](uint32_t a, uint32_t b) {
                const auto& ia = app.scene.instances[a];
                const auto& ib = app.scene.instances[b];
                if (ia.mat_id != ib.mat_id) return ia.mat_id < ib.mat_id;
                return ia.mesh_id < ib.mesh_id;
            });
            uint32_t lastMatId = UINT32_MAX;
            for (size_t i = 0; i < list.size(); ) {
                const auto& firstInst = app.scene.instances[list[i]];
                uint32_t matId = firstInst.mat_id;
                uint32_t meshId = firstInst.mesh_id;
                uint32_t firstOut = instWrite;
                uint32_t count = 0;
                while (i < list.size()) {
                    const auto& cur = app.scene.instances[list[i]];
                    if (cur.mat_id != matId || cur.mesh_id != meshId) break;
                    if (instWrite < kMaxInstPerFrame) {
                        std::memcpy(instPtr + instWrite * 16, cur.world_mat, 64);
                        instWrite++;
                        count++;
                    }
                    i++;
                }
                if (count == 0) continue;
                if (matId != lastMatId) {
                    const auto& mat = app.scene.mats[matId];
                    DrawUBO dubo{};
                    std::memcpy(dubo.baseColor, mat.base_color, sizeof(dubo.baseColor));
                    std::memcpy(dubo.topColor, mat.top_color, sizeof(dubo.topColor));
                    dubo.uvScale[0] = (mat.uv_scale[0] != 0.0f) ? mat.uv_scale[0] : 1.0f;
                    dubo.uvScale[1] = (mat.uv_scale[1] != 0.0f) ? mat.uv_scale[1] : 1.0f;
                    bool hasTex = (mat.albedo_tex_id >= 0 && static_cast<size_t>(mat.albedo_tex_id) < app.scene.texHandles.size() &&
                                   app.scene.texHandles[mat.albedo_tex_id] != app.ui.whiteTex);
                    dubo.flags[0] = hasTex ? 1u : 0u;
                    dubo.flags[1] = mat.flags;
                    dkCmdBufPushConstants(cmd, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(dubo), &dubo);
                    DkResHandle handle = hasTex ? app.scene.texHandles[mat.albedo_tex_id] : app.ui.whiteTex;
                    if (handle != lastTex) {
                        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, handle);
                        lastTex = handle;
                    }
                    lastMatId = matId;
                }
                const auto& mesh = app.scene.meshes[meshId];
                dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, mesh.idx_count, count, mesh.idx_offset, static_cast<int32_t>(mesh.vtx_offset), firstOut);
                drawn += count;
                drawCalls++;
                tris += static_cast<uint64_t>(mesh.idx_count / 3) * count;
            }
        };

        const bool distCull = (app.scene.kind == SceneKind::Level0);
        static std::vector<uint32_t> opaqueList;
        opaqueList.clear();
        opaqueList.reserve(2048);

        auto testInstance = [&](uint32_t idx) {
            const auto& inst = app.scene.instances[idx];
            if (app.settings.frustumCull && !frustum.intersectsAABB(inst.world_aabb_min, inst.world_aabb_max)) {
                return;
            }
            if (distCull) {
                float dx = std::max({inst.world_aabb_min[0] - camPos.x, 0.0f, camPos.x - inst.world_aabb_max[0]});
                float dy = std::max({inst.world_aabb_min[1] - camPos.y, 0.0f, camPos.y - inst.world_aabb_max[1]});
                float dz = std::max({inst.world_aabb_min[2] - camPos.z, 0.0f, camPos.z - inst.world_aabb_max[2]});
                float nearDist2 = dx * dx + dy * dy + dz * dz;
                float ex = inst.world_aabb_max[0] - inst.world_aabb_min[0];
                float ey = inst.world_aabb_max[1] - inst.world_aabb_min[1];
                float ez = inst.world_aabb_max[2] - inst.world_aabb_min[2];
                float sz = std::max({ex, ey, ez});
                const float tinyCull  = std::min(rd * 0.34f, 115.0f);
                const float smallCull = std::min(rd * 0.54f, 195.0f);
                const float medCull   = rd * 0.86f;
                if ((sz < 2.6f && nearDist2 > tinyCull * tinyCull) ||
                    (sz < 6.0f && nearDist2 > smallCull * smallCull) ||
                    (sz < 18.0f && nearDist2 > medCull * medCull) ||
                    (nearDist2 > rd * rd)) {
                    return;
                }
            }
            if (app.scene.mats[inst.mat_id].flags & pksc::kMatFlagTransparent) {
                transparentList.push_back(idx);
            } else {
                opaqueList.push_back(idx);
            }
        };

        if (app.scene.renderGrid.built) {
            app.scene.renderGrid.queryVisible(frustum, app.settings.frustumCull, camPos, distCull ? rd : 0.0f, testInstance);
        } else {
            for (uint32_t i = 0; i < app.scene.instances.size(); ++i) testInstance(i);
        }
        drawBatchedList(opaqueList);
        culled = static_cast<uint32_t>(app.scene.instances.size()) - drawn - static_cast<uint32_t>(transparentList.size());

        // ---------- Pass 2b: 3D World FX & Real 3D PEAK Item / Scout Hand Models ----------
        if ((app.scene.kind == SceneKind::Level0 || app.scene.kind == SceneKind::Airport) && app.worldFx.ready) {
            bool itemBufBound = false;
            auto bindFxBufs = [&](bool useItems) {
                if (useItems && app.worldFx.itemsLoaded) {
                    if (!itemBufBound) {
                        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.worldFx.itemVtxMem), dkMemBlockGetSize(app.worldFx.itemVtxMem));
                        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.worldFx.itemIdxMem));
                        itemBufBound = true;
                    }
                } else {
                    if (itemBufBound) {
                        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.worldFx.vtxMem), dkMemBlockGetSize(app.worldFx.vtxMem));
                        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.worldFx.idxMem));
                        itemBufBound = false;
                    }
                }
            };
            dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.worldFx.vtxMem), dkMemBlockGetSize(app.worldFx.vtxMem));
            dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.worldFx.idxMem));
            dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, app.ui.whiteTex);
            lastTex = app.ui.whiteTex;

            auto drawFx = [&](const m3d::Mat4& model, float r, float g, float b, bool emissive, bool pyramid) {
                if (instWrite >= kMaxInstPerFrame) return;
                bindFxBufs(false);
                uint32_t fi = instWrite++;
                std::memcpy(instPtr + fi * 16, model.m, 64);
                DrawUBO dubo{};
                dubo.baseColor[0] = r; dubo.baseColor[1] = g; dubo.baseColor[2] = b; dubo.baseColor[3] = 1.0f;
                dubo.uvScale[0] = 1.0f; dubo.uvScale[1] = 1.0f;
                dubo.flags[0] = 0u;
                dubo.flags[1] = emissive ? 64u : 0u;
                dkCmdBufPushConstants(cmd, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(dubo), &dubo);
                dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles,
                                    pyramid ? app.worldFx.pyrIdxCnt : app.worldFx.boxIdxCnt,
                                    1, pyramid ? app.worldFx.pyrIdxOff : app.worldFx.boxIdxOff, 0, fi);
            };

            auto drawRealItem = [&](uint32_t slotId, const m3d::Mat4& model, float r, float g, float b, bool emissive) -> bool {
                if (!app.worldFx.itemsLoaded || slotId >= pkit::kMaxSlots || !app.worldFx.itemValid[slotId]) return false;
                if (instWrite >= kMaxInstPerFrame) return true;
                bindFxBufs(true);
                uint32_t fi = instWrite++;
                std::memcpy(instPtr + fi * 16, model.m, 64);
                const auto& d = app.worldFx.itemDescs[slotId];
                DrawUBO dubo{};
                dubo.baseColor[0] = r; dubo.baseColor[1] = g; dubo.baseColor[2] = b; dubo.baseColor[3] = 1.0f;
                dubo.uvScale[0] = 1.0f; dubo.uvScale[1] = 1.0f;
                dubo.flags[0] = 0u;
                dubo.flags[1] = emissive ? 64u : 0u;
                dkCmdBufPushConstants(cmd, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(dubo), &dubo);
                dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, d.idx_count, 1, d.idx_offset, static_cast<int32_t>(d.vtx_offset), fi);
                return true;
            };

            const float t = app.stateTime;
            if (app.scene.kind == SceneKind::Level0) {
                // Lit campfire flames, rising ember sparks & tall smoke beacon column
                for (const auto& cf : app.world.campfires) {
                    if (!cf.lit) {
                        // Faint cool beacon ring on unlit campfires when within 120m so checkpoints are readable
                        m3d::Vec3 d = cf.pos - camPos;
                        if (m3d::dot(d, d) < 120.0f * 120.0f) {
                            float ph = std::fmod(t * 0.35f, 1.0f);
                            drawFx(fx::WorldFxMeshes::makeTRS({cf.pos.x, cf.pos.y + 1.2f + ph * 8.0f, cf.pos.z}, t * 0.7f, {0.55f + ph * 0.8f, 0.55f, 0.55f + ph * 0.8f}), 0.74f, 0.78f, 0.80f, false, false);
                        }
                        continue;
                    }
                    float fl = 0.85f + 0.25f * std::sin(t * 14.0f);
                    drawFx(fx::WorldFxMeshes::makeTRS({cf.pos.x, cf.pos.y + 0.2f, cf.pos.z}, t * 1.8f, {0.95f, 1.55f * fl, 0.95f}), 1.0f, 0.36f, 0.05f, true, true);
                    drawFx(fx::WorldFxMeshes::makeTRS({cf.pos.x, cf.pos.y + 0.3f, cf.pos.z}, -t * 2.5f, {0.55f, 1.15f * fl, 0.55f}), 1.0f, 0.82f, 0.18f, true, true);
                    for (int e = 0; e < 3; ++e) {
                        float ph = std::fmod(t * 0.9f + e * 0.33f, 1.0f);
                        float ex = cf.pos.x + std::sin(t * 3.0f + e * 2.1f) * 0.45f;
                        float ez = cf.pos.z + std::cos(t * 2.7f + e * 1.9f) * 0.45f;
                        drawFx(fx::WorldFxMeshes::makeTRS({ex, cf.pos.y + 0.6f + ph * 3.2f, ez}, t * 4.0f, {0.10f, 0.10f, 0.10f}), 1.0f, 0.65f, 0.12f, true, false);
                    }
                    // Rising campfire smoke puffs visible from afar
                    for (int s = 0; s < 4; ++s) {
                        float ph = std::fmod(t * 0.22f + s * 0.25f, 1.0f);
                        float sx = cf.pos.x + std::sin(t * 0.8f + s * 1.7f) * (0.4f + ph * 1.8f);
                        float sz = cf.pos.z + std::cos(t * 0.7f + s * 1.4f) * (0.4f + ph * 1.8f);
                        float szS = 0.65f + ph * 2.2f;
                        drawFx(fx::WorldFxMeshes::makeTRS({sx, cf.pos.y + 2.0f + ph * 24.0f, sz}, t * 0.6f + s, {szS, szS * 0.75f, szS}), 0.62f, 0.64f, 0.66f, false, false);
                    }
                }
                // Nearby real hazard VFX cues (Volcanic Geyser steam plumes & Poison Spore motes)
                for (const auto& hz : app.world.hazards) {
                    m3d::Vec3 d = hz.pos - camPos;
                    float d2 = m3d::dot(d, d);
                    if (hz.kind == pkwo::kHazardGeyser && d2 < 60.0f * 60.0f) {
                        for (int p = 0; p < 2; ++p) {
                            float ph = std::fmod(t * 1.15f + p * 0.5f + hz.pos.x * 0.13f, 1.0f);
                            float sc = 0.45f + ph * 1.25f;
                            drawFx(fx::WorldFxMeshes::makeTRS({hz.pos.x, hz.pos.y + 0.4f + ph * 7.5f, hz.pos.z}, t * 2.0f + p, {sc, sc * 1.2f, sc}), 0.86f, 0.90f, 0.92f, true, false);
                        }
                    } else if (hz.kind == pkwo::kHazardPoisonSpore && d2 < 32.0f * 32.0f) {
                        float ph = std::fmod(t * 0.7f + hz.pos.z * 0.17f, 1.0f);
                        float ox = std::sin(t * 2.3f + hz.pos.x) * 0.55f;
                        float oz = std::cos(t * 2.1f + hz.pos.z) * 0.55f;
                        drawFx(fx::WorldFxMeshes::makeTRS({hz.pos.x + ox, hz.pos.y + 0.5f + ph * 2.4f, hz.pos.z + oz}, t * 3.0f, {0.22f, 0.22f, 0.22f}), 0.68f, 0.26f, 0.94f, true, false);
                    }
                }
                // Deployed climbable ropes (anchor knot + hanging braided rope line)
                for (const auto& r : app.survival.ropes) {
                    drawFx(fx::WorldFxMeshes::makeTRS(r.topPos, 0.0f, {0.36f, 0.26f, 0.36f}), 0.48f, 0.38f, 0.22f, false, false);
                    drawFx(fx::WorldFxMeshes::makeTRS({r.topPos.x, r.topPos.y - r.length * 0.5f, r.topPos.z}, 0.0f, {0.14f, r.length, 0.14f}), 0.62f, 0.48f, 0.26f, false, false);
                }
                // Placed piton spikes
                for (const auto& pit : app.survival.pitons) {
                    drawFx(fx::WorldFxMeshes::makeTRS(pit.pos, 0.0f, {0.18f, 0.18f, 0.48f}), 0.72f, 0.76f, 0.82f, false, false);
                }
                // Burning Signal Flares (real 3D flare mesh + flickering flame + rising red smoke)
                for (const auto& fl : app.survival.flares) {
                    m3d::Mat4 fm = fx::WorldFxMeshes::makeTRS(fl.pos, 0.0f, {0.42f, 0.42f, 0.42f});
                    if (!drawRealItem(static_cast<uint32_t>(game::ItemId::Flare), fm, 0.85f, 0.12f, 0.10f, false)) {
                        drawFx(fx::WorldFxMeshes::makeTRS(fl.pos, 0.0f, {0.14f, 0.42f, 0.14f}), 0.85f, 0.12f, 0.10f, false, false);
                    }
                    float fsc = 0.85f + 0.25f * std::sin(t * 22.0f);
                    drawFx(fx::WorldFxMeshes::makeTRS({fl.pos.x, fl.pos.y + 0.22f, fl.pos.z}, t * 5.0f, {0.28f * fsc, 0.65f * fsc, 0.28f * fsc}), 1.0f, 0.18f, 0.12f, true, true);
                    for (int s = 0; s < 3; ++s) {
                        float ph = std::fmod(t * 0.55f + s * 0.33f, 1.0f);
                        drawFx(fx::WorldFxMeshes::makeTRS({fl.pos.x + std::sin(t + s) * 0.3f, fl.pos.y + 0.8f + ph * 5.5f, fl.pos.z}, t, {0.35f + ph * 0.8f, 0.35f + ph * 0.6f, 0.35f + ph * 0.8f}), 0.92f, 0.24f, 0.20f, true, false);
                    }
                }
                // Physical 3D World Items (resting inside open suitcases or on ground; pop-out arc when lid opens, highlight when aimed!)
                for (size_t diIdx = 0; diIdx < app.survival.droppedItems.size(); ++diIdx) {
                    const auto& di = app.survival.droppedItems[diIdx];
                    const auto& def = game::getItemDef(di.id);
                    bool aimed = (static_cast<int>(diIdx) == app.survival.nearDroppedIdx);
                    float popArc = (di.popTimer > 0.0f) ? (std::sin((di.popTimer / 0.36f) * 3.14159265f) * 0.32f) : 0.0f;
                    float sc = aimed ? 0.48f : 0.42f;
                    float by = di.pos.y + 0.16f + popArc;
                    float cr = aimed ? std::min(1.0f, def.color[0] * 1.35f + 0.12f) : def.color[0];
                    float cg = aimed ? std::min(1.0f, def.color[1] * 1.35f + 0.12f) : def.color[1];
                    float cb = aimed ? std::min(1.0f, def.color[2] * 1.35f + 0.12f) : def.color[2];
                    m3d::Mat4 dm = fx::WorldFxMeshes::makeTRS({di.pos.x, by, di.pos.z}, di.restYaw, {sc, sc, sc});
                    if (!drawRealItem(static_cast<uint32_t>(di.id), dm, cr, cg, cb, false)) {
                        drawFx(fx::WorldFxMeshes::makeTRS({di.pos.x, by, di.pos.z}, di.restYaw, {sc * 0.85f, sc * 0.65f, sc * 0.85f}), cr, cg, cb, false, false);
                    }
                }
                // Summit Peak Rescue Beacon (visible gold-crimson diamond pillar at the summit!)
                drawFx(fx::WorldFxMeshes::makeTRS({app.world.peakPos.x, app.world.peakPos.y + 4.5f, app.world.peakPos.z}, t * 0.8f, {1.8f, 9.0f, 1.8f}), 1.0f, 0.78f, 0.24f, true, true);
            }

            // First-person held item / real 3D Chubby Hand climbing hands (depth test off -> never clips into walls!)
            if (app.state == AppState::Playing && app.overlay == Overlay::None) {
                DkDepthStencilState dsFp; dkDepthStencilStateDefaults(&dsFp);
                dsFp.depthTestEnable = false; dsFp.depthWriteEnable = false;
                dkCmdBufBindDepthStencilState(cmd, &dsFp);
                float hb = std::sin(app.player.walkBobPhase) * 0.018f;
                if (app.player.climbing) {
                    // Two real 3D PEAK Chubby Hands grabbing the rock/climbing wall, tinted with Scout skin!
                    const auto& skin = save::getScoutSkin(app.profile.skinIdx);
                    float lBob = std::sin(app.player.walkBobPhase) * 0.06f;
                    m3d::Vec3 lh = camPos + forward * 0.56f - camRight * 0.26f + camUp * (-0.16f + lBob);
                    m3d::Vec3 rh = camPos + forward * 0.56f + camRight * 0.26f + camUp * (-0.16f - lBob);
                    m3d::Vec3 negR = {-camRight.x, -camRight.y, -camRight.z};
                    m3d::Mat4 lm = fx::WorldFxMeshes::makeBasis(lh, negR, camUp, forward, {0.22f, 0.22f, 0.22f});
                    m3d::Mat4 rm = fx::WorldFxMeshes::makeBasis(rh, camRight, camUp, forward, {0.22f, 0.22f, 0.22f});
                    // Disable backface culling briefly for mirrored left hand
                    DkRasterizerState rastHand; dkRasterizerStateDefaults(&rastHand);
                    rastHand.frontFace = DkFrontFace_CW;
                    rastHand.cullMode = DkFace_None;
                    dkCmdBufBindRasterizerState(cmd, &rastHand);
                    if (!drawRealItem(pkit::kSlotHand, lm, skin.rgb[0], skin.rgb[1], skin.rgb[2], false)) {
                        drawFx(fx::WorldFxMeshes::makeBasis(lh, camRight, camUp, forward, {0.11f, 0.14f, 0.18f}), skin.rgb[0], skin.rgb[1], skin.rgb[2], false, false);
                    }
                    if (!drawRealItem(pkit::kSlotHand, rm, skin.rgb[0], skin.rgb[1], skin.rgb[2], false)) {
                        drawFx(fx::WorldFxMeshes::makeBasis(rh, camRight, camUp, forward, {0.11f, 0.14f, 0.18f}), skin.rgb[0], skin.rgb[1], skin.rgb[2], false, false);
                    }
                    DkRasterizerState rastBack; dkRasterizerStateDefaults(&rastBack);
                    rastBack.frontFace = DkFrontFace_CW;
                    rastBack.cullMode = DkFace_Back;
                    dkCmdBufBindRasterizerState(cmd, &rastBack);
                } else if (app.scene.kind == SceneKind::Level0) {
                    game::ItemId held = app.survival.slots[app.survival.activeSlot];
                    if (held != game::ItemId::None) {
                        const auto& def = game::getItemDef(held);
                        uint32_t sid = static_cast<uint32_t>(held);
                        float swing = std::sin(app.itemUseAnim * 3.14159265f);
                        m3d::Vec3 hp = camPos + forward * (0.58f - swing * 0.14f)
                                              + camRight * (0.28f - swing * 0.16f)
                                              + camUp * (-0.23f + hb + swing * 0.12f);
                        bool glow = (held == game::ItemId::Lantern && app.survival.lanternOn);
                        float hr = glow ? 1.0f : (app.worldFx.itemsLoaded && app.worldFx.itemValid[sid] ? app.worldFx.itemDescs[sid].base_color[0] : def.color[0]);
                        float hg = glow ? 0.76f : (app.worldFx.itemsLoaded && app.worldFx.itemValid[sid] ? app.worldFx.itemDescs[sid].base_color[1] : def.color[1]);
                        float hbCol = glow ? 0.32f : (app.worldFx.itemsLoaded && app.worldFx.itemValid[sid] ? app.worldFx.itemDescs[sid].base_color[2] : def.color[2]);
                        m3d::Mat4 hm = fx::WorldFxMeshes::makeBasis(hp, camRight, camUp, forward, {0.26f, 0.26f, 0.26f});
                        if (!drawRealItem(sid, hm, hr, hg, hbCol, glow)) {
                            drawFx(fx::WorldFxMeshes::makeBasis(hp, camRight, camUp, forward, {0.13f, 0.17f, 0.13f}),
                                   hr, hg, hbCol, glow, held == game::ItemId::Flare);
                        }
                    }
                }
                dkCmdBufBindDepthStencilState(cmd, &ds);
            }
            // Restore scene vertex/index buffers for transparent pass
            dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.scene.vtxMem), dkMemBlockGetSize(app.scene.vtxMem));
            dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.scene.idxMem));
        }

        if (!transparentList.empty()) {
            DkDepthStencilState dsTrans; dkDepthStencilStateDefaults(&dsTrans); dsTrans.depthWriteEnable = false;
            dkCmdBufBindDepthStencilState(cmd, &dsTrans);
            DkColorState csTrans; dkColorStateDefaults(&csTrans); dkColorStateSetBlendEnable(&csTrans, 0, true);
            dkCmdBufBindColorState(cmd, &csTrans);
            DkBlendState bs; dkBlendStateDefaults(&bs);
            dkCmdBufBindBlendState(cmd, 0, &bs);
            drawBatchedList(transparentList);
        }
    }

    // ---------- 2D Data-Driven Unity UI + SDF Font Pass ----------
    if (!app.ui.verts.empty()) {
        std::memcpy(dkMemBlockGetCpuAddr(app.uiVtxMem[slot]),
                    app.ui.verts.data(),
                    app.ui.verts.size() * sizeof(ui::UiVertex));

        DkShader const* uiShaders[2] = {&app.uiVsh, &app.uiFsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, uiShaders, 2);

        DkRasterizerState rast; dkRasterizerStateDefaults(&rast);
        rast.frontFace = DkFrontFace_CW;
        rast.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &rast);
        DkMultisampleState ms; dkMultisampleStateDefaults(&ms);
        dkCmdBufBindMultisampleState(cmd, &ms);
        DkDepthStencilState dsUi; dkDepthStencilStateDefaults(&dsUi);
        dsUi.depthTestEnable = false; dsUi.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(cmd, &dsUi);
        DkColorState csUi; dkColorStateDefaults(&csUi); dkColorStateSetBlendEnable(&csUi, 0, true);
        dkCmdBufBindColorState(cmd, &csUi);
        DkBlendState bsUi; dkBlendStateDefaults(&bsUi);
        dkCmdBufBindBlendState(cmd, 0, &bsUi);
        DkColorWriteState cws; dkColorWriteStateDefaults(&cws);
        dkCmdBufBindColorWriteState(cmd, &cws);

        DkVtxAttribState uiAttribs[4] = {
            {0, 0, offsetof(ui::UiVertex, x),    DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(ui::UiVertex, u),    DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(ui::UiVertex, r),    DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(ui::UiVertex, mode), DkVtxAttribSize_1x32, DkVtxAttribType_Float, 0},
        };
        DkVtxBufferState uiVbuf = {sizeof(ui::UiVertex), 0};
        dkCmdBufBindVtxAttribState(cmd, uiAttribs, 4);
        dkCmdBufBindVtxBufferState(cmd, &uiVbuf, 1);
        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.uiVtxMem[slot]), dkMemBlockGetSize(app.uiVtxMem[slot]));

        uint8_t curSt = 255;
        for (const auto& b : app.ui.batches) {
            if (b.stencilMode != curSt) {
                curSt = b.stencilMode;
                DkDepthStencilState dsBatch; dkDepthStencilStateDefaults(&dsBatch);
                dsBatch.depthTestEnable = false;
                dsBatch.depthWriteEnable = false;
                if (curSt == 1) {
                    // Unity Mask write: stamp ref=1 inside Panel's SDF-cutout rounded rect
                    dsBatch.stencilTestEnable = true;
                    dsBatch.stencilFrontCompareOp = DkCompareOp_Always;
                    dsBatch.stencilBackCompareOp = DkCompareOp_Always;
                    dsBatch.stencilFrontPassOp = DkStencilOp_Replace;
                    dsBatch.stencilBackPassOp = DkStencilOp_Replace;
                    dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, 0xFF, 1, 0xFF);
                } else if (curSt == 2) {
                    // Unity Mask test: clip children cleanly to stencil == 1
                    dsBatch.stencilTestEnable = true;
                    dsBatch.stencilFrontCompareOp = DkCompareOp_Equal;
                    dsBatch.stencilBackCompareOp = DkCompareOp_Equal;
                    dsBatch.stencilFrontPassOp = DkStencilOp_Keep;
                    dsBatch.stencilBackPassOp = DkStencilOp_Keep;
                    dkCmdBufSetStencil(cmd, DkFace_FrontAndBack, 0x00, 1, 0xFF);
                }
                dkCmdBufBindDepthStencilState(cmd, &dsBatch);
            }
            dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, b.tex);
            dkCmdBufDraw(cmd, DkPrimitive_Triangles, b.vertCount, 1, b.firstVert, 0);
        }
    }

    dkCmdBufBarrier(cmd, DkBarrier_Fragments, 0);
    dkCmdBufDiscardDepthStencil(cmd);
    dkCmdBufSignalFence(cmd, &app.frameFences[slot], false);
    app.fenceSubmitted[slot] = true;
    DkCmdList list = dkCmdBufFinishList(cmd);
    dkQueueSubmitCommands(app.queue, list);
    dkQueuePresentImage(app.queue, app.swapchain, slot);

    app.lastDrawn = drawn;
    app.lastDrawCalls = drawCalls;
    app.lastCulled = culled;
    app.lastTris = tris;
    app.lastFrameMs = dt * 1000.0f;
    if (!app.loggedFirstFrame) {
        app.loggedFirstFrame = true;
        logSnapshot(app, "FIRST_FRAME");
    }
}

void updateInputAndState(App& app, float dt, u64 kDown, u64 kHeld, float lx, float ly, float rx, float ry) {
    app.stateTime += dt;

    if (app.state == AppState::Loading) {
        app.loadingFrames++;
        if (app.loadingFrames >= 2) executePendingSceneLoad(app);
        return;
    }

    if (app.state == AppState::Pretitle) {
        if (!app.pretitleSfxPlayed) {
            app.pretitleSfxPlayed = true;
            app.audio.playSfx(audio::kSfxPretitle, 0.85f);
        }
        bool skip = (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus | HidNpadButton_X)) != 0;
        if (skip || app.stateTime >= 8.0f) {
            if (skip) app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            AppState target = app.settings.firstLaunchDone ? AppState::Title : AppState::FirstTimeSetup;
            startSceneTransition(app, SceneKind::Title, target, "LOADING PEAK", "Preparing Beach...");
        }
        return;
    }

    int dy = 0, dx = 0;
    readNav(kDown, ly, lx, dt, app.navRepeatTimer, dy, dx);

    if (app.overlay == Overlay::Backpack) {
        if (dx != 0) {
            app.backpackCursor = (app.backpackCursor + dx + 4) % 4;
            app.audio.playSfx(audio::kSfxUiHover, 0.65f);
        }
        if (kDown & HidNpadButton_A) {
            app.survival.swapWithBackpack(app.backpackCursor);
            app.audio.playSfx(audio::kSfxItemEquip, 0.85f);
        }
        if (kDown & (HidNpadButton_B | HidNpadButton_Down | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.7f);
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::SummitVictory) {
        if (kDown & HidNpadButton_A) {
            app.audio.playSfx(audio::kSfxUiClick, 0.8f);
            startSceneTransition(app, SceneKind::Airport, AppState::Playing, "AIRPORT", "Returning to Terminal...");
        } else if (kDown & HidNpadButton_B) {
            app.audio.playSfx(audio::kSfxUiClick, 0.7f);
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::OfflineModal) {
        if (kDown & (HidNpadButton_A | HidNpadButton_B)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Credits) {
        if (ly > 0.25f || (kHeld & HidNpadButton_Up)) app.creditsScroll = std::max(0.0f, app.creditsScroll - 180.0f * dt);
        if (ly < -0.25f || (kHeld & HidNpadButton_Down)) app.creditsScroll = std::min(320.0f, app.creditsScroll + 180.0f * dt);
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Passport) {
        if (dx != 0) {
            app.profile.skinIdx = (app.profile.skinIdx + dx + save::kScoutSkinCount) % save::kScoutSkinCount;
            app.profile.save();
            app.audio.playSfx(audio::kSfxUiHover, 0.72f, 1.05f);
        }
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = app.overlayReturn;
        }
        return;
    }

    if (app.overlay == Overlay::Controls) {
        if (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = app.overlayReturn;
        }
        return;
    }

    if (app.overlay == Overlay::Settings) {
        if (dy != 0) {
            app.settingsCursor = (app.settingsCursor + dy + 12) % 12;
            app.audio.playSfx(audio::kSfxUiHover, 0.65f);
        }
        if (dx != 0) {
            app.audio.playSfx(audio::kSfxUiHover, 0.65f, 1.08f);
            switch (app.settingsCursor) {
                case 0: app.settings.sensitivity = std::clamp(app.settings.sensitivity + dx * 0.1f, 0.4f, 2.5f); break;
                case 1: app.settings.invertY = !app.settings.invertY; break;
                case 2: app.settings.invertX = !app.settings.invertX; break;
                case 3: app.settings.fov = std::clamp(app.settings.fov + dx * 5.0f, 55.0f, 95.0f); break;
                case 4: app.settings.renderDistance = std::clamp(app.settings.renderDistance + dx * 25.0f, 150.0f, 700.0f); break;
                case 5: app.settings.shadowQuality = std::clamp(app.settings.shadowQuality + dx, 0, 3); break;
                case 6: app.settings.masterVolume = std::clamp(app.settings.masterVolume + dx * 0.1f, 0.0f, 1.0f); break;
                case 7: app.settings.jumpToClimb = !app.settings.jumpToClimb; break;
                case 8: app.settings.frustumCull = !app.settings.frustumCull; break;
                case 9: app.settings.showPerfHud = !app.settings.showPerfHud; break;
                default: break;
            }
        }
        if (kDown & HidNpadButton_A) {
            app.audio.playSfx(audio::kSfxUiClick, 0.8f);
            if (app.settingsCursor == 1) app.settings.invertY = !app.settings.invertY;
            else if (app.settingsCursor == 2) app.settings.invertX = !app.settings.invertX;
            else if (app.settingsCursor == 5) app.settings.shadowQuality = (app.settings.shadowQuality + 1) % 4;
            else if (app.settingsCursor == 7) app.settings.jumpToClimb = !app.settings.jumpToClimb;
            else if (app.settingsCursor == 8) app.settings.frustumCull = !app.settings.frustumCull;
            else if (app.settingsCursor == 9) app.settings.showPerfHud = !app.settings.showPerfHud;
            else if (app.settingsCursor == 10) {
                app.settings.firstLaunchDone = false;
                app.settings.save();
                app.overlay = Overlay::None;
                app.state = AppState::FirstTimeSetup;
                return;
            } else if (app.settingsCursor == 11) {
                app.settings.save();
                app.overlay = app.overlayReturn;
                return;
            }
        }
        if (kDown & HidNpadButton_B) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.settings.save();
            app.overlay = app.overlayReturn;
        }
        return;
    }

    if (app.overlay == Overlay::BoardingPass) {
        if (dx != 0) {
            int next = std::clamp(app.boardingAscent + dx, -1, 7);
            if (next != app.boardingAscent) {
                app.boardingAscent = next;
                app.audio.playSfx(audio::kSfxUiHover, 0.75f);
            }
        }
        if (dy != 0 && app.availableIslands.size() > 1) {
            int n = static_cast<int>(app.availableIslands.size());
            app.selectedIslandPos = (app.selectedIslandPos + dy + n) % n;
            app.audio.playSfx(audio::kSfxUiHover, 0.75f, 1.06f);
        }
        if (kDown & HidNpadButton_A) {
            app.player.currentAscent = app.boardingAscent;
            app.activeIslandIdx = app.availableIslands.empty() ? 0
                : app.availableIslands[std::clamp(app.selectedIslandPos, 0, static_cast<int>(app.availableIslands.size()) - 1)];
            app.pendingLoadQuicksave = false;
            app.audio.playSfx(audio::kSfxBoardingStart, 0.95f);
            char sub[64];
            std::snprintf(sub, sizeof(sub), "Flying to Island Level_%d...", app.activeIslandIdx);
            startSceneTransition(app, SceneKind::Level0, AppState::Playing, "BOARDING FLIGHT", sub);
            return;
        }
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Pause) {
        if (dy != 0) {
            app.pauseCursor = (app.pauseCursor + dy + 8) % 8;
            app.audio.playSfx(audio::kSfxUiHover, 0.65f);
        }
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.75f);
            app.overlay = Overlay::None;
            return;
        }
        if (kDown & HidNpadButton_A) {
            app.audio.playSfx(audio::kSfxUiClick, 0.8f);
            switch (app.pauseCursor) {
                case 0: app.overlay = Overlay::None; break;
                case 1: app.overlayReturn = Overlay::Pause; app.overlay = Overlay::Passport; break;
                case 2: app.settingsCursor = 0; app.overlayReturn = Overlay::Pause; app.overlay = Overlay::Settings; break;
                case 3: app.overlayReturn = Overlay::Pause; app.overlay = Overlay::Controls; break;
                case 4: app.player.flyMode = !app.player.flyMode; app.player.climbing = false; app.overlay = Overlay::None; break;
                case 5:
                    if (app.scene.kind == SceneKind::Level0) {
                        startSceneTransition(app, SceneKind::Airport, AppState::Playing, "AIRPORT", "Loading Terminal...");
                    } else {
                        app.activeIslandIdx = app.availableIslands.empty() ? 0 : app.availableIslands[0];
                        app.pendingLoadQuicksave = false;
                        startSceneTransition(app, SceneKind::Level0, AppState::Playing, "BOARDING FLIGHT", "Loading Level_0...");
                    }
                    break;
                case 6:
                    if (app.scene.kind == SceneKind::Level0) {
                        if (save::writeQuicksave(save::kQuicksavePath, app.activeIslandIdx, app.player.currentAscent,
                                                 app.player.feetPos, app.player.yaw, app.player.pitch, app.player.stamina,
                                                 app.survival, app.world)) {
                            writeLogLine("[SAVE] wrote quicksave.dat on exit to title");
                        }
                    }
                    startSceneTransition(app, SceneKind::Title, AppState::Title, "TITLE", "Loading Beach...");
                    break;
                case 7: app.shouldQuit = true; break;
            }
        }
        return;
    }

    if (app.state == AppState::FirstTimeSetup) {
        if (kDown & (HidNpadButton_A | HidNpadButton_Plus)) {
            app.audio.playSfx(audio::kSfxUiClick, 0.8f);
            app.settings.firstLaunchDone = true;
            app.settings.save();
            app.state = AppState::Title;
            app.titleCursor = 2;
        }
        return;
    }

    if (app.state == AppState::Title) {
        if ((kDown & HidNpadButton_Y) && app.quicksaveInfo.exists) {
            app.audio.playSfx(audio::kSfxBoardingStart, 0.9f);
            app.activeIslandIdx = app.quicksaveInfo.islandIdx;
            app.player.currentAscent = app.quicksaveInfo.ascent;
            app.pendingLoadQuicksave = true;
            char sub[64];
            std::snprintf(sub, sizeof(sub), "Resuming Island Level_%d...", app.activeIslandIdx);
            startSceneTransition(app, SceneKind::Level0, AppState::Playing, "RESUMING CLIMB", sub);
            return;
        }
        if (dy != 0) {
            app.titleCursor = (app.titleCursor + dy + 7) % 7;
            app.audio.playSfx(audio::kSfxUiHover, 0.7f);
        }
        if (kDown & HidNpadButton_A) {
            app.audio.playSfx(audio::kSfxUiClick, 0.85f);
            switch (app.titleCursor) {
                case 0:
                    app.modalTitle = "ONLINE DISABLED";
                    app.modalBody = "Switch offline build does not support online hosting.\nSelect PLAY OFFLINE to play solo!";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 1:
                    app.modalTitle = "ONLINE DISABLED";
                    app.modalBody = "Switch offline build does not support joining rooms.\nSelect PLAY OFFLINE to play solo!";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 2:
                    startSceneTransition(app, SceneKind::Airport, AppState::Playing,
                                         "AIRPORT", "Loading Terminal...");
                    break;
                case 3:
                    app.settingsCursor = 0;
                    app.overlayReturn = Overlay::None;
                    app.overlay = Overlay::Settings;
                    break;
                case 4:
                    app.creditsScroll = 0.0f;
                    app.overlay = Overlay::Credits;
                    break;
                case 5:
                    app.modalTitle = "PEAK DISCORD";
                    app.modalBody = "Join at discord.gg/peakgame\n(External browser disabled on Switch homebrew.)";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 6:
                    app.shouldQuit = true;
                    break;
            }
        }
        return;
    }

    if (app.state == AppState::Playing) {
        if (kDown & HidNpadButton_Plus) {
            app.pauseCursor = 0;
            app.overlay = Overlay::Pause;
            return;
        }
        updateGameplay(app, dt, kDown, kHeld, lx, ly, rx, ry);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    bool useSocket = (__nxlink_host.s_addr != 0);
    if (useSocket) {
        socketInitializeDefault();
        nxlinkStdio();
    }
    writeLogLine("=== PEAK-NX v0.3 (Data-Driven Unity UI + SDF) ===", true);

    if (R_FAILED(romfsInit())) {
        writeLogLine("[BOOT] ERROR: romfsInit failed");
        if (useSocket) socketExit();
        return 1;
    }

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    App app;
    app.settings.load();
    app.profile.load();
    app.quicksaveInfo = save::peekQuicksave();
    for (int i = 0; i <= 31; ++i) {
        char p[128];
        std::snprintf(p, sizeof(p), "%s/level%d.pkscn", kBaseDir, i);
        struct stat st{};
        if (stat(p, &st) == 0 && st.st_size > 1024) app.availableIslands.push_back(i);
    }
    if (app.availableIslands.empty()) app.availableIslands.push_back(0);

    // Read real Switch profile nickname for Boarding Pass (fallback: "SWITCH SCOUT")
    if (R_SUCCEEDED(accountInitialize(AccountServiceType_Application))) {
        AccountUid uid{};
        if (R_SUCCEEDED(accountGetPreselectedUser(&uid)) && accountUidIsValid(&uid)) {
            AccountProfile prof{};
            if (R_SUCCEEDED(accountGetProfile(&prof, uid))) {
                AccountProfileBase base{};
                if (R_SUCCEEDED(accountProfileGet(&prof, nullptr, &base)) && base.nickname[0] != '\0') {
                    std::string nick;
                    for (size_t i = 0; i < sizeof(base.nickname) && base.nickname[i] != '\0' && nick.size() < 16; ++i) {
                        unsigned char ch = static_cast<unsigned char>(base.nickname[i]);
                        if (ch >= 32 && ch <= 126) nick.push_back(static_cast<char>(ch >= 'a' && ch <= 'z' ? (ch - 32) : ch));
                    }
                    if (!nick.empty()) app.playerName = nick;
                }
                accountProfileClose(&prof);
            }
        }
        accountExit();
    }

    if (!initGraphics(app)) {
        writeLogLine("[BOOT] FATAL: initGraphics failed");
        shutdownGraphics(app);
        romfsExit();
        if (useSocket) socketExit();
        return 1;
    }

    if (app.audio.initHardware()) {
        if (app.audio.loadPack(kAudioPackPath)) {
            writeLogLine("[AUDIO] audout initialized & audio.pkau loaded");
        } else {
            writeLogLine("[AUDIO] WARN: audio.pkau not found on SD card");
        }
    } else {
        writeLogLine("[AUDIO] WARN: audoutInitialize failed");
    }

    app.state = AppState::Pretitle;
    app.stateTime = 0.0f;

    uint64_t prevTick = armGetSystemTick();
    app.windowStartTick = prevTick;
    const double tickFreq = static_cast<double>(armGetSystemTickFreq());

    while (appletMainLoop() && !app.shouldQuit) {
        uint64_t nowTick = armGetSystemTick();
        float dt = static_cast<float>((nowTick - prevTick) / tickFreq);
        dt = std::clamp(dt, 0.001f, 0.05f);
        prevTick = nowTick;

        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        u64 kHeld = padGetButtons(&pad);

        HidAnalogStickState ls = padGetStickPos(&pad, 0);
        HidAnalogStickState rs = padGetStickPos(&pad, 1);
        float lx = ls.x / 32767.0f, ly = ls.y / 32767.0f;
        float rx = rs.x / 32767.0f, ry = rs.y / 32767.0f;
        if (std::fabs(lx) < 0.14f) lx = 0.0f;
        if (std::fabs(ly) < 0.14f) ly = 0.0f;
        if (std::fabs(rx) < 0.14f) rx = 0.0f;
        if (std::fabs(ry) < 0.14f) ry = 0.0f;

        app.audio.masterVol = app.settings.masterVolume;
        updateInputAndState(app, dt, kDown, kHeld, lx, ly, rx, ry);
        app.audio.update();
        renderFrame(app, dt);

        app.framesInWindow++;
        double elapsed = (nowTick - app.windowStartTick) / tickFreq;
        if (elapsed >= 1.0) {
            app.lastFps = static_cast<float>(app.framesInWindow / elapsed);
            app.framesInWindow = 0;
            app.windowStartTick = nowTick;
            if (app.state == AppState::Playing) logSnapshot(app, "PERF");
        }
    }

    logSnapshot(app, "EXIT");
    app.audio.shutdown();
    shutdownGraphics(app);
    romfsExit();
    if (useSocket) socketExit();
    return 0;
}
