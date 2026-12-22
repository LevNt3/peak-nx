#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>
#include <sys/stat.h>
#include <netinet/in.h>

#include <switch.h>
#include <deko3d.h>

#include "pksc_format.h"
#include "math3d.h"

namespace {

constexpr uint32_t kFbNum = 2;
constexpr uint32_t kFbWidth = 1280;
constexpr uint32_t kFbHeight = 720;
constexpr uint32_t kCodeMemSize = 256 * 1024;
constexpr uint32_t kUploadCmdSize = 64 * 1024;
constexpr uint32_t kDynCmdSliceSize = 16 * 1024 * 1024; // 16 MiB per frame slot (~60k+ draws unculled)
constexpr uint32_t kMaxImages = 2048;
constexpr uint32_t kMaxSamplers = 1;
constexpr uint64_t kMaxImageVramBytes = 1536ULL * 1024ULL * 1024ULL; // Safety cap for Switch 1

constexpr const char* kBaseDir = "sdmc:/switch/peak-nx";
constexpr const char* kPerfLogPath = "sdmc:/switch/peak-nx/perf.log";

struct alignas(16) FrameUBO {
    float viewProj[16];
    float sunDir[4];
    float eyePos[4];
};
static_assert(sizeof(FrameUBO) <= DK_UNIFORM_BUF_ALIGNMENT);

struct alignas(16) DrawUBO {
    float model[16];
    float baseColor[4];
    float uvScale[4]; // xy = uv_scale
    uint32_t flags[4]; // x=hasTex, y=matFlags
};
static_assert(sizeof(DrawUBO) <= DK_UNIFORM_BUF_ALIGNMENT);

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

void onDekoDebug(void* /*userData*/, const char* context, DkResult result, const char* message) {
    char buf[384];
    std::snprintf(buf, sizeof(buf), "[DEKO3D] ctx=%s res=%d msg=%s",
                  context ? context : "?", static_cast<int>(result), message ? message : "");
    writeLogLine(buf);
}

void onCmdBufOutOfMem(void* /*userData*/, DkCmdBuf /*cmdbuf*/, size_t minReqSize) {
    char buf[192];
    std::snprintf(buf, sizeof(buf), "[DEKO3D] ERROR: cmdbuf out of memory (minReqSize=%zu)", minReqSize);
    writeLogLine(buf);
}

struct SceneData {
    std::string name;
    bool loaded = false;
    bool isTestMesh = false;

    std::vector<pksc::MeshDesc> meshes;
    std::vector<pksc::MatDesc> mats;
    std::vector<pksc::InstanceDesc> instances;
    m3d::Vec3 spawnPos{0.0f, 12.0f, -28.0f};
    uint64_t totalInstTris = 0;

    DkMemBlock vtxMem = nullptr;
    DkMemBlock idxMem = nullptr;
    DkMemBlock imgMem = nullptr;
    std::vector<DkImage> images;
    std::vector<DkResHandle> texHandles; // 0 = white fallback, 1..N = scene textures

    uint64_t gpuBytes = 0;
    uint64_t cpuBytes = 0;
    uint32_t uploadedTexCount = 0;
    uint32_t failedTexCount = 0;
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

    // Dedicated one-shot upload command buffer (never shared with persistent lists)
    DkMemBlock uploadCmdMem = nullptr;
    DkCmdBuf uploadCmd = nullptr;

    // Double-buffered per-frame command buffers
    DkMemBlock dynCmdMem[kFbNum] = {};
    DkCmdBuf dynCmd[kFbNum] = {};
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

    SceneData scene;
    int sceneIndex = 0; // 0=airport, 1=level0, 2=builtin test
    bool frustumCull = true;
    bool loggedFirstFrame = false;

    // Camera state (Unity LH world: +Y up, +Z forward, +X right)
    m3d::Vec3 camPos{0.0f, 12.0f, -28.0f};
    float camYaw = 0.0f;
    float camPitch = -0.25f;

