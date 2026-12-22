#pragma once

#include <cstdint>
#include <cmath>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include "pksc_format.h"
#include "math3d.h"

namespace col {

struct HitInfo {
    bool hit = false;
    float dist = 1e30f;
    m3d::Vec3 point{};
    m3d::Vec3 normal{0.0f, 1.0f, 0.0f};
};

struct SphereResult {
    m3d::Vec3 pos{};
    bool grounded = false;
    m3d::Vec3 groundNormal{0.0f, 1.0f, 0.0f};
    bool hitWall = false;
    m3d::Vec3 wallNormal{0.0f, 0.0f, 1.0f};
};

// Fast 2D XZ uniform spatial hash grid over opaque scene instances.
// Keeps memory tiny (<4 MiB even for Level_0's 36k instances) by transforming
// only nearby candidate triangles on the fly from the CPU-readable vertex/index buffers.
struct SceneCollider {
    static constexpr float kCellSize = 16.0f;

    const pksc::Vertex* verts = nullptr;
    const uint32_t* indices = nullptr;
    const std::vector<pksc::MeshDesc>* meshes = nullptr;
    const std::vector<pksc::MatDesc>* mats = nullptr;
    const std::vector<pksc::InstanceDesc>* instances = nullptr;

    std::unordered_map<int64_t, std::vector<uint32_t>> grid;
    mutable std::vector<uint32_t> visitStamp;
    mutable uint32_t curStamp = 1;

    static int64_t cellKey(int32_t cx, int32_t cz) {
        return (static_cast<int64_t>(cx) << 32) ^ (static_cast<uint32_t>(cz));
    }

    static int32_t toCell(float v) {
        return static_cast<int32_t>(std::floor(v / kCellSize));
    }

    void clear() {
        verts = nullptr;
        indices = nullptr;
        meshes = nullptr;
        mats = nullptr;
        instances = nullptr;
        grid.clear();
        visitStamp.clear();
        curStamp = 1;
    }

    void build(const pksc::Vertex* v, const uint32_t* ix,
               const std::vector<pksc::MeshDesc>* ms,
               const std::vector<pksc::MatDesc>* mt,
               const std::vector<pksc::InstanceDesc>* insts) {
        clear();
        verts = v;
        indices = ix;
        meshes = ms;
        mats = mt;
        instances = insts;
        if (!v || !ix || !ms || !mt || !insts) return;

        visitStamp.assign(insts->size(), 0);
        grid.reserve(insts->size() / 2 + 256);

        for (uint32_t i = 0; i < insts->size(); ++i) {
            const auto& inst = (*insts)[i];
            if (inst.mesh_id >= ms->size() || inst.mat_id >= mt->size()) continue;
            // Skip alpha-cutout foliage cards from solid collision
            if ((*mt)[inst.mat_id].flags & pksc::kMatFlagAlphaClip) continue;

            int32_t x0 = toCell(inst.world_aabb_min[0]);
            int32_t x1 = toCell(inst.world_aabb_max[0]);
            int32_t z0 = toCell(inst.world_aabb_min[2]);
            int32_t z1 = toCell(inst.world_aabb_max[2]);
            // Clamp huge skybox/ocean slabs from exploding cell counts
            if ((x1 - x0) > 48 || (z1 - z0) > 48) {
                // Skip massive background slabs (>768m across) unless flat ground
                float h = inst.world_aabb_max[1] - inst.world_aabb_min[1];
                if (h > 40.0f) continue;
                x0 = std::max(x0, -24); x1 = std::min(x1, 24);
                z0 = std::max(z0, -24); z1 = std::min(z1, 24);
            }
            for (int32_t cz = z0; cz <= z1; ++cz) {
                for (int32_t cx = x0; cx <= x1; ++cx) {
                    grid[cellKey(cx, cz)].push_back(i);
                }
            }
        }
    }

