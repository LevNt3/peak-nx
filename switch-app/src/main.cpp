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
#include "math3d.h"
#include "settings.h"
#include "ui_renderer.h"
#include "collision.h"

namespace {

constexpr uint32_t kFbNum = 2;
constexpr uint32_t kFbWidth = 1280;
constexpr uint32_t kFbHeight = 720;
constexpr uint32_t kCodeMemSize = 256 * 1024;
constexpr uint32_t kUploadCmdSize = 64 * 1024;
constexpr uint32_t kDynCmdSliceSize = 16 * 1024 * 1024;
constexpr uint32_t kMaxImages = 2048;
constexpr uint32_t kMaxSamplers = 2; // 0 = linear repeat, 1 = nearest clamp (bitmap font)
constexpr uint32_t kSceneTexSlotBase = 16;
constexpr uint64_t kMaxImageVramBytes = 1536ULL * 1024ULL * 1024ULL;

constexpr const char* kBaseDir = "sdmc:/switch/peak-nx";
constexpr const char* kPerfLogPath = "sdmc:/switch/peak-nx/perf.log";
constexpr const char* kUiPackPath = "sdmc:/switch/peak-nx/ui.pkui";
constexpr const char* kTitleScenePath = "sdmc:/switch/peak-nx/title.pkscn";
constexpr const char* kAirportScenePath = "sdmc:/switch/peak-nx/airport.pkscn";
constexpr const char* kLevel0ScenePath = "sdmc:/switch/peak-nx/level0.pkscn";

// Canonical Unity coordinates from PEAK level1 (Title) and level3 (Airport)
// Title camera sits on the beach framing the crashed BINGBONG plane (19.19, 3.27, -370.74), ocean left, cliff right
constexpr m3d::Vec3 kTitleCamPos{28.50f, 5.40f, -396.50f};
constexpr float kTitleCamYaw = -0.33f;
constexpr float kTitleCamPitch = 0.02f;
constexpr m3d::Vec3 kAirportKioskPos{-0.42f, 1.45f, 102.43f};

struct alignas(16) FrameUBO {
    float viewProj[16];
    float sunDir[4];
    float eyePos[4];
};
static_assert(sizeof(FrameUBO) <= DK_UNIFORM_BUF_ALIGNMENT);

struct alignas(16) DrawUBO {
    float model[16];
    float baseColor[4];
    float uvScale[4];
    uint32_t flags[4]; // x=hasTex, y=matFlags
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

    uint64_t gpuBytes = 0;
    uint64_t cpuBytes = 0;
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
    float stamina = 1.0f;          // 0..1
    float outOfStamTimer = 0.0f;
    float sinceClimbJump = 1.0f;
    float sinceGrounded = 0.0f;
    bool nearKiosk = false;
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

    DkMemBlock codeMem = nullptr;
    uint32_t codeOffset = 0;
    DkShader vsh;
    DkShader fsh;
    DkShader uiVsh;
    DkShader uiFsh;

    DkMemBlock uploadCmdMem = nullptr;
    DkCmdBuf uploadCmd = nullptr;

    DkMemBlock dynCmdMem[kFbNum] = {};
    DkCmdBuf dynCmd[kFbNum] = {};
    DkMemBlock uiVtxMem[kFbNum] = {};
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
    DkImage fontTex;
    DkMemBlock fontTexMem = nullptr;
    DkMemBlock uiTexMem = nullptr;
    std::vector<DkImage> uiImages;

    ui::UiBatcher ui;
    UserSettings settings;
    SceneData scene;
    PlayerState player;

    // App / UI state machine
    AppState state = AppState::Pretitle;
    Overlay overlay = Overlay::None;
    Overlay overlayReturn = Overlay::None; // for Pause -> Settings -> Pause
    bool shouldQuit = false;

    float stateTime = 0.0f;
    float navRepeatTimer = 0.0f;

    // Menu cursors
    int setupCursor = 0;
    int titleCursor = 2; // default PLAY OFFLINE
    int settingsCursor = 0;
    int pauseCursor = 0;
    int boardingAscent = 0; // -1=Tenderfoot, 0=Peak, 1..7=Ascent 1..7
    float creditsScroll = 0.0f;

    // Offline modal message
    std::string modalTitle;
    std::string modalBody;

    // Deferred scene load (so the Loading screen actually renders 1+ frames before blocking I/O)
    SceneKind pendingScene = SceneKind::None;
    AppState pendingNextState = AppState::Title;
    std::string loadingTitle;
    std::string loadingSubtitle;
    int loadingFrames = 0;
    std::string missingAssetWarning;

    // Perf tracking
    bool loggedFirstFrame = false;
    uint64_t framesInWindow = 0;
    uint64_t windowStartTick = 0;
    float lastFps = 0.0f;
    float lastFrameMs = 0.0f;
    uint32_t lastDrawn = 0;
    uint32_t lastCulled = 0;
    uint64_t lastTris = 0;
};

void logSnapshot(const App& app, const char* tag) {
    char buf[384];
    std::snprintf(
        buf, sizeof(buf),
        "[%s] scene=%s cull=%d fps=%.1f ms=%.2f drawn=%u/%zu culled=%u tris=%llu gpu_mib=%.2f tex=%u(fail=%u)",
        tag,
        app.scene.name.c_str(),
        app.settings.frustumCull ? 1 : 0,
        app.lastFps,
        app.lastFrameMs,
        app.lastDrawn,
        app.scene.instances.size(),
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

bool uploadSingleRgba8(App& app, DkImage* outImg, DkMemBlock* outMem, uint32_t slot,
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

void loadUiTexturePack(App& app) {
    FILE* f = std::fopen(kUiPackPath, "rb");
    if (!f) {
        writeLogLine("[UI] ui.pkui not found; using procedural UI fallback");
        app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/ui.pkui (copy packed assets to SD!)";
        return;
    }
    struct PkuiHdr { char magic[4]; uint32_t ver, count, glyphCount; } hdr{};
    struct PkuiEntry { uint32_t id, w, h, off, sz, pad; };
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "PKUI", 4) != 0 ||
        (hdr.ver != 1 && hdr.ver != 2) || hdr.count == 0) {
        std::fclose(f);
        writeLogLine("[UI] WARN: invalid ui.pkui header");
        return;
    }
    std::vector<PkuiEntry> entries(hdr.count);
    if (std::fread(entries.data(), sizeof(PkuiEntry), hdr.count, f) != hdr.count) {
        std::fclose(f);
        return;
    }
    if (hdr.ver >= 2 && hdr.glyphCount == 95) {
        if (std::fread(app.ui.glyphs, sizeof(ui::GlyphDesc), 95, f) == 95) {
            app.ui.hasRealFont = true;
        }
    }

    std::vector<DkImageLayout> layouts(hdr.count);
    std::vector<uint64_t> offsets(hdr.count, 0);
    std::vector<bool> valid(hdr.count, false);
    uint64_t totalBytes = 0;
    uint32_t maxData = 0;

    for (uint32_t i = 0; i < hdr.count; ++i) {
        if (entries[i].id >= ui::kTexCount || entries[i].w == 0 || entries[i].h == 0) continue;
        DkImageLayoutMaker lm;
        dkImageLayoutMakerDefaults(&lm, app.device);
        lm.type = DkImageType_2D;
        lm.format = DkImageFormat_RGBA8_Unorm;
        lm.dimensions[0] = entries[i].w;
        lm.dimensions[1] = entries[i].h;
        lm.dimensions[2] = 1;
        lm.mipLevels = 1;
        dkImageLayoutInitialize(&layouts[i], &lm);
        uint64_t sz = dkImageLayoutGetSize(&layouts[i]);
        uint64_t al = dkImageLayoutGetAlignment(&layouts[i]);
        uint64_t off = alignUp64(totalBytes, al);
        offsets[i] = off;
        totalBytes = off + sz;
        maxData = std::max(maxData, entries[i].sz);
        valid[i] = true;
    }
    if (totalBytes == 0) {
        std::fclose(f);
        return;
    }

    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, static_cast<uint32_t>(alignUp64(totalBytes, DK_MEMBLOCK_ALIGNMENT)));
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    app.uiTexMem = dkMemBlockCreate(&mb);
    if (!app.uiTexMem) {
        std::fclose(f);
        return;
    }

    dkMemBlockMakerDefaults(&mb, app.device, alignUp(std::max<uint32_t>(maxData, DK_MEMBLOCK_ALIGNMENT), DK_MEMBLOCK_ALIGNMENT));
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
    DkMemBlock stage = dkMemBlockCreate(&mb);
    if (!stage) {
        std::fclose(f);
        return;
    }

    app.uiImages.resize(hdr.count);
    uint8_t* stageCpu = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(stage));
    DkGpuAddr stageGpu = dkMemBlockGetGpuAddr(stage);
    uint32_t loaded = 0;

    for (uint32_t i = 0; i < hdr.count; ++i) {
        if (!valid[i]) continue;
        std::fseek(f, entries[i].off, SEEK_SET);
        if (std::fread(stageCpu, 1, entries[i].sz, f) != entries[i].sz) continue;

        dkImageInitialize(&app.uiImages[i], &layouts[i], app.uiTexMem, static_cast<uint32_t>(offsets[i]));
        DkImageView iv;
        dkImageViewDefaults(&iv, &app.uiImages[i]);
        uint32_t slot = ui::kSlotUiBase + entries[i].id;
        dkImageDescriptorInitialize(&app.imgDescs[slot], &iv, false, false);

        beginUploadCmd(app);
        DkCopyBuf src = { stageGpu, 0, 0 };
        DkImageRect rect = { 0, 0, 0, entries[i].w, entries[i].h, 1 };
        dkCmdBufCopyBufferToImage(app.uploadCmd, &src, &iv, &rect, 0);
        dkCmdBufBarrier(app.uploadCmd, DkBarrier_Full,
                        DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
        submitUploadCmd(app);

        app.ui.uiTex[entries[i].id] = dkMakeTextureHandle(slot, 0);
        app.ui.uiTexW[entries[i].id] = entries[i].w;
        app.ui.uiTexH[entries[i].id] = entries[i].h;
        app.ui.hasUiTex[entries[i].id] = true;
        loaded++;
    }

    dkMemBlockDestroy(stage);
    std::fclose(f);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "[UI] loaded %u UI textures from ui.pkui", loaded);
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