    // Perf tracking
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
        "[%s] scene=%s cull=%d fps=%.1f ms=%.2f drawn=%u/%zu culled=%u tris=%llu gpu_mib=%.2f cpu_mib=%.2f tex=%u(fail=%u)",
        tag,
        app.scene.name.c_str(),
        app.frustumCull ? 1 : 0,
        app.lastFps,
        app.lastFrameMs,
        app.lastDrawn,
        app.scene.instances.size(),
        app.lastCulled,
        static_cast<unsigned long long>(app.lastTris),
        app.scene.gpuBytes / (1024.0 * 1024.0),
        app.scene.cpuBytes / (1024.0 * 1024.0),
        app.scene.uploadedTexCount,
        app.scene.failedTexCount
    );
    writeLogLine(buf);
}

void beginUploadCmd(App& app) {
    // Always re-attach command memory after dkCmdBufClear() so the cmdbuf is never empty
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
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[BOOT] ERROR: shader %s invalid size %ld", path, sz);
        writeLogLine(buf);
        return false;
    }
    uint32_t offset = app.codeOffset;
    uint8_t* dst = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(app.codeMem)) + offset;
    if (std::fread(dst, 1, static_cast<size_t>(sz), f) != static_cast<size_t>(sz)) {
        std::fclose(f);
        writeLogLine("[BOOT] ERROR: short read on shader");
        return false;
    }
    std::fclose(f);
    app.codeOffset += alignUp(static_cast<uint32_t>(sz), DK_SHADER_CODE_ALIGNMENT);

    DkShaderMaker maker;
    dkShaderMakerDefaults(&maker, app.codeMem, offset);
    dkShaderInitialize(outShader, &maker);
    bool valid = dkShaderIsValid(outShader);
    if (!valid) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[BOOT] ERROR: dkShaderIsValid false for %s", path);
        writeLogLine(buf);
    }
    return valid;
}

