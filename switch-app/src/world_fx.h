#pragma once

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <cstdio>
#include <deko3d.h>
#include "pksc_format.h"
#include "pkit_format.h"
#include "math3d.h"

namespace fx {

// Lightweight procedural 3D meshes (unit box + flame pyramid) rendered via existing basic.vert/basic.frag
// for flickering campfire flames, deployed climbable ropes, pitons, flares, dropped items, and first-person held items.
struct WorldFxMeshes {
    DkMemBlock vtxMem = nullptr;
    DkMemBlock idxMem = nullptr;
    uint32_t boxIdxOff = 0, boxIdxCnt = 0;
    uint32_t pyrIdxOff = 0, pyrIdxCnt = 0;
    bool ready = false;

    // Optional real 3D PEAK item & scout hand meshes loaded from items.pkit
    DkMemBlock itemVtxMem = nullptr;
    DkMemBlock itemIdxMem = nullptr;
    pkit::ItemMeshDesc itemDescs[pkit::kMaxSlots] = {};
    bool itemValid[pkit::kMaxSlots] = {};
    bool itemsLoaded = false;

    bool loadItemPack(DkDevice device, const char* path) {
        FILE* f = std::fopen(path, "rb");
        if (!f) return false;
        pkit::Header hdr{};
        if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 ||
            std::memcmp(hdr.magic, "PKIT", 4) != 0 ||
            hdr.version != pkit::kVersion || hdr.vtx_size == 0 || hdr.idx_size == 0) {
            std::fclose(f);
            return false;
        }
        std::vector<pkit::ItemMeshDesc> list(hdr.mesh_count);
        if (hdr.mesh_count > 0 && std::fread(list.data(), sizeof(pkit::ItemMeshDesc), hdr.mesh_count, f) != hdr.mesh_count) {
            std::fclose(f); return false;
        }
        DkMemBlockMaker mb;
        dkMemBlockMakerDefaults(&mb, device, alignUp(hdr.vtx_size, DK_MEMBLOCK_ALIGNMENT));
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        itemVtxMem = dkMemBlockCreate(&mb);
        if (!itemVtxMem) { std::fclose(f); return false; }
        std::fseek(f, static_cast<long>(hdr.vtx_off), SEEK_SET);
        std::fread(dkMemBlockGetCpuAddr(itemVtxMem), 1, hdr.vtx_size, f);

        dkMemBlockMakerDefaults(&mb, device, alignUp(hdr.idx_size, DK_MEMBLOCK_ALIGNMENT));
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        itemIdxMem = dkMemBlockCreate(&mb);
        if (!itemIdxMem) { dkMemBlockDestroy(itemVtxMem); itemVtxMem = nullptr; std::fclose(f); return false; }
        std::fseek(f, static_cast<long>(hdr.idx_off), SEEK_SET);
        std::fread(dkMemBlockGetCpuAddr(itemIdxMem), 1, hdr.idx_size, f);
        std::fclose(f);

        for (const auto& d : list) {
            if (d.slot_id < pkit::kMaxSlots && d.idx_count > 0) {
                itemDescs[d.slot_id] = d;
                itemValid[d.slot_id] = true;
            }
        }
        itemsLoaded = true;
        return true;
    }

    static constexpr uint32_t alignUp(uint32_t v, uint32_t a) { return (v + a - 1u) & ~(a - 1u); }