    // Sampler 0: linear repeat (3D meshes & UI logos)
    DkSampler s0;
    dkSamplerDefaults(&s0);
    s0.minFilter = DkFilter_Linear;
    s0.magFilter = DkFilter_Linear;
    s0.mipFilter = DkMipFilter_None;
    dkSamplerDescriptorInitialize(&app.smpDescs[0], &s0);

    // Sampler 1: nearest clamp (crisp bitmap font)
    DkSampler s1;
    dkSamplerDefaults(&s1);
    s1.minFilter = DkFilter_Nearest;
    s1.magFilter = DkFilter_Nearest;
    s1.mipFilter = DkMipFilter_None;
    s1.wrapMode[0] = DkWrapMode_ClampToEdge;
    s1.wrapMode[1] = DkWrapMode_ClampToEdge;
    dkSamplerDescriptorInitialize(&app.smpDescs[1], &s1);

    // Slot 0: 1x1 white fallback texture
    uint32_t white = 0xFFFFFFFFu;
    if (!uploadSingleRgba8(app, &app.fallbackTex, &app.fallbackTexMem, ui::kSlotWhite, 1, 1, &white)) {
        return false;
    }
    app.ui.whiteTex = dkMakeTextureHandle(ui::kSlotWhite, 0);

    // Slot 1: 128x64 embedded bitmap font
    auto fontPixels = ui::buildFontAtlasRgba8();
    if (!uploadSingleRgba8(app, &app.fontTex, &app.fontTexMem, ui::kSlotFont, 128, 64, fontPixels.data())) {
        return false;
    }
    app.ui.fontTex = dkMakeTextureHandle(ui::kSlotFont, 1);

    // Slots 2..15: official PEAK UI textures from ui.pkui
    loadUiTexturePack(app);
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
    // Snap down onto floor cleanly if ground is just below spawn
    auto hit = app.scene.collider.raycast(
        {app.player.feetPos.x, app.player.feetPos.y + 1.5f, app.player.feetPos.z},
        {0.0f, -1.0f, 0.0f}, 12.0f);
    if (hit.hit) {
        app.player.feetPos.y = hit.point.y + 0.05f;
        app.player.grounded = true;
    }

    if (kind == SceneKind::Airport) {
        // Face down the Airport terminal toward the Gate Kiosk
        app.player.yaw = 0.175f;
        app.player.pitch = -0.04f;
    } else if (kind == SceneKind::Level0) {
        // Face inland/upward from the Shore beach toward the mountain
        app.player.yaw = 0.0f;
        app.player.pitch = 0.08f;
    } else {
        app.player.yaw = 0.0f;
        app.player.pitch = -0.18f;
    }
}