bool initFallbackTextureAndDescriptors(App& app) {
    uint32_t imgDescBytes = alignUp(kMaxImages * sizeof(DkImageDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
    uint32_t smpDescBytes = alignUp(kMaxSamplers * sizeof(DkSamplerDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
    uint32_t totalDesc = alignUp(imgDescBytes + smpDescBytes, DK_MEMBLOCK_ALIGNMENT);

    DkMemBlockMaker mb;
    dkMemBlockMakerDefaults(&mb, app.device, totalDesc);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    app.descMem = dkMemBlockCreate(&mb);
    if (!app.descMem) {
        writeLogLine("[BOOT] ERROR: descMem allocation failed");
        return false;
    }
    uint8_t* base = static_cast<uint8_t*>(dkMemBlockGetCpuAddr(app.descMem));
    DkGpuAddr baseGpu = dkMemBlockGetGpuAddr(app.descMem);
    app.imgDescs = reinterpret_cast<DkImageDescriptor*>(base);
    app.smpDescs = reinterpret_cast<DkSamplerDescriptor*>(base + imgDescBytes);
    app.imgDescAddr = baseGpu;
    app.smpDescAddr = baseGpu + imgDescBytes;

    // Default linear repeat sampler in slot 0
    DkSampler sampler;
    dkSamplerDefaults(&sampler);
    sampler.minFilter = DkFilter_Linear;
    sampler.magFilter = DkFilter_Linear;
    sampler.mipFilter = DkMipFilter_None;
    dkSamplerDescriptorInitialize(&app.smpDescs[0], &sampler);

    // 1x1 white RGBA8 fallback texture in image slot 0
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, app.device);
    lm.type = DkImageType_2D;
    lm.format = DkImageFormat_RGBA8_Unorm;
    lm.dimensions[0] = 1;
    lm.dimensions[1] = 1;
    lm.dimensions[2] = 1;
    lm.mipLevels = 1;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    uint32_t imgSize = alignUp(static_cast<uint32_t>(dkImageLayoutGetSize(&layout)), DK_MEMBLOCK_ALIGNMENT);

    dkMemBlockMakerDefaults(&mb, app.device, imgSize);
    mb.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
    app.fallbackTexMem = dkMemBlockCreate(&mb);
    if (!app.fallbackTexMem) {
        writeLogLine("[BOOT] ERROR: fallbackTexMem allocation failed");
        return false;
    }
    dkImageInitialize(&app.fallbackTex, &layout, app.fallbackTexMem, 0);

    DkImageView iv;
    dkImageViewDefaults(&iv, &app.fallbackTex);
    dkImageDescriptorInitialize(&app.imgDescs[0], &iv, false, false);

    // Upload white pixel via temporary staging block using dedicated uploadCmd
    dkMemBlockMakerDefaults(&mb, app.device, DK_MEMBLOCK_ALIGNMENT);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
    DkMemBlock stage = dkMemBlockCreate(&mb);
    if (!stage) {
        writeLogLine("[BOOT] ERROR: fallback stage allocation failed");
        return false;
    }
    uint32_t white = 0xFFFFFFFFu;
    std::memcpy(dkMemBlockGetCpuAddr(stage), &white, 4);

    beginUploadCmd(app);
    DkCopyBuf src = { dkMemBlockGetGpuAddr(stage), 0, 0 };
    DkImageRect rect = { 0, 0, 0, 1, 1, 1 };
    dkCmdBufCopyBufferToImage(app.uploadCmd, &src, &iv, &rect, 0);
    dkCmdBufBarrier(app.uploadCmd, DkBarrier_Full,
                    DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
    submitUploadCmd(app);
    dkMemBlockDestroy(stage);
    return true;
}

void destroyScene(App& app) {
    if (app.queue) dkQueueWaitIdle(app.queue);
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

void buildTestScene(App& app) {
    destroyScene(app);
    app.scene.name = "builtin-test-mountain";
    app.scene.isTestMesh = true;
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
            uint32_t a = z * (N + 1) + x;
            uint32_t b = a + 1;
            uint32_t c = a + (N + 1);
            uint32_t d = c + 1;
            idxs.push_back(a); idxs.push_back(c); idxs.push_back(b);
            idxs.push_back(b); idxs.push_back(c); idxs.push_back(d);
        }
    }
    for (size_t i = 0; i < idxs.size(); i += 3) {
        auto& v0 = verts[idxs[i + 0]];
        auto& v1 = verts[idxs[i + 1]];
        auto& v2 = verts[idxs[i + 2]];
        m3d::Vec3 p0{v0.pos[0], v0.pos[1], v0.pos[2]};
        m3d::Vec3 p1{v1.pos[0], v1.pos[1], v1.pos[2]};
        m3d::Vec3 p2{v2.pos[0], v2.pos[1], v2.pos[2]};
        m3d::Vec3 n = m3d::cross(p2 - p0, p1 - p0);
        for (uint32_t idx : {idxs[i], idxs[i + 1], idxs[i + 2]}) {
            verts[idx].normal[0] += n.x;
            verts[idx].normal[1] += n.y;
            verts[idx].normal[2] += n.z;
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
    md.vtx_offset = 0;
    md.vtx_count = static_cast<uint32_t>(verts.size());
    md.idx_offset = 0;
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
    inst.mesh_id = 0;
    inst.mat_id = 0;
    m3d::Mat4 id = m3d::Mat4::identity();
    std::memcpy(inst.world_mat, id.m, sizeof(id.m));
    std::memcpy(inst.world_aabb_min, md.aabb_min, sizeof(md.aabb_min));
    std::memcpy(inst.world_aabb_max, md.aabb_max, sizeof(md.aabb_max));
    app.scene.instances.push_back(inst);

    app.scene.texHandles.push_back(dkMakeTextureHandle(0, 0));
    app.scene.totalInstTris = idxs.size() / 3;
    app.scene.gpuBytes = vbytes + ibytes;
    app.scene.cpuBytes = sizeof(pksc::MeshDesc) + sizeof(pksc::MatDesc) + sizeof(pksc::InstanceDesc);
    app.camPos = {0.0f, 18.0f, -48.0f};
    app.camYaw = 0.0f;
    app.camPitch = -0.22f;
}

bool loadPkscScene(App& app, const char* path, const char* label) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[LOAD] %s not found, skipping", path);
        writeLogLine(buf);
        return false;
    }

    pksc::Header hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "PKSC", 4) != 0 || hdr.version != pksc::kVersion) {
        char buf[192];
        std::snprintf(buf, sizeof(buf), "[LOAD] ERROR: invalid PKSC header in %s", path);
        writeLogLine(buf);
        std::fclose(f);
        return false;
    }
    if (hdr.vtx_blob_size == 0 || hdr.idx_blob_size == 0 || hdr.mesh_count == 0 || hdr.inst_count == 0) {
        writeLogLine("[LOAD] ERROR: empty geometry in PKSC");
        std::fclose(f);
        return false;
    }

    destroyScene(app);
    app.scene.name = label;
    app.scene.loaded = true;
    app.scene.spawnPos = {hdr.spawn_pos[0], hdr.spawn_pos[1], hdr.spawn_pos[2]};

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

    app.scene.cpuBytes =
        hdr.mesh_count * sizeof(pksc::MeshDesc) +
        hdr.mat_count * sizeof(pksc::MatDesc) +
        hdr.inst_count * sizeof(pksc::InstanceDesc);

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
        writeLogLine("[LOAD] ERROR: vtxMem allocation failed");
        std::fclose(f);
        destroyScene(app);
        return false;
    }
    std::fseek(f, hdr.vtx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.vtxMem), 1, hdr.vtx_blob_size, f);
    app.scene.gpuBytes += vbytes;

    dkMemBlockMakerDefaults(&mb, app.device, ibytes);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.scene.idxMem = dkMemBlockCreate(&mb);
    if (!app.scene.idxMem) {
        writeLogLine("[LOAD] ERROR: idxMem allocation failed");
        std::fclose(f);
        destroyScene(app);
        return false;
    }
    std::fseek(f, hdr.idx_blob_off, SEEK_SET);
    std::fread(dkMemBlockGetCpuAddr(app.scene.idxMem), 1, hdr.idx_blob_size, f);
    app.scene.gpuBytes += ibytes;

    // Upload textures via dedicated uploadCmd (re-attaching memory on every upload)
    app.scene.texHandles.assign(hdr.tex_count, dkMakeTextureHandle(0, 0));
    uint32_t uploadCount = std::min<uint32_t>(hdr.tex_count, kMaxImages - 1);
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
                    uint32_t slot = i + 1;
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
            } else {
                writeLogLine("[LOAD] WARN: texture staging allocation failed, using flat colors");
            }
        } else {
            writeLogLine("[LOAD] WARN: imgMem allocation failed, using flat colors");
        }
    }

    std::fclose(f);
    app.camPos = app.scene.spawnPos;
    app.camYaw = 0.0f;
    app.camPitch = -0.15f;
    logSnapshot(app, "LOAD");
    return true;
}