    static m3d::Vec3 xformPoint(const float m[16], const float p[3]) {
        return {
            m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12],
            m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13],
            m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14],
        };
    }

    // Real-Time Collision Detection (Ericson) closest point on triangle ABC to P
    static m3d::Vec3 closestPointOnTriangle(const m3d::Vec3& p, const m3d::Vec3& a, const m3d::Vec3& b, const m3d::Vec3& c) {
        m3d::Vec3 ab = b - a;
        m3d::Vec3 ac = c - a;
        m3d::Vec3 ap = p - a;
        float d1 = m3d::dot(ab, ap);
        float d2 = m3d::dot(ac, ap);
        if (d1 <= 0.0f && d2 <= 0.0f) return a;

        m3d::Vec3 bp = p - b;
        float d3 = m3d::dot(ab, bp);
        float d4 = m3d::dot(ac, bp);
        if (d3 >= 0.0f && d4 <= d3) return b;

        float vc = d1 * d4 - d3 * d2;
        if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
            float v = d1 / (d1 - d3);
            return a + ab * v;
        }

        m3d::Vec3 cp = p - c;
        float d5 = m3d::dot(ab, cp);
        float d6 = m3d::dot(ac, cp);
        if (d6 >= 0.0f && d5 <= d6) return c;

        float vb = d5 * d2 - d1 * d6;
        if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
            float w = d2 / (d2 - d6);
            return a + ac * w;
        }

        float va = d3 * d6 - d5 * d4;
        if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
            float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
            return b + (c - b) * w;
        }

        float denom = 1.0f / (va + vb + vc);
        float v = vb * denom;
        float w = vc * denom;
        return a + ab * v + ac * w;
    }

    // Resolve capsule approximated as two stacked spheres (feet + chest) against nearby triangles
    SphereResult resolvePlayer(m3d::Vec3 feetPos, float radius, float height) const {
        SphereResult res{};
        res.pos = feetPos;
        if (!verts || !indices || !instances || grid.empty()) return res;

        // Walkable slope <= 50 deg (cos(50 deg) ~= 0.6428), matching PEAK's CharacterMovement.maxAngle
        constexpr float kWalkableNy = 0.6428f;
        const float sphereOffsets[2] = { radius, std::max(radius, height - radius) };

        for (int iter = 0; iter < 3; ++iter) {
            m3d::Vec3 minP = { res.pos.x - radius - 0.1f, res.pos.y - 0.1f, res.pos.z - radius - 0.1f };
            m3d::Vec3 maxP = { res.pos.x + radius + 0.1f, res.pos.y + height + 0.1f, res.pos.z + radius + 0.1f };

            int32_t x0 = toCell(minP.x), x1 = toCell(maxP.x);
            int32_t z0 = toCell(minP.z), z1 = toCell(maxP.z);

            uint32_t stamp = ++curStamp;
            if (stamp == 0) {
                std::fill(visitStamp.begin(), visitStamp.end(), 0);
                stamp = ++curStamp;
            }

            bool anyPush = false;
            for (int32_t cz = z0; cz <= z1; ++cz) {
                for (int32_t cx = x0; cx <= x1; ++cx) {
                    auto it = grid.find(cellKey(cx, cz));
                    if (it == grid.end()) continue;
                    for (uint32_t instId : it->second) {
                        if (visitStamp[instId] == stamp) continue;
                        visitStamp[instId] = stamp;

                        const auto& inst = (*instances)[instId];
                        if (inst.world_aabb_max[0] < minP.x || inst.world_aabb_min[0] > maxP.x ||
                            inst.world_aabb_max[1] < minP.y || inst.world_aabb_min[1] > maxP.y ||
                            inst.world_aabb_max[2] < minP.z || inst.world_aabb_min[2] > maxP.z) {
                            continue;
                        }

                        const auto& mesh = (*meshes)[inst.mesh_id];
                        const uint32_t baseV = mesh.vtx_offset;
                        const uint32_t baseI = mesh.idx_offset;
                        const uint32_t triCount = mesh.idx_count / 3;

                        for (uint32_t t = 0; t < triCount; ++t) {
                            uint32_t i0 = baseV + indices[baseI + t * 3 + 0];
                            uint32_t i1 = baseV + indices[baseI + t * 3 + 1];
                            uint32_t i2 = baseV + indices[baseI + t * 3 + 2];
                            m3d::Vec3 a = xformPoint(inst.world_mat, verts[i0].pos);
                            m3d::Vec3 b = xformPoint(inst.world_mat, verts[i1].pos);
                            m3d::Vec3 c = xformPoint(inst.world_mat, verts[i2].pos);

                            // Fast triangle AABB reject
                            float tx0 = std::min({a.x, b.x, c.x});
                            float tx1 = std::max({a.x, b.x, c.x});
                            if (tx1 < minP.x || tx0 > maxP.x) continue;
                            float ty0 = std::min({a.y, b.y, c.y});
                            float ty1 = std::max({a.y, b.y, c.y});
                            if (ty1 < minP.y || ty0 > maxP.y) continue;
                            float tz0 = std::min({a.z, b.z, c.z});
                            float tz1 = std::max({a.z, b.z, c.z});
                            if (tz1 < minP.z || tz0 > maxP.z) continue;

                            for (int s = 0; s < 2; ++s) {
                                m3d::Vec3 center = { res.pos.x, res.pos.y + sphereOffsets[s], res.pos.z };
                                m3d::Vec3 q = closestPointOnTriangle(center, a, b, c);
                                m3d::Vec3 diff = center - q;
                                float d2 = m3d::dot(diff, diff);
                                if (d2 < radius * radius && d2 > 1e-10f) {
                                    float d = std::sqrt(d2);
                                    m3d::Vec3 n = diff * (1.0f / d);
                                    float push = radius - d;
                                    res.pos = res.pos + n * push;
                                    anyPush = true;
                                    if (n.y >= kWalkableNy && s == 0) {
                                        res.grounded = true;
                                        res.groundNormal = n;
                                    } else if (std::fabs(n.y) < kWalkableNy) {
                                        res.hitWall = true;
                                        res.wallNormal = n;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!anyPush) break;
        }
        return res;
    }

    // Raycast against scene triangles (for wall-climb grabbing and ground snap)
    HitInfo raycast(m3d::Vec3 origin, m3d::Vec3 dir, float maxDist) const {
        HitInfo best{};
        best.dist = maxDist;
        if (!verts || !indices || !instances || grid.empty()) return best;

        m3d::Vec3 endP = origin + dir * maxDist;
        float rminX = std::min(origin.x, endP.x) - 0.1f;
        float rmaxX = std::max(origin.x, endP.x) + 0.1f;
        float rminY = std::min(origin.y, endP.y) - 0.1f;
        float rmaxY = std::max(origin.y, endP.y) + 0.1f;
        float rminZ = std::min(origin.z, endP.z) - 0.1f;
        float rmaxZ = std::max(origin.z, endP.z) + 0.1f;

        int32_t x0 = toCell(rminX), x1 = toCell(rmaxX);
        int32_t z0 = toCell(rminZ), z1 = toCell(rmaxZ);

        uint32_t stamp = ++curStamp;
        if (stamp == 0) {
            std::fill(visitStamp.begin(), visitStamp.end(), 0);
            stamp = ++curStamp;
        }

        for (int32_t cz = z0; cz <= z1; ++cz) {
            for (int32_t cx = x0; cx <= x1; ++cx) {
                auto it = grid.find(cellKey(cx, cz));
                if (it == grid.end()) continue;
                for (uint32_t instId : it->second) {
                    if (visitStamp[instId] == stamp) continue;
                    visitStamp[instId] = stamp;

                    const auto& inst = (*instances)[instId];
                    if (inst.world_aabb_max[0] < rminX || inst.world_aabb_min[0] > rmaxX ||
                        inst.world_aabb_max[1] < rminY || inst.world_aabb_min[1] > rmaxY ||
                        inst.world_aabb_max[2] < rminZ || inst.world_aabb_min[2] > rmaxZ) {
                        continue;
                    }

                    const auto& mesh = (*meshes)[inst.mesh_id];
                    const uint32_t baseV = mesh.vtx_offset;
                    const uint32_t baseI = mesh.idx_offset;
                    const uint32_t triCount = mesh.idx_count / 3;

                    for (uint32_t t = 0; t < triCount; ++t) {
                        uint32_t i0 = baseV + indices[baseI + t * 3 + 0];
                        uint32_t i1 = baseV + indices[baseI + t * 3 + 1];
                        uint32_t i2 = baseV + indices[baseI + t * 3 + 2];
                        m3d::Vec3 a = xformPoint(inst.world_mat, verts[i0].pos);
                        m3d::Vec3 b = xformPoint(inst.world_mat, verts[i1].pos);
                        m3d::Vec3 c = xformPoint(inst.world_mat, verts[i2].pos);

                        // Moller-Trumbore (two-sided)
                        m3d::Vec3 e1 = b - a;
                        m3d::Vec3 e2 = c - a;
                        m3d::Vec3 h = m3d::cross(dir, e2);
                        float det = m3d::dot(e1, h);
                        if (std::fabs(det) < 1e-6f) continue;
                        float invDet = 1.0f / det;
                        m3d::Vec3 s = origin - a;
                        float u = invDet * m3d::dot(s, h);
                        if (u < 0.0f || u > 1.0f) continue;
                        m3d::Vec3 q = m3d::cross(s, e1);
                        float v = invDet * m3d::dot(dir, q);
                        if (v < 0.0f || u + v > 1.0f) continue;
                        float dist = invDet * m3d::dot(e2, q);
                        if (dist > 0.05f && dist < best.dist) {
                            best.hit = true;
                            best.dist = dist;
                            best.point = origin + dir * dist;
                            m3d::Vec3 fn = m3d::normalize(m3d::cross(e1, e2));
                            if (m3d::dot(fn, dir) > 0.0f) fn = fn * -1.0f;
                            best.normal = fn;
                        }
                    }
                }
            }
        }
        return best;
    }
};

} // namespace col