void buildTestScene(App& app) {
    destroyScene(app);
    app.scene.name = "builtin-test-mountain";
    app.scene.kind = SceneKind::TestMountain;
    app.scene.loaded = true;

    constexpr int N = 32;
    constexpr float span = 80.0f;
    std::vector<pksc::Vertex> verts;
    std::vector<uint32_t> idxs;
    verts.reserve((N + 1) * (N + 1));
    for (int z = 0; z <= N; ++z) {
        for (int x = 0; x <= N; ++x) {
            float fx = (static_cast<float>(x) / N - 0.5f) * span;
            float fz = (static_cast<float>(z) / N - 0.5f) * span;
            float r = std::sqrt(fx * fx + fz * fz);
            float h = 26.0f * std::exp(-r * r / 260.0f) + 2.2f * std::sin(fx * 0.35f) * std::cos(fz * 0.31f);
            verts.push_back({ {fx, h, fz}, {0.0f, 1.0f, 0.0f}, {fx * 0.1f, fz * 0.1f} });
        }
    }
    for (int z = 0; z < N; ++z) {
        for (int x = 0; x < N; ++x) {
            uint32_t a = z * (N + 1) + x, b = a + 1, c = a + (N + 1), d = c + 1;
            idxs.push_back(a); idxs.push_back(c); idxs.push_back(b);
            idxs.push_back(b); idxs.push_back(c); idxs.push_back(d);
        }
    }
    for (size_t i = 0; i < idxs.size(); i += 3) {
        auto& v0 = verts[idxs[i]]; auto& v1 = verts[idxs[i + 1]]; auto& v2 = verts[idxs[i + 2]];
        m3d::Vec3 p0{v0.pos[0], v0.pos[1], v0.pos[2]};
        m3d::Vec3 p1{v1.pos[0], v1.pos[1], v1.pos[2]};
        m3d::Vec3 p2{v2.pos[0], v2.pos[1], v2.pos[2]};
        m3d::Vec3 n = m3d::cross(p2 - p0, p1 - p0);
        for (uint32_t idx : {idxs[i], idxs[i + 1], idxs[i + 2]}) {
            verts[idx].normal[0] += n.x; verts[idx].normal[1] += n.y; verts[idx].normal[2] += n.z;
        }
    }
    for (auto& v : verts) {
        m3d::Vec3 n = m3d::normalize({v.normal[0], v.normal[1], v.normal[2]});
        v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
    }

    uint32_t vbytes = alignUp(static_cast<uint32_t>(verts.size() * sizeof(pksc::Vertex)), DK_MEMBLOCK_ALIGNMENT);
    uint32_t ibytes = alignUp(static_cast<uint32_t>(idxs.size() * sizeof(uint32_t)), DK_MEMBLOCK_ALIGNMENT);
    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, vbytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.vtxMem = dkMemBlockCreate(&mb);
    std::memcpy(dkMemBlockGetCpuAddr(app.scene.vtxMem), verts.data(), verts.size() * sizeof(pksc::Vertex));

    dkMemBlockMakerDefaults(&mb, app.device, ibytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.idxMem = dkMemBlockCreate(&mb);
    std::memcpy(dkMemBlockGetCpuAddr(app.scene.idxMem), idxs.data(), idxs.size() * sizeof(uint32_t));

    pksc::MeshDesc md{};
    md.vtx_count = static_cast<uint32_t>(verts.size());
    md.idx_count = static_cast<uint32_t>(idxs.size());
    md.aabb_min[0] = -40.0f; md.aabb_min[1] = -3.0f; md.aabb_min[2] = -40.0f;
    md.aabb_max[0] =  40.0f; md.aabb_max[1] = 28.0f; md.aabb_max[2] =  40.0f;
    app.scene.meshes.push_back(md);

    pksc::MatDesc mat{};
    mat.base_color[0] = 0.48f; mat.base_color[1] = 0.72f; mat.base_color[2] = 0.45f; mat.base_color[3] = 1.0f;
    mat.albedo_tex_id = -1;
    mat.uv_scale[0] = 1.0f; mat.uv_scale[1] = 1.0f;
    app.scene.mats.push_back(mat);

    pksc::InstanceDesc inst{};
    m3d::Mat4 id = m3d::Mat4::identity();
    std::memcpy(inst.world_mat, id.m, sizeof(id.m));
    std::memcpy(inst.world_aabb_min, md.aabb_min, sizeof(md.aabb_min));
    std::memcpy(inst.world_aabb_max, md.aabb_max, sizeof(md.aabb_max));
    app.scene.instances.push_back(inst);

    app.scene.spawnPos = {0.0f, 3.0f, -32.0f};
    app.scene.sceneMinY = -10.0f;
    app.scene.totalInstTris = idxs.size() / 3;
    app.scene.gpuBytes = vbytes + ibytes;
    app.scene.collider.build(
        static_cast<const pksc::Vertex*>(dkMemBlockGetCpuAddr(app.scene.vtxMem)),
        static_cast<const uint32_t*>(dkMemBlockGetCpuAddr(app.scene.idxMem)),
        &app.scene.meshes, &app.scene.mats, &app.scene.instances);
    setupPlayerForScene(app, SceneKind::TestMountain);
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
        writeLogLine("[LOAD] ERROR: invalid PKSC header");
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
    if (!app.scene.vtxMem) {
        std::fclose(f); destroyScene(app); return false;
    }
    std::fseek(f, hdr.vtx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.vtxMem), 1, hdr.vtx_blob_size, f);
    app.scene.gpuBytes += vbytes;

    dkMemBlockMakerDefaults(&mb, app.device, ibytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.idxMem = dkMemBlockCreate(&mb);
    if (!app.scene.idxMem) {
        std::fclose(f); destroyScene(app); return false;
    }
    std::fseek(f, hdr.idx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.idxMem), 1, hdr.idx_blob_size, f);
    app.scene.gpuBytes += ibytes;

    // Upload scene textures into descriptor slots [kSceneTexSlotBase .. kMaxImages-1]
    app.scene.texHandles.assign(hdr.tex_count, dkMakeTextureHandle(ui::kSlotWhite, 0));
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

void executePendingSceneLoad(App& app) {
    bool ok = false;
    if (app.pendingScene == SceneKind::Title) {
        ok = loadPkscScene(app, kTitleScenePath, "title", SceneKind::Title, false);
        if (!ok) {
            app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/title.pkscn";
            buildTestScene(app);
        }
    } else if (app.pendingScene == SceneKind::Airport) {
        ok = loadPkscScene(app, kAirportScenePath, "airport", SceneKind::Airport, true);
        if (!ok) {
            app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/airport.pkscn";
            buildTestScene(app);
        }
    } else if (app.pendingScene == SceneKind::Level0) {
        ok = loadPkscScene(app, kLevel0ScenePath, "level0", SceneKind::Level0, true);
        if (!ok) {
            app.missingAssetWarning = "MISSING sdmc:/switch/peak-nx/level0.pkscn";
            buildTestScene(app);
        }
    } else {
        buildTestScene(app);
    }
    app.pendingScene = SceneKind::None;
    app.state = app.pendingNextState;
    app.stateTime = 0.0f;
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

    dkMemBlockMakerDefaults(&mb, app.device, kCodeMemSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    app.codeMem = dkMemBlockCreate(&mb);
    if (!app.codeMem) return false;

    if (!loadShader(app, &app.vsh, "romfs:/shaders/basic_vsh.dksh") ||
        !loadShader(app, &app.fsh, "romfs:/shaders/basic_fsh.dksh") ||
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
    for (uint32_t i = 0; i < kFbNum; ++i) {
        app.dynCmd[i] = dkCmdBufCreate(&cbm);
        dkMemBlockMakerDefaults(&mb, app.device, kDynCmdSliceSize);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        app.dynCmdMem[i] = dkMemBlockCreate(&mb);

        dkMemBlockMakerDefaults(&mb, app.device, uiVtxBytes);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
        app.uiVtxMem[i] = dkMemBlockCreate(&mb);
        if (!app.dynCmd[i] || !app.dynCmdMem[i] || !app.uiVtxMem[i]) return false;
    }

    dkMemBlockMakerDefaults(&mb, app.device, DK_MEMBLOCK_ALIGNMENT);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    app.uboMem = dkMemBlockCreate(&mb);
    if (!app.uboMem) return false;

    if (!initDescriptorsAndBaseTextures(app)) return false;
    writeLogLine("[BOOT] initGraphics complete");
    return true;
}

void shutdownGraphics(App& app) {
    if (app.queue) dkQueueWaitIdle(app.queue);
    destroyScene(app);
    if (app.uiTexMem) dkMemBlockDestroy(app.uiTexMem);
    if (app.fontTexMem) dkMemBlockDestroy(app.fontTexMem);
    if (app.fallbackTexMem) dkMemBlockDestroy(app.fallbackTexMem);
    if (app.descMem) dkMemBlockDestroy(app.descMem);
    if (app.uboMem) dkMemBlockDestroy(app.uboMem);
    for (uint32_t i = 0; i < kFbNum; ++i) {
        if (app.uiVtxMem[i]) dkMemBlockDestroy(app.uiVtxMem[i]);
        if (app.dynCmd[i]) dkCmdBufDestroy(app.dynCmd[i]);
        if (app.dynCmdMem[i]) dkMemBlockDestroy(app.dynCmdMem[i]);
    }
    if (app.uploadCmd) dkCmdBufDestroy(app.uploadCmd);
    if (app.uploadCmdMem) dkMemBlockDestroy(app.uploadCmdMem);
    if (app.codeMem) dkMemBlockDestroy(app.codeMem);
    if (app.depthMem) dkMemBlockDestroy(app.depthMem);
    if (app.swapchain) dkSwapchainDestroy(app.swapchain);
    if (app.fbMem) dkMemBlockDestroy(app.fbMem);
    if (app.queue) dkQueueDestroy(app.queue);
    if (app.device) dkDeviceDestroy(app.device);
}

// ---------- Menu Navigation Helper ----------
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

// ---------- Gameplay Physics (Walk / Jump / Sprint / Wall Climb + Stamina) ----------
void updateGameplay(App& app, float dt, u64 kDown, u64 kHeld, float lx, float ly, float rx, float ry) {
    auto& p = app.player;

    // Toggle free-fly vs walk/climb on R3 (Right Stick Click)
    if (kDown & HidNpadButton_StickR) {
        p.flyMode = !p.flyMode;
        p.climbing = false;
        p.vel = {0.0f, 0.0f, 0.0f};
    }

    // Look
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

    // Check Airport Gate Kiosk proximity
    p.nearKiosk = false;
    if (app.scene.kind == SceneKind::Airport) {
        m3d::Vec3 eye = {p.feetPos.x, p.feetPos.y + 1.52f, p.feetPos.z};
        m3d::Vec3 toK = kAirportKioskPos - eye;
        float dist = std::sqrt(m3d::dot(toK, toK));
        if (dist < 6.0f) {
            p.nearKiosk = true;
            if (kDown & HidNpadButton_A) {
                app.boardingAscent = std::clamp(p.currentAscent, -1, app.settings.maxUnlockedAscent);
                app.overlay = Overlay::BoardingPass;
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
    const bool jumpPressed = (kDown & HidNpadButton_B) || (!p.nearKiosk && (kDown & HidNpadButton_A));
    p.sinceClimbJump += dt;

    // Try initiating wall climb (ZR/R held, or Jump-to-Climb while airborne)
    if (!p.climbing && p.stamina > 0.04f) {
        bool wantClimb = climbHeld || (app.settings.jumpToClimb && jumpPressed && !p.grounded && p.sinceGrounded > 0.1f);
        if (wantClimb) {
            m3d::Vec3 chest = {p.feetPos.x, p.feetPos.y + 1.1f, p.feetPos.z};
            auto hit = app.scene.collider.raycast(chest, flatForward, 1.55f);
            if (!hit.hit) hit = app.scene.collider.raycast(chest, camForward, 1.55f);
            if (hit.hit && std::fabs(hit.normal.y) < 0.72f) {
                p.climbing = true;
                p.climbNormal = hit.normal;
                p.vel = {0.0f, 0.0f, 0.0f};
                p.outOfStamTimer = 0.0f;
            }
        }
    }

    if (p.climbing) {
        // Re-probe wall behind/in front to follow curved cliffs
        m3d::Vec3 chest = {p.feetPos.x, p.feetPos.y + 1.1f, p.feetPos.z};
        m3d::Vec3 intoWall = p.climbNormal * -1.0f;
        auto hit = app.scene.collider.raycast(chest, intoWall, 1.4f);
        if (!hit.hit) {
            // Try reaching slightly downward/forward for mantling over ledges
            auto ledge = app.scene.collider.raycast({chest.x, chest.y + 0.5f, chest.z}, intoWall, 1.4f);
            if (!ledge.hit) {
                // Mantle pop over the top of a ledge!
                p.climbing = false;
                p.vel = {intoWall.x * 3.5f, 5.5f, intoWall.z * 3.5f};
            }
        } else {
            p.climbNormal = hit.normal;
            // Gently keep chest at ~0.52m from surface
            m3d::Vec3 desired = hit.point + p.climbNormal * 0.52f;
            p.feetPos.x += (desired.x - chest.x) * std::min(1.0f, dt * 10.0f);
            p.feetPos.z += (desired.z - chest.z) * std::min(1.0f, dt * 10.0f);
        }

        if (p.climbing) {
            m3d::Vec3 wallRight = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, p.climbNormal));
            m3d::Vec3 wallUp = m3d::normalize(m3d::cross(p.climbNormal, wallRight));
            float inMag = std::min(1.0f, std::sqrt(lx * lx + ly * ly));
            constexpr float kClimbSpeed = 3.2f;
            m3d::Vec3 move = (wallUp * ly + wallRight * (-lx)) * (kClimbSpeed * dt);
            p.feetPos = p.feetPos + move;

            // Stamina drain matching CharacterClimbing.cs (min 0.02..max 0.20, scaled by wall angle)
            float angleDeg = std::acos(std::clamp(p.climbNormal.y, -1.0f, 1.0f)) * 57.29578f;
            float angleT = std::clamp((angleDeg - 40.0f) / 20.0f, 0.0f, 1.0f);
            float angleMul = 0.25f + 0.75f * angleT;
            float drain = std::clamp(0.18f * inMag, 0.022f, 0.18f) * angleMul;
            p.stamina = std::max(0.0f, p.stamina - drain * dt);

            // Climb-boost lunge jump with L
            if ((kDown & HidNpadButton_L) && p.sinceClimbJump > 0.7f && p.stamina > 0.15f && ly > 0.1f) {
                p.stamina = std::max(0.0f, p.stamina - 0.16f);
                p.sinceClimbJump = 0.0f;
                p.feetPos = p.feetPos + wallUp * 1.4f;
            }

            if (p.stamina <= 0.001f) {
                p.outOfStamTimer += dt;
                p.feetPos.y -= 1.2f * dt; // slipping!
                if (p.outOfStamTimer > 0.65f) {
                    p.climbing = false;
                    p.vel = p.climbNormal * 2.0f;
                }
            }

            // Detach on release or jump off
            if (!climbHeld && !app.settings.jumpToClimb) {
                p.climbing = false;
            } else if (kDown & HidNpadButton_B) {
                p.climbing = false;
                p.vel = p.climbNormal * 4.2f + m3d::Vec3{0.0f, 7.2f, 0.0f};
            } else if (!climbHeld && app.settings.jumpToClimb && (kDown & HidNpadButton_ZR)) {
                p.climbing = false;
            }
        }
    } else {
        // Walking / sprinting / airborne movement
        float inMag = std::min(1.0f, std::sqrt(lx * lx + ly * ly));
        bool sprinting = sprintHeld && inMag > 0.15f && p.stamina > 0.02f;
        float speed = sprinting ? 9.6f : 6.0f;
        if (sprinting) {
            p.stamina = std::max(0.0f, p.stamina - 0.065f * dt);
        } else if (p.grounded) {
            p.stamina = std::min(1.0f, p.stamina + 0.32f * dt);
        }

        m3d::Vec3 wish = (flatForward * ly + flatRight * lx) * speed;
        float accel = p.grounded ? 14.0f : 4.5f;
        p.vel.x += (wish.x - p.vel.x) * std::min(1.0f, accel * dt);
        p.vel.z += (wish.z - p.vel.z) * std::min(1.0f, accel * dt);

        if (jumpPressed && p.grounded) {
            p.vel.y = 8.4f;
            p.grounded = false;
            if (sprinting) p.stamina = std::max(0.0f, p.stamina - 0.05f);
        }

        p.vel.y = std::max(-26.0f, p.vel.y - 22.0f * dt);
        p.feetPos = p.feetPos + p.vel * dt;
    }

    // Resolve capsule against scene triangles
    auto res = app.scene.collider.resolvePlayer(p.feetPos, kRadius, kHeight);
    p.feetPos = res.pos;
    if (!p.climbing) {
        if (res.grounded) {
            p.grounded = true;
            p.sinceGrounded = 0.0f;
            if (p.vel.y < 0.0f) p.vel.y = 0.0f;
        } else {
            p.grounded = false;
            p.sinceGrounded += dt;
        }
    }

    // Respawn safety net if fallen below map
    if (p.feetPos.y < app.scene.sceneMinY - 25.0f) {
        setupPlayerForScene(app, app.scene.kind);
    }
}

// ---------- UI Building (Pretitle / First-Launch / Title / Settings / Credits / BoardingPass / Pause / HUD) ----------
void buildSettingsOverlay(App& app) {
    auto& u = app.ui;
    u.drawRect(0, 0, 1280, 720, 0.04f, 0.05f, 0.07f, 0.72f);
    float px = 290, py = 78, pw = 700, ph = 564;
    u.drawRect(px + 6, py + 6, pw, ph, 0.02f, 0.02f, 0.03f, 0.6f);
    u.drawRect(px, py, pw, ph, 0.16f, 0.13f, 0.10f, 0.96f);
    u.drawOutline(px, py, pw, ph, 4.0f, 0.78f, 0.60f, 0.38f, 0.95f);

    u.drawTextCentered(640, py + 24, 3.0f, "SETTINGS", 1.0f, 0.94f, 0.78f, 1.0f);
    u.drawRect(px + 30, py + 62, pw - 60, 2, 0.78f, 0.60f, 0.38f, 0.6f);

    char vals[9][48];
    std::snprintf(vals[0], sizeof(vals[0]), "< %.2fx >", app.settings.sensitivity);
    std::snprintf(vals[1], sizeof(vals[1]), "< %s >", app.settings.invertY ? "ON" : "OFF");
    std::snprintf(vals[2], sizeof(vals[2]), "< %s >", app.settings.invertX ? "ON" : "OFF");
    std::snprintf(vals[3], sizeof(vals[3]), "< %.0f DEG >", app.settings.fov);
    std::snprintf(vals[4], sizeof(vals[4]), "< %s >", app.settings.jumpToClimb ? "ON" : "OFF");
    std::snprintf(vals[5], sizeof(vals[5]), "< %s >", app.settings.frustumCull ? "ON" : "OFF");
    std::snprintf(vals[6], sizeof(vals[6]), "< %s >", app.settings.showPerfHud ? "ON" : "OFF");
    std::snprintf(vals[7], sizeof(vals[7]), "[PRESS A]");
    vals[8][0] = '\0';

    const char* labels[9] = {
        "LOOK SENSITIVITY",
        "INVERT Y AXIS",
        "INVERT X AXIS",
        "FIELD OF VIEW",
        "JUMP TO CLIMB",
        "FRUSTUM CULLING",
        "SHOW PERF HUD",
        "RE-RUN FIRST-TIME SETUP",
        "SAVE & BACK",
    };

    for (int i = 0; i < 9; ++i) {
        float ry = py + 84 + i * 47.0f;
        bool sel = (app.settingsCursor == i);
        if (sel) {
            u.drawRect(px + 24, ry - 6, pw - 48, 38, 0.85f, 0.64f, 0.34f, 0.35f);
            u.drawOutline(px + 24, ry - 6, pw - 48, 38, 2.0f, 1.0f, 0.92f, 0.68f, 0.95f);
        }
        float cr = sel ? 1.0f : 0.88f, cg = sel ? 0.96f : 0.84f, cb = sel ? 0.78f : 0.76f;
        if (i == 8) {
            u.drawTextCentered(640, ry + 5, 2.2f, labels[i], cr, cg, cb, 1.0f);
        } else {
            u.drawText(px + 42, ry + 5, 2.0f, labels[i], cr, cg, cb, 1.0f);
            float vw = u.measureText(vals[i], 2.0f);
            u.drawText(px + pw - 42 - vw, ry + 5, 2.0f, vals[i], 0.98f, 0.85f, 0.45f, 1.0f);
        }
    }
    u.drawTextCentered(640, py + ph - 34, 1.6f, "[LEFT/RIGHT] ADJUST   [A] SELECT   [B] SAVE & BACK", 0.82f, 0.78f, 0.70f, 0.95f);
}

void buildCreditsOverlay(App& app) {
    auto& u = app.ui;
    u.drawRect(0, 0, 1280, 720, 0.04f, 0.05f, 0.07f, 0.84f);
    float px = 220, py = 56, pw = 840, ph = 608;
    u.drawRect(px, py, pw, ph, 0.14f, 0.11f, 0.09f, 0.96f);
    u.drawOutline(px, py, pw, ph, 4.0f, 0.78f, 0.60f, 0.38f, 0.95f);

    u.drawTextCentered(640, py + 22, 3.0f, "CREDITS", 1.0f, 0.94f, 0.76f, 1.0f);
    u.drawRect(px + 36, py + 58, pw - 72, 2, 0.78f, 0.60f, 0.38f, 0.6f);

    static const char* kLines[] = {
        "A GAME MADE BY",
        "Nick Kaman  |  Wilhelm Nylund  |  Caelan Rashby-Pollock",
        "Galen Drew  |  Erik Skog  |  Petter Henriksson  |  Zorro Svardendahl",
        "",
        "A COLLAB BETWEEN LANDFALL & AGGRO CRAB",
        "",
        "AGGRO CRAB PUBLISHING",
        "Corey Warning   -   Paige Wilson",
        "",
        "LANDFALL PUBLISHING",
        "Hanna Fogelberg   -   Tim Kall   -   Rebecca Lautner",
        "Alivia Mantel   -   Kirsten-Lee Naidoo   -   Lisabeth Ronen   -   Josefin Devert",
        "",
        "LANDFALL HOUSE",
        "Madelene Holmen   -   Jonathan Skoogh",
        "",
        "ADDITIONAL ART, CODE & SOUND",
        "Akiko Mueller (3D Art)   -   Devin Miller (Programming)",
        "Winter McFarland & Felix Peaslee (Sound Design)",
        "Arthur Bates (Key Art)   -   Gina Chacon (Art Assets)",
        "",
        "PEAK-NX SWITCH OFFLINE REIMPLEMENTATION",
        "Built with libnx + deko3d + uam (devkitA64)",
        "",
        "THANKS FOR PLAYING!",
    };
    constexpr int kNumLines = sizeof(kLines) / sizeof(kLines[0]);

    float startY = py + 82 - app.creditsScroll;
    for (int i = 0; i < kNumLines; ++i) {
        float ly = startY + i * 28.0f;
        if (ly < py + 68 || ly > py + ph - 58) continue;
        bool header = (i == 0 || i == 4 || i == 6 || i == 9 || i == 13 || i == 16 || i == 21 || i == 24);
        float sc = header ? 1.85f : 1.55f;
        float r = header ? 1.0f : 0.88f, g = header ? 0.86f : 0.86f, b = header ? 0.48f : 0.82f;
        u.drawTextCentered(640, ly, sc, kLines[i], r, g, b, 1.0f);
    }

    u.drawTextCentered(640, py + ph - 34, 1.6f, "[UP/DOWN] SCROLL   [B] CLOSE", 0.85f, 0.80f, 0.72f, 0.95f);
}

void buildOfflineModal(App& app) {
    auto& u = app.ui;
    u.drawRect(0, 0, 1280, 720, 0.02f, 0.03f, 0.05f, 0.72f);
    float px = 310, py = 210, pw = 660, ph = 270;
    u.drawRect(px + 6, py + 6, pw, ph, 0.0f, 0.0f, 0.0f, 0.5f);
    u.drawRect(px, py, pw, ph, 0.18f, 0.14f, 0.10f, 0.97f);
    u.drawOutline(px, py, pw, ph, 4.0f, 0.86f, 0.66f, 0.36f, 0.95f);

    u.drawTextCentered(640, py + 32, 2.5f, app.modalTitle.c_str(), 1.0f, 0.90f, 0.56f, 1.0f);
    u.drawTextCentered(640, py + 100, 1.8f, app.modalBody.c_str(), 0.94f, 0.92f, 0.88f, 1.0f);

    u.drawWoodPlank(530, py + 190, 220, 48, true, false);
    u.drawTextCentered(640, py + 206, 2.2f, "OK", 0.18f, 0.12f, 0.07f, 1.0f, false);
}

void buildBoardingPassOverlay(App& app) {
    auto& u = app.ui;
    static const char* kAscentTitles[9] = {
        "TENDERFOOT", "PEAK (STANDARD)", "ASCENT 1", "ASCENT 2", "ASCENT 3",
        "ASCENT 4", "ASCENT 5", "ASCENT 6", "ASCENT 7"
    };
    static const char* kAscentDescs[9] = {
        "Relaxed offline climb. Take your time reaching the summit!",
        "The standard PEAK island expedition. Watch your stamina!",
        "Higher fall damage on the mountain.",
        "Increased hunger drain during the climb.",
        "Heavier gear and steeper stamina management.",
        "No flares at the peak - stay sharp.",
        "Freezing nights chill you faster.",
        "Stronger hazards and tougher climbs.",
        "No revives - ultimate solo scout challenge.",
    };
    int idx = std::clamp(app.boardingAscent + 1, 0, 8);

    u.drawRect(0, 0, 1280, 720, 0.03f, 0.04f, 0.06f, 0.72f);
    float px = 260, py = 135, pw = 760, ph = 440;
    u.drawRect(px + 8, py + 8, pw, ph, 0.0f, 0.0f, 0.0f, 0.5f);
    // Boarding pass cream paper + blue airline header
    u.drawRect(px, py, pw, ph, 0.94f, 0.91f, 0.82f, 0.98f);
    u.drawRect(px, py, pw, 72, 0.14f, 0.36f, 0.68f, 1.0f);
    u.drawOutline(px, py, pw, ph, 4.0f, 0.12f, 0.24f, 0.45f, 1.0f);

    u.drawText(px + 28, py + 24, 2.6f, "BINGBONG AIRWAYS  -  BOARDING PASS", 1.0f, 0.98f, 0.92f, 1.0f);

    u.drawText(px + 34, py + 96, 1.8f, "PASSENGER: SWITCH SCOUT (OFFLINE SOLO)", 0.16f, 0.16f, 0.18f, 1.0f, false);
    u.drawText(px + 34, py + 126, 1.8f, "DESTINATION: ISLAND LEVEL_0 (SHORE -> PEAK)", 0.16f, 0.16f, 0.18f, 1.0f, false);
    u.drawRect(px + 30, py + 162, pw - 60, 2, 0.65f, 0.60f, 0.50f, 0.9f);

    u.drawTextCentered(640, py + 180, 1.7f, "DIFFICULTY / ASCENT (LEFT / RIGHT)", 0.35f, 0.30f, 0.24f, 1.0f, false);
    char ascBuf[64];
    std::snprintf(ascBuf, sizeof(ascBuf), "<  %s  >", kAscentTitles[idx]);
    u.drawTextCentered(640, py + 214, 2.6f, ascBuf, 0.10f, 0.32f, 0.62f, 1.0f, false);
    u.drawTextCentered(640, py + 266, 1.65f, kAscentDescs[idx], 0.24f, 0.22f, 0.20f, 1.0f, false);

    // Big BOARD FLIGHT button
    u.drawWoodPlank(445, py + 328, 390, 58, true, false);
    u.drawTextCentered(640, py + 347, 2.4f, "BOARD FLIGHT [A]", 0.18f, 0.11f, 0.06f, 1.0f, false);
    u.drawTextCentered(640, py + 404, 1.6f, "[B] CANCEL & RETURN TO AIRPORT", 0.32f, 0.28f, 0.24f, 1.0f, false);
}

void buildPauseOverlay(App& app) {
    auto& u = app.ui;
    u.drawRect(0, 0, 1280, 720, 0.03f, 0.04f, 0.06f, 0.68f);
    float px = 410, py = 120, pw = 460, ph = 470;
    u.drawRect(px, py, pw, ph, 0.16f, 0.13f, 0.10f, 0.96f);
    u.drawOutline(px, py, pw, ph, 4.0f, 0.78f, 0.60f, 0.38f, 0.95f);

    u.drawTextCentered(640, py + 24, 3.0f, "PAUSED", 1.0f, 0.94f, 0.78f, 1.0f);

    const char* items[6] = {
        "RESUME",
        "SETTINGS",
        app.player.flyMode ? "MODE: FREE-FLY (SWITCH TO WALK)" : "MODE: WALK/CLIMB (SWITCH TO FLY)",
        (app.scene.kind == SceneKind::Level0) ? "RETURN TO AIRPORT" : "WARP TO LEVEL_0 ISLAND",
        "RETURN TO TITLE SCREEN",
        "QUIT TO HBMENU",
    };

    for (int i = 0; i < 6; ++i) {
        float y = py + 84 + i * 58.0f;
        bool sel = (app.pauseCursor == i);
        u.drawWoodPlank(px + 34, y, pw - 68, 46, sel, false);
        u.drawTextCentered(640, y + 15, (i == 2) ? 1.45f : 1.85f, items[i], 0.18f, 0.11f, 0.06f, 1.0f, false);
    }
}

void buildUI(App& app) {
    auto& u = app.ui;
    u.begin();

    if (app.state == AppState::Pretitle) {
        // Black background with Made With Unity (0..3.0s) -> LandCrab (3.0..7.5s)
        u.drawRect(0, 0, 1280, 720, 0.03f, 0.03f, 0.04f, 1.0f);
        float t = app.stateTime;
        if (t < 3.0f) {
            float alpha = std::min(1.0f, t / 0.6f) * std::min(1.0f, (3.0f - t) / 0.6f);
            if (u.hasUiTex[ui::kTexMadeWithUnity]) {
                float w = 440.0f, h = w * (static_cast<float>(u.uiTexH[ui::kTexMadeWithUnity]) / u.uiTexW[ui::kTexMadeWithUnity]);
                u.drawImage(ui::kTexMadeWithUnity, 640 - w * 0.5f, 360 - h * 0.5f, w, h, 1, 1, 1, alpha);
            } else {
                u.drawTextCentered(640, 340, 3.0f, "MADE WITH UNITY / DEKO3D", 1, 1, 1, alpha);
            }
        } else {
            float lt = t - 3.0f;
            float alpha = std::min(1.0f, lt / 0.7f) * std::min(1.0f, (4.5f - lt) / 0.7f);
            if (u.hasUiTex[ui::kTexLandCrab]) {
                u.drawImage(ui::kTexLandCrab, 640 - 185, 315 - 185, 370, 370, 1, 1, 1, alpha);
            } else {
                u.drawTextCentered(640, 320, 3.5f, "LANDFALL x AGGRO CRAB", 1, 1, 1, alpha);
            }
            u.drawTextCentered(640, 520, 2.0f, "LANDFALL  x  AGGRO CRAB", 0.92f, 0.88f, 0.78f, alpha);
        }
        u.drawTextCentered(640, 675, 1.5f, "PRESS [A] TO SKIP", 0.65f, 0.65f, 0.68f, 0.85f);
        return;
    }

    if (app.state == AppState::Loading) {
        u.drawRect(0, 0, 1280, 720, 0.06f, 0.08f, 0.11f, 0.96f);
        if (u.hasUiTex[ui::kTexLogoPeak]) {
            u.drawImage(ui::kTexLogoPeak, 640 - 200, 150, 400, 190, 1, 1, 1, 0.95f);
        }
        u.drawTextCentered(640, 390, 2.8f, app.loadingTitle.c_str(), 1.0f, 0.95f, 0.78f, 1.0f);
        u.drawTextCentered(640, 445, 1.8f, app.loadingSubtitle.c_str(), 0.76f, 0.84f, 0.92f, 1.0f);
        return;
    }

    if (app.state == AppState::FirstTimeSetup) {
        // First-time launch setup modal over live 3D Title beach
        u.drawRect(0, 0, 1280, 720, 0.03f, 0.05f, 0.08f, 0.52f);
        float px = 290, py = 110, pw = 700, ph = 490;
        u.drawRect(px + 6, py + 6, pw, ph, 0, 0, 0, 0.5f);
        u.drawRect(px, py, pw, ph, 0.16f, 0.13f, 0.10f, 0.96f);
        u.drawOutline(px, py, pw, ph, 4.0f, 0.82f, 0.64f, 0.38f, 0.98f);

        u.drawTextCentered(640, py + 28, 2.8f, "FIRST-TIME SCOUT SETUP", 1.0f, 0.93f, 0.74f, 1.0f);
        u.drawTextCentered(640, py + 68, 1.55f, "Nintendo Switch Offline Solo Build (Voice & Online Disabled)", 0.82f, 0.84f, 0.88f, 1.0f);
        u.drawRect(px + 34, py + 98, pw - 68, 2, 0.82f, 0.64f, 0.38f, 0.6f);

        char v[4][32];
        std::snprintf(v[0], sizeof(v[0]), "< %.2fx >", app.settings.sensitivity);
        std::snprintf(v[1], sizeof(v[1]), "< %s >", app.settings.invertY ? "ON" : "OFF");
        std::snprintf(v[2], sizeof(v[2]), "< %.0f DEG >", app.settings.fov);
        std::snprintf(v[3], sizeof(v[3]), "< %s >", app.settings.jumpToClimb ? "ON" : "OFF");
        const char* names[4] = {"LOOK SENSITIVITY", "INVERT Y AXIS", "FIELD OF VIEW", "JUMP TO CLIMB"};

        for (int i = 0; i < 4; ++i) {
            float ry = py + 124 + i * 58.0f;
            bool sel = (app.setupCursor == i);
            if (sel) {
                u.drawRect(px + 28, ry - 8, pw - 56, 44, 0.85f, 0.64f, 0.34f, 0.35f);
                u.drawOutline(px + 28, ry - 8, pw - 56, 44, 2.0f, 1.0f, 0.92f, 0.68f, 0.95f);
            }
            u.drawText(px + 48, ry + 6, 2.0f, names[i], 0.96f, 0.93f, 0.86f, 1.0f);
            float vw = u.measureText(v[i], 2.0f);
            u.drawText(px + pw - 48 - vw, ry + 6, 2.0f, v[i], 1.0f, 0.86f, 0.48f, 1.0f);
        }

        bool contSel = (app.setupCursor == 4);
        u.drawWoodPlank(490, py + 382, 300, 56, contSel, false);
        u.drawTextCentered(640, py + 400, 2.3f, "CONTINUE [A]", 0.18f, 0.11f, 0.06f, 1.0f, false);
        u.drawTextCentered(640, py + 455, 1.45f, "[LEFT/RIGHT] ADJUST   [A] CONFIRM", 0.78f, 0.76f, 0.70f, 0.95f);
        return;
    }

    if (app.state == AppState::Title) {
        // Version tag top-left
        u.drawText(16, 12, 1.5f, "v3.2.0  (PEAK-NX)", 0.95f, 0.95f, 0.92f, 0.92f);

        // Official PEAK logo upper-left
        if (u.hasUiTex[ui::kTexLogoPeak]) {
            u.drawImage(ui::kTexLogoPeak, 108, 42, 470, 235, 1, 1, 1, 1);
        } else {
            u.drawText(130, 95, 8.0f, "PEAK", 0.95f, 0.93f, 0.84f, 1.0f);
        }

        // Top-right "NEW ISLAND IN Xh Xm Xs" wooden sign
        {
            std::time_t now = std::time(nullptr);
            int secDay = static_cast<int>(now % 86400);
            int rem = (86400 - secDay) % 86400;
            int hh = rem / 3600, mm = (rem % 3600) / 60, ss = rem % 60;
            char tbuf[32];
            std::snprintf(tbuf, sizeof(tbuf), "%dh %dm %ds", hh, mm, ss);
            u.drawWoodPlank(1020, 152, 248, 66, false, false);
            u.drawTextCentered(1144, 166, 1.55f, "NEW ISLAND IN", 0.20f, 0.13f, 0.08f, 0.95f, false);
            u.drawTextCentered(1144, 190, 2.0f, tbuf, 0.15f, 0.09f, 0.05f, 1.0f, false);
        }

        // Wooden signpost pole
        u.drawRect(228, 290, 24, 430, 0.44f, 0.29f, 0.17f, 0.96f);
        u.drawOutline(228, 290, 24, 430, 2.0f, 0.24f, 0.15f, 0.09f, 0.9f);

        // 7 Signpost menu items matching PEAK's Title Screen layout
        struct MenuItem { float x, y, w, h; const char* label; bool disabled; int scouts; bool isDiscord; };
        static const MenuItem kItems[7] = {
            {120, 310, 355, 50, "HOST GAME",    true,  4, false},
            {108, 370, 295, 48, "JOIN GAME",    true,  3, false},
            {175, 428, 275, 46, "PLAY OFFLINE", false, 1, false},
            {158, 484, 195, 42, "SETTINGS",     false, 0, false},
            {186, 536, 185, 40, "CREDITS",      false, 0, false},
            {210, 586, 62,  46, "",             true,  0, true },
            {182, 642, 148, 42, "QUIT",         false, 0, false},
        };

        for (int i = 0; i < 7; ++i) {
            const auto& it = kItems[i];
            bool sel = (app.overlay == Overlay::None && app.titleCursor == i);
            u.drawWoodPlank(it.x, it.y, it.w, it.h, sel, it.disabled);
            if (it.isDiscord) {
                if (u.hasUiTex[ui::kTexDiscord]) {
                    u.drawImage(ui::kTexDiscord, it.x + 13, it.y + 9, 36, 28, 0.22f, 0.14f, 0.09f, 0.9f);
                } else {
                    u.drawTextCentered(it.x + it.w * 0.5f, it.y + 15, 1.8f, "DC", 0.22f, 0.14f, 0.09f, 0.9f, false);
                }
            } else {
                float tx = it.x + 18.0f;
                float sc = (i <= 2) ? 2.15f : 1.9f;
                float ty = it.y + (it.h - 8.0f * sc) * 0.5f;
                float tr = it.disabled ? 0.24f : 0.16f;
                float tg = it.disabled ? 0.18f : 0.10f;
                float tb = it.disabled ? 0.13f : 0.06f;
                u.drawText(tx, ty, sc, it.label, tr, tg, tb, 1.0f, false);
                // Little scout hiker icons on HOST / JOIN / PLAY OFFLINE
                if (it.scouts > 0 && u.hasUiTex[ui::kTexScoutHiker]) {
                    float iconSz = 26.0f;
                    float sx = it.x + it.w - 14.0f - it.scouts * 22.0f;
                    for (int k = 0; k < it.scouts; ++k) {
                        u.drawImage(ui::kTexScoutHiker, sx + k * 22.0f, it.y + (it.h - iconSz) * 0.5f,
                                    iconSz, iconSz, tr, tg, tb, 0.9f);
                    }
                }
                if (it.disabled && sel) {
                    u.drawText(it.x + it.w + 12, it.y + 16, 1.5f, "(OFFLINE)", 1.0f, 0.88f, 0.52f, 1.0f);
                }
            }
        }

        // Yellow note bubble bottom-right (matching screenshot!)
        {
            float bx = 955, by = 456, bw = 278, bh = 122;
            u.drawRect(bx + 4, by + 4, bw, bh, 0.05f, 0.04f, 0.02f, 0.4f);
            u.drawRect(bx, by, bw, bh, 0.92f, 0.80f, 0.30f, 0.94f);
            u.drawOutline(bx, by, bw, bh, 2.0f, 0.55f, 0.44f, 0.14f, 0.9f);
            u.drawTextCentered(bx + bw * 0.5f, by + 18, 1.45f, "PEAK-NX Switch Offline!", 0.16f, 0.12f, 0.05f, 1.0f, false);
            u.drawTextCentered(bx + bw * 0.5f, by + 44, 1.4f, "Press PLAY OFFLINE to", 0.18f, 0.14f, 0.06f, 1.0f, false);
            u.drawTextCentered(bx + bw * 0.5f, by + 66, 1.4f, "enter the Airport and", 0.18f, 0.14f, 0.06f, 1.0f, false);
            u.drawTextCentered(bx + bw * 0.5f, by + 88, 1.4f, "board the flight, scout!", 0.18f, 0.14f, 0.06f, 1.0f, false);
        }

        // Studio logos bottom-right
        if (u.hasUiTex[ui::kTexLandfall]) {
            u.drawImage(ui::kTexLandfall, 1000, 606, 100, 100, 1, 1, 1, 0.95f);
        }
        if (u.hasUiTex[ui::kTexAggroCrab]) {
            u.drawImage(ui::kTexAggroCrab, 1130, 606, 100, 100, 1, 1, 1, 0.95f);
        }

        if (app.overlay == Overlay::None) {
            u.drawTextCentered(640, 692, 1.45f, "[D-PAD/STICK] NAVIGATE   [A] SELECT", 0.95f, 0.95f, 0.90f, 0.9f);
        }
    } else if (app.state == AppState::Playing) {
        // Center crosshair dot
        if (app.overlay == Overlay::None) {
            float cr = app.player.nearKiosk ? 1.0f : 1.0f;
            float cg = app.player.nearKiosk ? 0.88f : 1.0f;
            float cb = app.player.nearKiosk ? 0.35f : 1.0f;
            float sz = app.player.nearKiosk ? 8.0f : 5.0f;
            u.drawRect(640 - sz * 0.5f, 360 - sz * 0.5f, sz, sz, cr, cg, cb, 0.92f);
        }

        // Airport Gate Kiosk interaction prompt
        if (app.overlay == Overlay::None && app.player.nearKiosk) {
            u.drawWoodPlank(430, 515, 420, 52, true, false);
            u.drawTextCentered(640, 532, 2.0f, "[A] GATE KIOSK - BOARD FLIGHT", 0.16f, 0.10f, 0.05f, 1.0f, false);
        } else if (app.overlay == Overlay::None && app.scene.kind == SceneKind::Airport) {
            // Subtle distance helper to the boarding kiosk so player can find it easily
            m3d::Vec3 d = kAirportKioskPos - app.player.feetPos;
            float dist = std::sqrt(d.x * d.x + d.z * d.z);
            char kbuf[64];
            std::snprintf(kbuf, sizeof(kbuf), "BOARDING GATE KIOSK: %.0fm", dist);
            u.drawRect(18, 16, u.measureText(kbuf, 1.5f) + 20, 30, 0.08f, 0.12f, 0.18f, 0.72f);
            u.drawText(28, 24, 1.5f, kbuf, 1.0f, 0.92f, 0.55f, 1.0f);
        }

        // Bottom-left Stamina Bar + Mode + Altitude
        {
            float bx = 28, by = 648, bw = 270, bh = 22;
            u.drawRect(bx - 4, by - 26, bw + 8, bh + 34, 0.06f, 0.08f, 0.10f, 0.68f);
            const char* status = app.player.flyMode ? "FREE-FLY MODE"
                               : (app.player.climbing ? (app.player.stamina <= 0.02f ? "SLIPPING!" : "CLIMBING")
                                                      : "STAMINA");
            u.drawText(bx + 2, by - 20, 1.5f, status, 0.96f, 0.94f, 0.86f, 1.0f);

            if (app.scene.kind == SceneKind::Level0) {
                char altBuf[32];
                std::snprintf(altBuf, sizeof(altBuf), "ALT: %.0fm", app.player.feetPos.y);
                float aw = u.measureText(altBuf, 1.5f);
                u.drawText(bx + bw - aw - 2, by - 20, 1.5f, altBuf, 0.78f, 0.92f, 1.0f, 1.0f);
            }

            u.drawRect(bx, by, bw, bh, 0.18f, 0.18f, 0.20f, 0.95f);
            float fillW = bw * std::clamp(app.player.stamina, 0.0f, 1.0f);
            float sr = (app.player.stamina < 0.25f) ? 0.95f : (app.player.stamina < 0.55f ? 0.95f : 0.34f);
            float sg = (app.player.stamina < 0.25f) ? 0.25f : (app.player.stamina < 0.55f ? 0.80f : 0.86f);
            float sb = (app.player.stamina < 0.25f) ? 0.22f : 0.32f;
            if (fillW > 0.5f) u.drawRect(bx + 2, by + 2, std::max(0.0f, fillW - 4), bh - 4, sr, sg, sb, 1.0f);
            u.drawOutline(bx, by, bw, bh, 2.0f, 0.85f, 0.82f, 0.72f, 0.9f);
        }

        // Bottom-right controls bar
        u.drawText(680, 688, 1.4f, "[ZR] CLIMB  [B] JUMP  [L] SPRINT  [R3] FLY  [+] PAUSE", 0.95f, 0.95f, 0.92f, 0.88f);

        // Optional Perf HUD
        if (app.settings.showPerfHud) {
            char pbuf[128];
            std::snprintf(pbuf, sizeof(pbuf), "%s | %.1f FPS (%.1fms) | DRAWN %u/%zu | TRIS %llu | GPU %.1fMiB",
                          app.scene.name.c_str(), app.lastFps, app.lastFrameMs,
                          app.lastDrawn, app.scene.instances.size(),
                          static_cast<unsigned long long>(app.lastTris),
                          app.scene.gpuBytes / (1024.0 * 1024.0));
            float py = (app.scene.kind == SceneKind::Airport) ? 52.0f : 16.0f;
            u.drawRect(18, py, u.measureText(pbuf, 1.35f) + 16, 24, 0.04f, 0.05f, 0.07f, 0.72f);
            u.drawText(26, py + 6, 1.35f, pbuf, 0.72f, 0.96f, 0.75f, 1.0f);
        }
    }

    // Active Overlays (drawn on top of Title or Playing)
    if (app.overlay == Overlay::Settings) buildSettingsOverlay(app);
    else if (app.overlay == Overlay::Credits) buildCreditsOverlay(app);
    else if (app.overlay == Overlay::OfflineModal) buildOfflineModal(app);
    else if (app.overlay == Overlay::BoardingPass) buildBoardingPassOverlay(app);
    else if (app.overlay == Overlay::Pause) buildPauseOverlay(app);

    if (!app.missingAssetWarning.empty()) {
        u.drawRect(0, 0, 1280, 34, 0.72f, 0.12f, 0.10f, 0.92f);
        u.drawTextCentered(640, 8, 1.55f, app.missingAssetWarning.c_str(), 1.0f, 0.96f, 0.88f, 1.0f);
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

    dkCmdBufBindRenderTarget(cmd, &app.fbViews[slot], &app.depthView);

    DkViewport vp = {0.0f, 0.0f, static_cast<float>(kFbWidth), static_cast<float>(kFbHeight), 0.0f, 1.0f};
    DkScissor sc = {0, 0, kFbWidth, kFbHeight};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.56f, 0.74f, 0.91f, 1.0f);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);

    dkCmdBufBindImageDescriptorSet(cmd, app.imgDescAddr, kMaxImages);
    dkCmdBufBindSamplerDescriptorSet(cmd, app.smpDescAddr, kMaxSamplers);

    uint32_t drawn = 0, culled = 0;
    uint64_t tris = 0;

    // ---------- 3D Scene Pass (skipped on Pretitle / Loading) ----------
    bool draw3d = (app.state == AppState::Title || app.state == AppState::FirstTimeSetup || app.state == AppState::Playing);
    if (draw3d && app.scene.loaded && app.scene.vtxMem && app.scene.idxMem) {
        DkShader const* shaders[2] = {&app.vsh, &app.fsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);

        DkRasterizerState rast;
        dkRasterizerStateDefaults(&rast);
        rast.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &rast);

        DkMultisampleState ms;
        dkMultisampleStateDefaults(&ms);
        dkCmdBufBindMultisampleState(cmd, &ms);

        DkDepthStencilState ds;
        dkDepthStencilStateDefaults(&ds);
        dkCmdBufBindDepthStencilState(cmd, &ds);

        DkColorState cs;
        dkColorStateDefaults(&cs);
        dkCmdBufBindColorState(cmd, &cs);

        DkColorWriteState cws;
        dkColorWriteStateDefaults(&cws);
        dkCmdBufBindColorWriteState(cmd, &cws);

        DkVtxAttribState attribs[3] = {
            {0, 0, offsetof(pksc::Vertex, pos),    DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(pksc::Vertex, normal), DkVtxAttribSize_3x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(pksc::Vertex, uv),     DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
        };
        DkVtxBufferState vbufState = {sizeof(pksc::Vertex), 0};
        dkCmdBufBindVtxAttribState(cmd, attribs, 3);
        dkCmdBufBindVtxBufferState(cmd, &vbufState, 1);

        DkGpuAddr uboBase = dkMemBlockGetGpuAddr(app.uboMem);
        DkGpuAddr frameUboAddr = uboBase;
        DkGpuAddr drawUboAddr = uboBase + DK_UNIFORM_BUF_ALIGNMENT;
        dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
        dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
        dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
        dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);

        m3d::Vec3 camPos = app.player.feetPos;
        float yaw = app.player.yaw;
        float pitch = app.player.pitch;
        float fovDeg = app.settings.fov;

        if (app.state == AppState::Title || app.state == AppState::FirstTimeSetup) {
            // Subtle living camera breeze on the Title beach scene
            camPos = kTitleCamPos;
            yaw = kTitleCamYaw + std::sin(app.stateTime * 0.25f) * 0.025f;
            pitch = kTitleCamPitch + std::cos(app.stateTime * 0.19f) * 0.012f;
            fovDeg = 70.0f;
        } else {
            camPos.y += 1.52f;
        }

        float cp = std::cos(pitch), sp = std::sin(pitch);
        float cy = std::cos(yaw), sy = std::sin(yaw);
        m3d::Vec3 forward = m3d::normalize({sy * cp, sp, cy * cp});
        m3d::Mat4 view = m3d::Mat4::lookAtLH(camPos, camPos + forward, {0.0f, 1.0f, 0.0f});
        m3d::Mat4 proj = m3d::Mat4::perspectiveLH_ZO(fovDeg * 3.14159265f / 180.0f,
                                                     static_cast<float>(kFbWidth) / kFbHeight,
                                                     0.20f, 1500.0f);
        m3d::Mat4 vpMat = m3d::Mat4::mul(proj, view);
        m3d::Frustum frustum = m3d::Frustum::fromVP(vpMat);

        FrameUBO fubo{};
        std::memcpy(fubo.viewProj, vpMat.m, sizeof(fubo.viewProj));
        fubo.sunDir[0] = 0.45f; fubo.sunDir[1] = 0.78f; fubo.sunDir[2] = 0.42f; fubo.sunDir[3] = 0.0f;
        fubo.eyePos[0] = camPos.x; fubo.eyePos[1] = camPos.y; fubo.eyePos[2] = camPos.z; fubo.eyePos[3] = 0.0f;
        dkCmdBufPushConstants(cmd, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(fubo), &fubo);

        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.scene.vtxMem), dkMemBlockGetSize(app.scene.vtxMem));
        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(app.scene.idxMem));

        DkResHandle lastTex = UINT32_MAX;
        std::vector<uint32_t> transparentList;
        transparentList.reserve(256);

        auto drawInstance = [&](const pksc::InstanceDesc& inst) {
            const auto& mesh = app.scene.meshes[inst.mesh_id];
            const auto& mat = app.scene.mats[inst.mat_id];

            DrawUBO dubo{};
            std::memcpy(dubo.model, inst.world_mat, sizeof(dubo.model));
            std::memcpy(dubo.baseColor, mat.base_color, sizeof(dubo.baseColor));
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
            dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, mesh.idx_count, 1, mesh.idx_offset, static_cast<int32_t>(mesh.vtx_offset), 0);
            drawn++;
            tris += mesh.idx_count / 3;
        };

        for (uint32_t idx = 0; idx < app.scene.instances.size(); ++idx) {
            const auto& inst = app.scene.instances[idx];
            if (app.settings.frustumCull && !frustum.intersectsAABB(inst.world_aabb_min, inst.world_aabb_max)) {
                culled++;
                continue;
            }
            if (app.scene.mats[inst.mat_id].flags & pksc::kMatFlagTransparent) {
                transparentList.push_back(idx);
                continue;
            }
            drawInstance(inst);
        }

        if (!transparentList.empty()) {
            DkDepthStencilState dsTrans;
            dkDepthStencilStateDefaults(&dsTrans);
            dsTrans.depthWriteEnable = false;
            dkCmdBufBindDepthStencilState(cmd, &dsTrans);

            DkColorState csTrans;
            dkColorStateDefaults(&csTrans);
            dkColorStateSetBlendEnable(&csTrans, 0, true);
            dkCmdBufBindColorState(cmd, &csTrans);

            DkBlendState bs;
            dkBlendStateDefaults(&bs);
            dkCmdBufBindBlendState(cmd, 0, &bs);

            for (uint32_t idx : transparentList) {
                drawInstance(app.scene.instances[idx]);
            }
        }
    }

    // ---------- 2D UI Pass (always on top, depth disabled, alpha blended) ----------
    if (!app.ui.verts.empty()) {
        std::memcpy(dkMemBlockGetCpuAddr(app.uiVtxMem[slot]),
                    app.ui.verts.data(),
                    app.ui.verts.size() * sizeof(ui::UiVertex));

        DkShader const* uiShaders[2] = {&app.uiVsh, &app.uiFsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, uiShaders, 2);

        DkRasterizerState rast;
        dkRasterizerStateDefaults(&rast);
        rast.cullMode = DkFace_None;
        dkCmdBufBindRasterizerState(cmd, &rast);

        DkMultisampleState ms;
        dkMultisampleStateDefaults(&ms);
        dkCmdBufBindMultisampleState(cmd, &ms);

        DkDepthStencilState dsUi;
        dkDepthStencilStateDefaults(&dsUi);
        dsUi.depthTestEnable = false;
        dsUi.depthWriteEnable = false;
        dkCmdBufBindDepthStencilState(cmd, &dsUi);

        DkColorState csUi;
        dkColorStateDefaults(&csUi);
        dkColorStateSetBlendEnable(&csUi, 0, true);
        dkCmdBufBindColorState(cmd, &csUi);

        DkBlendState bsUi;
        dkBlendStateDefaults(&bsUi);
        dkCmdBufBindBlendState(cmd, 0, &bsUi);

        DkColorWriteState cws;
        dkColorWriteStateDefaults(&cws);
        dkCmdBufBindColorWriteState(cmd, &cws);

        DkVtxAttribState uiAttribs[3] = {
            {0, 0, offsetof(ui::UiVertex, x), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(ui::UiVertex, u), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0},
            {0, 0, offsetof(ui::UiVertex, r), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
        };
        DkVtxBufferState uiVbuf = {sizeof(ui::UiVertex), 0};
        dkCmdBufBindVtxAttribState(cmd, uiAttribs, 3);
        dkCmdBufBindVtxBufferState(cmd, &uiVbuf, 1);
        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(app.uiVtxMem[slot]), dkMemBlockGetSize(app.uiVtxMem[slot]));

        for (const auto& b : app.ui.batches) {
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
        if (app.loadingFrames >= 2) {
            executePendingSceneLoad(app);
        }
        return;
    }

    if (app.state == AppState::Pretitle) {
        bool skip = (kDown & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus | HidNpadButton_X)) != 0;
        if (skip || app.stateTime >= 7.5f) {
            AppState target = app.settings.firstLaunchDone ? AppState::Title : AppState::FirstTimeSetup;
            startSceneTransition(app, SceneKind::Title, target, "LOADING PEAK", "Preparing Title Beach...");
        }
        return;
    }

    int dy = 0, dx = 0;
    readNav(kDown, ly, lx, dt, app.navRepeatTimer, dy, dx);

    // Active Overlays capture input first
    if (app.overlay == Overlay::OfflineModal) {
        if (kDown & (HidNpadButton_A | HidNpadButton_B)) {
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Credits) {
        if (ly > 0.25f || (kHeld & HidNpadButton_Up)) app.creditsScroll = std::max(0.0f, app.creditsScroll - 180.0f * dt);
        if (ly < -0.25f || (kHeld & HidNpadButton_Down)) app.creditsScroll = std::min(340.0f, app.creditsScroll + 180.0f * dt);
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Settings) {
        if (dy != 0) app.settingsCursor = (app.settingsCursor + dy + 9) % 9;
        if (dx != 0) {
            switch (app.settingsCursor) {
                case 0: app.settings.sensitivity = std::clamp(app.settings.sensitivity + dx * 0.1f, 0.4f, 2.5f); break;
                case 1: app.settings.invertY = !app.settings.invertY; break;
                case 2: app.settings.invertX = !app.settings.invertX; break;
                case 3: app.settings.fov = std::clamp(app.settings.fov + dx * 5.0f, 55.0f, 95.0f); break;
                case 4: app.settings.jumpToClimb = !app.settings.jumpToClimb; break;
                case 5: app.settings.frustumCull = !app.settings.frustumCull; break;
                case 6: app.settings.showPerfHud = !app.settings.showPerfHud; break;
                default: break;
            }
        }
        if (kDown & HidNpadButton_A) {
            if (app.settingsCursor == 1) app.settings.invertY = !app.settings.invertY;
            else if (app.settingsCursor == 2) app.settings.invertX = !app.settings.invertX;
            else if (app.settingsCursor == 4) app.settings.jumpToClimb = !app.settings.jumpToClimb;
            else if (app.settingsCursor == 5) app.settings.frustumCull = !app.settings.frustumCull;
            else if (app.settingsCursor == 6) app.settings.showPerfHud = !app.settings.showPerfHud;
            else if (app.settingsCursor == 7) {
                app.settings.firstLaunchDone = false;
                app.settings.save();
                app.overlay = Overlay::None;
                app.setupCursor = 0;
                app.state = AppState::FirstTimeSetup;
                return;
            } else if (app.settingsCursor == 8) {
                app.settings.save();
                app.overlay = app.overlayReturn;
                return;
            }
        }
        if (kDown & HidNpadButton_B) {
            app.settings.save();
            app.overlay = app.overlayReturn;
        }
        return;
    }

    if (app.overlay == Overlay::BoardingPass) {
        if (dx != 0) {
            app.boardingAscent = std::clamp(app.boardingAscent + dx, -1, 7);
        }
        if (kDown & HidNpadButton_A) {
            app.player.currentAscent = app.boardingAscent;
            startSceneTransition(app, SceneKind::Level0, AppState::Playing,
                                 "BOARDING BINGBONG AIRWAYS", "Flying to Island Level_0...");
            return;
        }
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.overlay = Overlay::None;
        }
        return;
    }

    if (app.overlay == Overlay::Pause) {
        if (dy != 0) app.pauseCursor = (app.pauseCursor + dy + 6) % 6;
        if (kDown & (HidNpadButton_B | HidNpadButton_Plus)) {
            app.overlay = Overlay::None;
            return;
        }
        if (kDown & HidNpadButton_A) {
            switch (app.pauseCursor) {
                case 0: app.overlay = Overlay::None; break;
                case 1: app.settingsCursor = 0; app.overlayReturn = Overlay::Pause; app.overlay = Overlay::Settings; break;
                case 2: app.player.flyMode = !app.player.flyMode; app.player.climbing = false; app.overlay = Overlay::None; break;
                case 3:
                    if (app.scene.kind == SceneKind::Level0) {
                        startSceneTransition(app, SceneKind::Airport, AppState::Playing,
                                             "RETURNING TO AIRPORT", "Loading Terminal...");
                    } else {
                        startSceneTransition(app, SceneKind::Level0, AppState::Playing,
                                             "BOARDING BINGBONG AIRWAYS", "Flying to Island Level_0...");
                    }
                    break;
                case 4:
                    startSceneTransition(app, SceneKind::Title, AppState::Title,
                                         "RETURNING TO TITLE", "Loading Beach...");
                    break;
                case 5: app.shouldQuit = true; break;
            }
        }
        return;
    }

    // State-specific input (no overlay open)
    if (app.state == AppState::FirstTimeSetup) {
        if (dy != 0) app.setupCursor = (app.setupCursor + dy + 5) % 5;
        if (dx != 0) {
            switch (app.setupCursor) {
                case 0: app.settings.sensitivity = std::clamp(app.settings.sensitivity + dx * 0.1f, 0.4f, 2.5f); break;
                case 1: app.settings.invertY = !app.settings.invertY; break;
                case 2: app.settings.fov = std::clamp(app.settings.fov + dx * 5.0f, 55.0f, 95.0f); break;
                case 3: app.settings.jumpToClimb = !app.settings.jumpToClimb; break;
                default: break;
            }
        }
        if (kDown & HidNpadButton_A) {
            if (app.setupCursor == 1) app.settings.invertY = !app.settings.invertY;
            else if (app.setupCursor == 3) app.settings.jumpToClimb = !app.settings.jumpToClimb;
            else if (app.setupCursor == 4) {
                app.settings.firstLaunchDone = true;
                app.settings.save();
                app.state = AppState::Title;
                app.titleCursor = 2; // PLAY OFFLINE
            }
        }
        return;
    }

    if (app.state == AppState::Title) {
        if (dy != 0) app.titleCursor = (app.titleCursor + dy + 7) % 7;
        if (kDown & HidNpadButton_A) {
            switch (app.titleCursor) {
                case 0: // HOST GAME
                    app.modalTitle = "ONLINE MULTIPLAYER DISABLED";
                    app.modalBody = "Switch offline build does not support online hosting.\nSelect PLAY OFFLINE to board your solo expedition!";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 1: // JOIN GAME
                    app.modalTitle = "ONLINE MULTIPLAYER DISABLED";
                    app.modalBody = "Switch offline build does not support joining rooms.\nSelect PLAY OFFLINE to board your solo expedition!";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 2: // PLAY OFFLINE
                    startSceneTransition(app, SceneKind::Airport, AppState::Playing,
                                         "CHECKING IN AT AIRPORT", "Loading PEAK Terminal...");
                    break;
                case 3: // SETTINGS
                    app.settingsCursor = 0;
                    app.overlayReturn = Overlay::None;
                    app.overlay = Overlay::Settings;
                    break;
                case 4: // CREDITS
                    app.creditsScroll = 0.0f;
                    app.overlay = Overlay::Credits;
                    break;
                case 5: // DISCORD
                    app.modalTitle = "PEAK COMMUNITY DISCORD";
                    app.modalBody = "Join on PC or mobile at: discord.gg/peakgame\n(External web browser disabled on Switch homebrew.)";
                    app.overlay = Overlay::OfflineModal;
                    break;
                case 6: // QUIT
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
    writeLogLine("=== PEAK-NX v0.2 BOOT ===", true);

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

    if (!initGraphics(app)) {
        writeLogLine("[BOOT] FATAL: initGraphics failed");
        shutdownGraphics(app);
        romfsExit();
        if (useSocket) socketExit();
        return 1;
    }

    // Start at Pretitle splash sequence (Made With Unity -> LandCrab -> First-Time Setup / Title)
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

        updateInputAndState(app, dt, kDown, kHeld, lx, ly, rx, ry);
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
    shutdownGraphics(app);
    romfsExit();
    if (useSocket) socketExit();
    return 0;
}