void cycleScene(App& app, int dir) {
    for (int tries = 0; tries < 3; ++tries) {
        app.sceneIndex = (app.sceneIndex + dir + 3) % 3;
        if (app.sceneIndex == 0 && loadPkscScene(app, "sdmc:/switch/peak-nx/airport.pkscn", "airport")) return;
        if (app.sceneIndex == 1 && loadPkscScene(app, "sdmc:/switch/peak-nx/level0.pkscn", "level0")) return;
        if (app.sceneIndex == 2) {
            buildTestScene(app);
            logSnapshot(app, "LOAD");
            return;
        }
    }
}

bool initGraphics(App& app) {
    writeLogLine("[BOOT] creating deko3d device");
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.flags = DkDeviceFlags_DepthZeroToOne | DkDeviceFlags_OriginLowerLeft;
    dm.cbDebug = onDekoDebug;
    app.device = dkDeviceCreate(&dm);
    if (!app.device) {
        writeLogLine("[BOOT] ERROR: dkDeviceCreate failed");
        return false;
    }

    DkQueueMaker qm;
    dkQueueMakerDefaults(&qm, app.device);
    qm.flags = DkQueueFlags_Graphics;
    app.queue = dkQueueCreate(&qm);
    if (!app.queue) {
        writeLogLine("[BOOT] ERROR: dkQueueCreate failed");
        return false;
    }

    // Swapchain color targets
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
    if (!app.fbMem) {
        writeLogLine("[BOOT] ERROR: fbMem allocation failed");
        return false;
    }

    DkImage const* scImgs[kFbNum];
    for (uint32_t i = 0; i < kFbNum; ++i) {
        dkImageInitialize(&app.framebuffers[i], &fbLayout, app.fbMem, i * fbSize);
        dkImageViewDefaults(&app.fbViews[i], &app.framebuffers[i]);
        scImgs[i] = &app.framebuffers[i];
    }

    DkSwapchainMaker scm;
    dkSwapchainMakerDefaults(&scm, app.device, nwindowGetDefault(), scImgs, kFbNum);
    app.swapchain = dkSwapchainCreate(&scm);
    if (!app.swapchain) {
        writeLogLine("[BOOT] ERROR: dkSwapchainCreate failed");
        return false;
    }

    // Depth buffer (Z24S8)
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
    if (!app.depthMem) {
        writeLogLine("[BOOT] ERROR: depthMem allocation failed");
        return false;
    }
    dkImageInitialize(&app.depthBuffer, &depthLayout, app.depthMem, 0);
    dkImageViewDefaults(&app.depthView, &app.depthBuffer);

    // Shader code memblock
    dkMemBlockMakerDefaults(&mb, app.device, kCodeMemSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
    app.codeMem = dkMemBlockCreate(&mb);
    if (!app.codeMem) {
        writeLogLine("[BOOT] ERROR: codeMem allocation failed");
        return false;
    }
    if (!loadShader(app, &app.vsh, "romfs:/shaders/basic_vsh.dksh") ||
        !loadShader(app, &app.fsh, "romfs:/shaders/basic_fsh.dksh")) {
        return false;
    }
    writeLogLine("[BOOT] shaders loaded ok");

    // Dedicated upload command buffer
    DkCmdBufMaker cbm;
    dkCmdBufMakerDefaults(&cbm, app.device);
    cbm.cbAddMem = onCmdBufOutOfMem;
    app.uploadCmd = dkCmdBufCreate(&cbm);
    dkMemBlockMakerDefaults(&mb, app.device, kUploadCmdSize);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
    app.uploadCmdMem = dkMemBlockCreate(&mb);
    if (!app.uploadCmd || !app.uploadCmdMem) {
        writeLogLine("[BOOT] ERROR: uploadCmd allocation failed");
        return false;
    }

    // Per-frame dynamic command buffers
    for (uint32_t i = 0; i < kFbNum; ++i) {
        app.dynCmd[i] = dkCmdBufCreate(&cbm);
        dkMemBlockMakerDefaults(&mb, app.device, kDynCmdSliceSize);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        app.dynCmdMem[i] = dkMemBlockCreate(&mb);
        if (!app.dynCmd[i] || !app.dynCmdMem[i]) {
            writeLogLine("[BOOT] ERROR: dynCmd allocation failed");
            return false;
        }
    }

    // Shared UBO memblock (slot 0: FrameUBO, slot 1: DrawUBO — 256 B aligned each)
    dkMemBlockMakerDefaults(&mb, app.device, DK_MEMBLOCK_ALIGNMENT);
    mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit;
    app.uboMem = dkMemBlockCreate(&mb);
    if (!app.uboMem) {
        writeLogLine("[BOOT] ERROR: uboMem allocation failed");
        return false;
    }

    if (!initFallbackTextureAndDescriptors(app)) {
        return false;
    }
    writeLogLine("[BOOT] initGraphics complete");
    return true;
}

void renderFrame(App& app, float dt) {
    int slot = dkQueueAcquireImage(app.queue, app.swapchain);
    if (app.fenceSubmitted[slot]) {
        dkFenceWait(&app.frameFences[slot], -1);
    }

    DkCmdBuf cmd = app.dynCmd[slot];
    dkCmdBufClear(cmd);
    dkCmdBufAddMemory(cmd, app.dynCmdMem[slot], 0, kDynCmdSliceSize);

    // Bind render target directly in this frame's command list (never stale/clobbered)
    dkCmdBufBindRenderTarget(cmd, &app.fbViews[slot], &app.depthView);

    DkViewport vp = {0.0f, 0.0f, static_cast<float>(kFbWidth), static_cast<float>(kFbHeight), 0.0f, 1.0f};
    DkScissor sc = {0, 0, kFbWidth, kFbHeight};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.56f, 0.74f, 0.91f, 1.0f);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xFF, 0);

    DkShader const* shaders[2] = {&app.vsh, &app.fsh};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, shaders, 2);

    DkRasterizerState rast;
    dkRasterizerStateDefaults(&rast);
    rast.cullMode = DkFace_None; // Avoid culling mirrored Unity props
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

    dkCmdBufBindImageDescriptorSet(cmd, app.imgDescAddr, kMaxImages);
    dkCmdBufBindSamplerDescriptorSet(cmd, app.smpDescAddr, kMaxSamplers);

    DkGpuAddr uboBase = dkMemBlockGetGpuAddr(app.uboMem);
    DkGpuAddr frameUboAddr = uboBase;
    DkGpuAddr drawUboAddr = uboBase + DK_UNIFORM_BUF_ALIGNMENT;
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 0, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Vertex, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 1, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT);

    // Camera matrices (Unity LH +Z forward, +Y up)
    float cp = std::cos(app.camPitch), sp = std::sin(app.camPitch);
    float cy = std::cos(app.camYaw), sy = std::sin(app.camYaw);
    m3d::Vec3 forward = m3d::normalize({sy * cp, sp, cy * cp});
    m3d::Mat4 view = m3d::Mat4::lookAtLH(app.camPos, app.camPos + forward, {0.0f, 1.0f, 0.0f});
    m3d::Mat4 proj = m3d::Mat4::perspectiveLH_ZO(60.0f * 3.14159265f / 180.0f,
                                                 static_cast<float>(kFbWidth) / kFbHeight,
                                                 0.25f, 1500.0f);
    m3d::Mat4 vpMat = m3d::Mat4::mul(proj, view);
    m3d::Frustum frustum = m3d::Frustum::fromVP(vpMat);

    FrameUBO fubo{};
    std::memcpy(fubo.viewProj, vpMat.m, sizeof(fubo.viewProj));
    fubo.sunDir[0] = 0.45f; fubo.sunDir[1] = 0.78f; fubo.sunDir[2] = 0.42f; fubo.sunDir[3] = 0.0f;
    fubo.eyePos[0] = app.camPos.x; fubo.eyePos[1] = app.camPos.y; fubo.eyePos[2] = app.camPos.z; fubo.eyePos[3] = 0.0f;
    dkCmdBufPushConstants(cmd, frameUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(fubo), &fubo);

    uint32_t drawn = 0;
    uint32_t culled = 0;
    uint64_t tris = 0;

    if (app.scene.loaded && app.scene.vtxMem && app.scene.idxMem) {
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
                           app.scene.texHandles[mat.albedo_tex_id] != dkMakeTextureHandle(0, 0));
            dubo.flags[0] = hasTex ? 1u : 0u;
            dubo.flags[1] = mat.flags;
            dkCmdBufPushConstants(cmd, drawUboAddr, DK_UNIFORM_BUF_ALIGNMENT, 0, sizeof(dubo), &dubo);

            DkResHandle handle = hasTex ? app.scene.texHandles[mat.albedo_tex_id] : dkMakeTextureHandle(0, 0);
            if (handle != lastTex) {
                dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, handle);
                lastTex = handle;
            }

            dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, mesh.idx_count, 1, mesh.idx_offset, static_cast<int32_t>(mesh.vtx_offset), 0);
            drawn++;
            tris += mesh.idx_count / 3;
        };

        // Pass 1: Opaque and alpha-cutout geometry
        for (uint32_t idx = 0; idx < app.scene.instances.size(); ++idx) {
            const auto& inst = app.scene.instances[idx];
            if (app.frustumCull && !frustum.intersectsAABB(inst.world_aabb_min, inst.world_aabb_max)) {
                culled++;
                continue;
            }
            const auto& mat = app.scene.mats[inst.mat_id];
            if (mat.flags & pksc::kMatFlagTransparent) {
                transparentList.push_back(idx);
                continue;
            }
            drawInstance(inst);
        }

        // Pass 2: Alpha-blended transparent geometry (glass, skylights, water)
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

