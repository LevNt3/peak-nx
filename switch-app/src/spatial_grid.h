#pragma once

#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
#include "pksc_format.h"
#include "math3d.h"

namespace render {

// 64m x 64m XZ spatial render grid: eliminates 36,370-instance per-frame CPU scans
// for both main frustum/distance culling and directional shadow caster queries.
struct RenderSpatialGrid {
    static constexpr float kCellSize = 64.0f;

    struct Cell {
        float bmin[3] = { 1e30f,  1e30f,  1e30f};
        float bmax[3] = {-1e30f, -1e30f, -1e30f};
        std::vector<uint32_t> insts;
    };

    int minCx = 0, maxCx = 0, minCz = 0, maxCz = 0;
    int dimX = 0, dimZ = 0;
    std::vector<Cell> cells;
    std::vector<uint32_t> hugeInsts; // Huge meshes spanning >2 cells (ocean, mountain shells)
    std::vector<uint32_t> activeCells;
    bool built = false;

    void clear() {
        cells.clear();
        hugeInsts.clear();
        activeCells.clear();
        built = false;
    }

    static int toCell(float v) {
        return static_cast<int>(std::floor(v / kCellSize));
    }

    void build(const std::vector<pksc::InstanceDesc>& instances) {
        clear();
        if (instances.empty()) return;

        int loX =  1000000, hiX = -1000000;
        int loZ =  1000000, hiZ = -1000000;
        for (const auto& inst : instances) {
            float ex = inst.world_aabb_max[0] - inst.world_aabb_min[0];
            float ez = inst.world_aabb_max[2] - inst.world_aabb_min[2];
            if (ex > kCellSize * 2.0f || ez > kCellSize * 2.0f) continue;
            float cx = 0.5f * (inst.world_aabb_min[0] + inst.world_aabb_max[0]);
            float cz = 0.5f * (inst.world_aabb_min[2] + inst.world_aabb_max[2]);
            int gx = toCell(cx), gz = toCell(cz);
            loX = std::min(loX, gx); hiX = std::max(hiX, gx);
            loZ = std::min(loZ, gz); hiZ = std::max(hiZ, gz);
        }
        if (loX > hiX) {
            for (uint32_t i = 0; i < instances.size(); ++i) hugeInsts.push_back(i);
            built = true;
            return;
        }
        minCx = loX; maxCx = hiX;
        minCz = loZ; maxCz = hiZ;
        dimX = maxCx - minCx + 1;
        dimZ = maxCz - minCz + 1;
        if (static_cast<uint64_t>(dimX) * static_cast<uint64_t>(dimZ) > 65536ULL) {
            for (uint32_t i = 0; i < instances.size(); ++i) hugeInsts.push_back(i);
            dimX = dimZ = 0;
            built = true;
            return;
        }

        cells.resize(static_cast<size_t>(dimX) * static_cast<size_t>(dimZ));
        for (uint32_t i = 0; i < instances.size(); ++i) {
            const auto& inst = instances[i];
            float ex = inst.world_aabb_max[0] - inst.world_aabb_min[0];
            float ez = inst.world_aabb_max[2] - inst.world_aabb_min[2];
            if (ex > kCellSize * 2.0f || ez > kCellSize * 2.0f) {
                hugeInsts.push_back(i);
                continue;
            }
            float cx = 0.5f * (inst.world_aabb_min[0] + inst.world_aabb_max[0]);
            float cz = 0.5f * (inst.world_aabb_min[2] + inst.world_aabb_max[2]);
            int gx = std::clamp(toCell(cx), minCx, maxCx) - minCx;
            int gz = std::clamp(toCell(cz), minCz, maxCz) - minCz;
            Cell& c = cells[static_cast<size_t>(gz) * dimX + gx];
            c.insts.push_back(i);
            for (int k = 0; k < 3; ++k) {
                c.bmin[k] = std::min(c.bmin[k], inst.world_aabb_min[k]);
                c.bmax[k] = std::max(c.bmax[k], inst.world_aabb_max[k]);
            }
        }
        for (uint32_t idx = 0; idx < cells.size(); ++idx) {
            if (!cells[idx].insts.empty()) activeCells.push_back(idx);
        }
        built = true;
    }

    // Visit every instance whose cell passes the frustum & optional max distance
    template <typename Fn>
    void queryVisible(const m3d::Frustum& frustum, bool useFrustum,
                      const m3d::Vec3& camPos, float maxDist, Fn&& fn) const {
        for (uint32_t idx : hugeInsts) fn(idx);
        const float maxD2 = (maxDist > 0.0f) ? (maxDist * maxDist) : 0.0f;
        for (uint32_t cidx : activeCells) {
            const Cell& c = cells[cidx];
            if (maxD2 > 0.0f) {
                float dx = std::max({c.bmin[0] - camPos.x, 0.0f, camPos.x - c.bmax[0]});
                float dy = std::max({c.bmin[1] - camPos.y, 0.0f, camPos.y - c.bmax[1]});
                float dz = std::max({c.bmin[2] - camPos.z, 0.0f, camPos.z - c.bmax[2]});
                if (dx * dx + dy * dy + dz * dz > maxD2) continue;
            }
            if (useFrustum && !frustum.intersectsAABB(c.bmin, c.bmax)) continue;
            for (uint32_t idx : c.insts) fn(idx);
        }
    }

    // Visit only cells overlapping the directional sun shadow frustum in light-space XY
    template <typename Fn>
    void queryShadowCasters(const m3d::Vec3& snappedTarget,
                            const m3d::Vec3& lightRight,
                            const m3d::Vec3& lightUp,
                            const m3d::Vec3& lightFwd,
                            float shadowRadius, Fn&& fn) const {
        for (uint32_t idx : hugeInsts) fn(idx);
        for (uint32_t cidx : activeCells) {
            const Cell& c = cells[cidx];
            m3d::Vec3 center = {
                0.5f * (c.bmin[0] + c.bmax[0]),
                0.5f * (c.bmin[1] + c.bmax[1]),
                0.5f * (c.bmin[2] + c.bmax[2]),
            };
            float hx = 0.5f * (c.bmax[0] - c.bmin[0]);
            float hy = 0.5f * (c.bmax[1] - c.bmin[1]);
            float hz = 0.5f * (c.bmax[2] - c.bmin[2]);
            m3d::Vec3 rel = center - snappedTarget;
            float rx = hx * std::fabs(lightRight.x) + hy * std::fabs(lightRight.y) + hz * std::fabs(lightRight.z);
            float ry = hx * std::fabs(lightUp.x)    + hy * std::fabs(lightUp.y)    + hz * std::fabs(lightUp.z);
            float rz = hx * std::fabs(lightFwd.x)   + hy * std::fabs(lightFwd.y)   + hz * std::fabs(lightFwd.z);
            float dZ = m3d::dot(rel, lightFwd);
            if (std::fabs(m3d::dot(rel, lightRight)) > shadowRadius + rx ||
                std::fabs(m3d::dot(rel, lightUp))    > shadowRadius + ry ||
                dZ + rz < -220.0f || dZ - rz > 260.0f) {
                continue;
            }
            for (uint32_t idx : c.insts) fn(idx);
        }
    }
};

} // namespace render