    bool init(DkDevice device) {
        std::vector<pksc::Vertex> verts;
        std::vector<uint32_t> idxs;

        auto pushQuad = [&](const float p0[3], const float p1[3], const float p2[3], const float p3[3],
                            float nx, float ny, float nz) {
            uint32_t b = static_cast<uint32_t>(verts.size());
            verts.push_back({{p0[0], p0[1], p0[2]}, {nx, ny, nz}, {0, 0}});
            verts.push_back({{p1[0], p1[1], p1[2]}, {nx, ny, nz}, {1, 0}});
            verts.push_back({{p2[0], p2[1], p2[2]}, {nx, ny, nz}, {1, 1}});
            verts.push_back({{p3[0], p3[1], p3[2]}, {nx, ny, nz}, {0, 1}});
            idxs.push_back(b); idxs.push_back(b + 1); idxs.push_back(b + 2);
            idxs.push_back(b); idxs.push_back(b + 2); idxs.push_back(b + 3);
        };

        // 1. Unit Box [-0.5, +0.5]^3 (CW front faces matching Unity LH)
        boxIdxOff = 0;
        const float c[8][3] = {
            {-0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f},
            {-0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f},
        };
        pushQuad(c[0], c[3], c[2], c[1],  0,  0, -1);
        pushQuad(c[5], c[6], c[7], c[4],  0,  0,  1);
        pushQuad(c[4], c[7], c[3], c[0], -1,  0,  0);
        pushQuad(c[1], c[2], c[6], c[5],  1,  0,  0);
        pushQuad(c[3], c[7], c[6], c[2],  0,  1,  0);
        pushQuad(c[4], c[0], c[1], c[5],  0, -1,  0);
        boxIdxCnt = static_cast<uint32_t>(idxs.size());

        // 2. Unit Flame / Beacon Octahedron (base y=0, tip y=1)
        pyrIdxOff = static_cast<uint32_t>(idxs.size());
        auto pushTri = [&](const float a[3], const float b[3], const float d[3], float nx, float ny, float nz) {
            uint32_t base = static_cast<uint32_t>(verts.size());
            verts.push_back({{a[0], a[1], a[2]}, {nx, ny, nz}, {0, 0}});
            verts.push_back({{b[0], b[1], b[2]}, {nx, ny, nz}, {1, 0}});
            verts.push_back({{d[0], d[1], d[2]}, {nx, ny, nz}, {0.5f, 1}});
            idxs.push_back(base); idxs.push_back(base + 1); idxs.push_back(base + 2);
        };
        const float tip[3] = {0.0f, 1.0f, 0.0f};
        const float bot[3] = {0.0f, -0.25f, 0.0f};
        const float r0[3] = {-0.5f, 0.15f, -0.5f}, r1[3] = {0.5f, 0.15f, -0.5f};
        const float r2[3] = { 0.5f, 0.15f,  0.5f}, r3[3] = {-0.5f, 0.15f,  0.5f};
        pushTri(r0, tip, r1,  0, 0.5f, -0.86f);
        pushTri(r1, tip, r2,  0.86f, 0.5f, 0);
        pushTri(r2, tip, r3,  0, 0.5f,  0.86f);
        pushTri(r3, tip, r0, -0.86f, 0.5f, 0);
        pushTri(r1, bot, r0,  0, -0.6f, -0.8f);
        pushTri(r2, bot, r1,  0.8f, -0.6f, 0);
        pushTri(r3, bot, r2,  0, -0.6f,  0.8f);
        pushTri(r0, bot, r3, -0.8f, -0.6f, 0);
        pyrIdxCnt = static_cast<uint32_t>(idxs.size()) - pyrIdxOff;

        uint32_t vbytes = alignUp(static_cast<uint32_t>(verts.size() * sizeof(pksc::Vertex)), DK_MEMBLOCK_ALIGNMENT);
        uint32_t ibytes = alignUp(static_cast<uint32_t>(idxs.size() * sizeof(uint32_t)), DK_MEMBLOCK_ALIGNMENT);
        DkMemBlockMaker mb;
        dkMemBlockMakerDefaults(&mb, device, vbytes);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        vtxMem = dkMemBlockCreate(&mb);
        if (!vtxMem) return false;
        std::memcpy(dkMemBlockGetCpuAddr(vtxMem), verts.data(), verts.size() * sizeof(pksc::Vertex));

        dkMemBlockMakerDefaults(&mb, device, ibytes);
        mb.flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
        idxMem = dkMemBlockCreate(&mb);
        if (!idxMem) { dkMemBlockDestroy(vtxMem); vtxMem = nullptr; return false; }
        std::memcpy(dkMemBlockGetCpuAddr(idxMem), idxs.data(), idxs.size() * sizeof(uint32_t));
        ready = true;
        return true;
    }

    void shutdown() {
        if (itemVtxMem) { dkMemBlockDestroy(itemVtxMem); itemVtxMem = nullptr; }
        if (itemIdxMem) { dkMemBlockDestroy(itemIdxMem); itemIdxMem = nullptr; }
        itemsLoaded = false;
        if (vtxMem) { dkMemBlockDestroy(vtxMem); vtxMem = nullptr; }
        if (idxMem) { dkMemBlockDestroy(idxMem); idxMem = nullptr; }
        ready = false;
    }

    static m3d::Mat4 makeTRS(const m3d::Vec3& pos, float yawY, const m3d::Vec3& scale) {
        float c = std::cos(yawY), s = std::sin(yawY);
        m3d::Mat4 m = m3d::Mat4::identity();
        m.m[0]  =  c * scale.x; m.m[2]  = -s * scale.x;
        m.m[5]  =  scale.y;
        m.m[8]  =  s * scale.z; m.m[10] =  c * scale.z;
        m.m[12] = pos.x; m.m[13] = pos.y; m.m[14] = pos.z;
        return m;
    }

    static m3d::Mat4 makeBasis(const m3d::Vec3& pos, const m3d::Vec3& right,
                               const m3d::Vec3& up, const m3d::Vec3& fwd, const m3d::Vec3& scale) {
        m3d::Mat4 m = m3d::Mat4::identity();
        m.m[0] = right.x * scale.x; m.m[1] = right.y * scale.x; m.m[2]  = right.z * scale.x;
        m.m[4] = up.x    * scale.y; m.m[5] = up.y    * scale.y; m.m[6]  = up.z    * scale.y;
        m.m[8] = fwd.x   * scale.z; m.m[9] = fwd.y   * scale.z; m.m[10] = fwd.z   * scale.z;
        m.m[12] = pos.x;            m.m[13] = pos.y;            m.m[14] = pos.z;
        return m;
    }
};

} // namespace fx