void shutdownGraphics(App& app) {
    if (app.queue) dkQueueWaitIdle(app.queue);
    destroyScene(app);
    if (app.fallbackTexMem) dkMemBlockDestroy(app.fallbackTexMem);
    if (app.descMem) dkMemBlockDestroy(app.descMem);
    if (app.uboMem) dkMemBlockDestroy(app.uboMem);
    for (uint32_t i = 0; i < kFbNum; ++i) {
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

} // namespace

int main(int argc, char* argv[]) {
    (void)argc; (void)argv;
    bool useSocket = (__nxlink_host.s_addr != 0);
    if (useSocket) {
        socketInitializeDefault();
        nxlinkStdio();
    }
    writeLogLine("=== PEAK-NX BOOT ===", true);

    Result romfsRc = romfsInit();
    if (R_FAILED(romfsRc)) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "[BOOT] ERROR: romfsInit failed 0x%x", romfsRc);
        writeLogLine(buf);
        if (useSocket) socketExit();
        return 1;
    }

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    App app;
    if (!initGraphics(app)) {
        writeLogLine("[BOOT] FATAL: initGraphics failed, exiting");
        shutdownGraphics(app);
        romfsExit();
        if (useSocket) socketExit();
        return 1;
    }

    // Try airport.pkscn -> level0.pkscn -> built-in mountain test mesh
    if (loadPkscScene(app, "sdmc:/switch/peak-nx/airport.pkscn", "airport")) {
        app.sceneIndex = 0;
    } else if (loadPkscScene(app, "sdmc:/switch/peak-nx/level0.pkscn", "level0")) {
        app.sceneIndex = 1;
    } else {
        app.sceneIndex = 2;
        buildTestScene(app);
        logSnapshot(app, "LOAD");
    }

    uint64_t prevTick = armGetSystemTick();
    app.windowStartTick = prevTick;
    const double tickFreq = static_cast<double>(armGetSystemTickFreq());

    while (appletMainLoop()) {
        uint64_t nowTick = armGetSystemTick();
        float dt = static_cast<float>((nowTick - prevTick) / tickFreq);
        dt = std::clamp(dt, 0.001f, 0.1f);
        prevTick = nowTick;

        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        u64 kHeld = padGetButtons(&pad);
        if (kDown & HidNpadButton_Plus) break;
        if (kDown & HidNpadButton_X) {
            app.frustumCull = !app.frustumCull;
            logSnapshot(app, "CULL");
        }
        if (kDown & HidNpadButton_Y) {
            cycleScene(app, 1);
        }

        HidAnalogStickState ls = padGetStickPos(&pad, 0);
        HidAnalogStickState rs = padGetStickPos(&pad, 1);
        float lx = ls.x / 32767.0f, ly = ls.y / 32767.0f;
        float rx = rs.x / 32767.0f, ry = rs.y / 32767.0f;
        if (std::fabs(lx) < 0.12f) lx = 0.0f;
        if (std::fabs(ly) < 0.12f) ly = 0.0f;
        if (std::fabs(rx) < 0.12f) rx = 0.0f;
        if (std::fabs(ry) < 0.12f) ry = 0.0f;

        app.camYaw += rx * 1.8f * dt;
        app.camPitch = std::clamp(app.camPitch + ry * 1.4f * dt, -1.45f, 1.45f);

        float speed = (kHeld & (HidNpadButton_L | HidNpadButton_R)) ? 80.0f : 22.0f;
        float cp = std::cos(app.camPitch), sp = std::sin(app.camPitch);
        float cy = std::cos(app.camYaw), sy = std::sin(app.camYaw);
        m3d::Vec3 forward = m3d::normalize({sy * cp, sp, cy * cp});
        m3d::Vec3 right = m3d::normalize(m3d::cross({0.0f, 1.0f, 0.0f}, forward));
        app.camPos = app.camPos + forward * (ly * speed * dt) + right * (lx * speed * dt);
        if (kHeld & HidNpadButton_ZR) app.camPos.y += speed * dt;
        if (kHeld & HidNpadButton_ZL) app.camPos.y -= speed * dt;

        renderFrame(app, dt);

        app.framesInWindow++;
        double elapsed = (nowTick - app.windowStartTick) / tickFreq;
        if (elapsed >= 1.0) {
            app.lastFps = static_cast<float>(app.framesInWindow / elapsed);
            app.framesInWindow = 0;
            app.windowStartTick = nowTick;
            logSnapshot(app, "PERF");
        }
    }

    logSnapshot(app, "EXIT");
    shutdownGraphics(app);
    romfsExit();
    if (useSocket) socketExit();
    return 0;
}
