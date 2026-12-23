#pragma once

#include <cstdint>
#include <cstring>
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

// Scale-invariant flat 16x16 local-AABB XZ triangle CSR grid for large meshes (>64 tris).
// Completely immune to centimeter/millimeter FBX mesh scales (e.g. 0.005x) and zero unordered_map hashing!
struct MeshTriGrid {
    static constexpr int32_t kDim = 16;
    static constexpr int32_t kCells = kDim * kDim;
    bool built = false;
    float minX = 0.0f, minZ = 0.0f;
    float invDx = 1.0f, invDz = 1.0f;
    uint32_t offsets[kCells + 1] = {};
    std::vector<uint32_t> triIds;

    int32_t cellX(float x) const {
        return std::clamp<int32_t>(static_cast<int32_t>(std::floor((x - minX) * invDx)), 0, kDim - 1);
    }
    int32_t cellZ(float z) const {
        return std::clamp<int32_t>(static_cast<int32_t>(std::floor((z - minZ) * invDz)), 0, kDim - 1);
    }
};

struct InvMat4 {
    float m[16];
    bool valid = false;
};

inline InvMat4 invertAffine(const float a[16]) {
    InvMat4 out{};
    // Compute inverse of upper-left 3x3
    float a00 = a[0], a01 = a[4], a02 = a[8];
    float a10 = a[1], a11 = a[5], a12 = a[9];
    float a20 = a[2], a21 = a[6], a22 = a[10];
    float det = a00 * (a11 * a22 - a12 * a21)
              - a01 * (a10 * a22 - a12 * a20)
              + a02 * (a10 * a21 - a11 * a20);
    if (std::fabs(det) < 1e-8f) return out;
    float invD = 1.0f / det;
    float i00 = (a11 * a22 - a12 * a21) * invD;
    float i01 = (a02 * a21 - a01 * a22) * invD;
    float i02 = (a01 * a12 - a02 * a11) * invD;
    float i10 = (a12 * a20 - a10 * a22) * invD;
    float i11 = (a00 * a22 - a02 * a20) * invD;
    float i12 = (a02 * a10 - a00 * a12) * invD;
    float i20 = (a10 * a21 - a11 * a20) * invD;
    float i21 = (a01 * a20 - a00 * a21) * invD;
    float i22 = (a00 * a11 - a01 * a10) * invD;

    float tx = a[12], ty = a[13], tz = a[14];
    out.m[0] = i00; out.m[4] = i01; out.m[8]  = i02; out.m[12] = -(i00 * tx + i01 * ty + i02 * tz);
    out.m[1] = i10; out.m[5] = i11; out.m[9]  = i12; out.m[13] = -(i10 * tx + i11 * ty + i12 * tz);
    out.m[2] = i20; out.m[6] = i21; out.m[10] = i22; out.m[14] = -(i20 * tx + i21 * ty + i22 * tz);
    out.m[3] = 0.0f; out.m[7] = 0.0f; out.m[11] = 0.0f; out.m[15] = 1.0f;
    out.valid = true;
    return out;
}

struct SceneCollider {
    static constexpr float kCellSize = 16.0f;

    const pksc::Vertex* verts = nullptr;
    const uint32_t* indices = nullptr;
    const std::vector<pksc::MeshDesc>* meshes = nullptr;
    const std::vector<pksc::MatDesc>* mats = nullptr;
    const std::vector<pksc::InstanceDesc>* instances = nullptr;

    std::unordered_map<int64_t, std::vector<uint32_t>> grid;
    std::vector<MeshTriGrid> meshGrids;
    std::vector<InvMat4> instInvMats;
    mutable std::vector<uint32_t> visitStamp;
    mutable uint32_t curStamp = 1;

    static int64_t cellKey(int32_t cx, int32_t cz) {
        return (static_cast<int64_t>(cx) << 32) ^ static_cast<uint32_t>(cz);
    }
    static int32_t toCell(float v) {
        return static_cast<int32_t>(std::floor(v / kCellSize));
    }

    void clear() {
        verts = nullptr; indices = nullptr;
        meshes = nullptr; mats = nullptr; instances = nullptr;
        grid.clear();
        meshGrids.clear();
        instInvMats.clear();
        visitStamp.clear();
        curStamp = 1;
    }

    static m3d::Vec3 xformPoint(const float m[16], const float p[3]) {
        return {
            m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12],
            m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13],
            m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14],
        };
    }

    void build(const pksc::Vertex* v, const uint32_t* ix,
               const std::vector<pksc::MeshDesc>* ms,
               const std::vector<pksc::MatDesc>* mt,
               const std::vector<pksc::InstanceDesc>* insts) {
        clear();
        verts = v; indices = ix; meshes = ms; mats = mt; instances = insts;
        if (!v || !ix || !ms || !mt || !insts) return;

        // Build scale-invariant flat 16x16 CSR local triangle grids for all meshes with > 64 triangles
        meshGrids.resize(ms->size());
        uint32_t counts[MeshTriGrid::kCells];
        uint32_t writePos[MeshTriGrid::kCells];
        for (size_t mi = 0; mi < ms->size(); ++mi) {
            const auto& mesh = (*ms)[mi];
            uint32_t tc = mesh.idx_count / 3;
            if (tc <= 64) continue;
            float spanX = mesh.aabb_max[0] - mesh.aabb_min[0];
            float spanZ = mesh.aabb_max[2] - mesh.aabb_min[2];
            if (spanX < 1e-4f || spanZ < 1e-4f) continue;

            auto& mg = meshGrids[mi];
            mg.built = true;
            mg.minX = mesh.aabb_min[0];
            mg.minZ = mesh.aabb_min[2];
            mg.invDx = static_cast<float>(MeshTriGrid::kDim) / spanX;
            mg.invDz = static_cast<float>(MeshTriGrid::kDim) / spanZ;
            std::memset(counts, 0, sizeof(counts));

            uint32_t baseV = mesh.vtx_offset;
            uint32_t baseI = mesh.idx_offset;
            for (uint32_t t = 0; t < tc; ++t) {
                const float* p0 = v[baseV + ix[baseI + t * 3 + 0]].pos;
                const float* p1 = v[baseV + ix[baseI + t * 3 + 1]].pos;
                const float* p2 = v[baseV + ix[baseI + t * 3 + 2]].pos;
                int32_t x0 = mg.cellX(std::min({p0[0], p1[0], p2[0]}));
                int32_t x1 = mg.cellX(std::max({p0[0], p1[0], p2[0]}));
                int32_t z0 = mg.cellZ(std::min({p0[2], p1[2], p2[2]}));
                int32_t z1 = mg.cellZ(std::max({p0[2], p1[2], p2[2]}));
                for (int32_t cz = z0; cz <= z1; ++cz) {
                    for (int32_t cx = x0; cx <= x1; ++cx) {
                        counts[cz * MeshTriGrid::kDim + cx]++;
                    }
                }
            }
            uint32_t total = 0;
            for (int32_t c = 0; c < MeshTriGrid::kCells; ++c) {
                mg.offsets[c] = total;
                writePos[c] = total;
                total += counts[c];
            }
            mg.offsets[MeshTriGrid::kCells] = total;
            mg.triIds.resize(total);
            for (uint32_t t = 0; t < tc; ++t) {
                const float* p0 = v[baseV + ix[baseI + t * 3 + 0]].pos;
                const float* p1 = v[baseV + ix[baseI + t * 3 + 1]].pos;
                const float* p2 = v[baseV + ix[baseI + t * 3 + 2]].pos;
                int32_t x0 = mg.cellX(std::min({p0[0], p1[0], p2[0]}));
                int32_t x1 = mg.cellX(std::max({p0[0], p1[0], p2[0]}));
                int32_t z0 = mg.cellZ(std::min({p0[2], p1[2], p2[2]}));
                int32_t z1 = mg.cellZ(std::max({p0[2], p1[2], p2[2]}));
                for (int32_t cz = z0; cz <= z1; ++cz) {
                    for (int32_t cx = x0; cx <= x1; ++cx) {
                        mg.triIds[writePos[cz * MeshTriGrid::kDim + cx]++] = t;
                    }
                }
            }
        }

        visitStamp.assign(insts->size(), 0);
        instInvMats.resize(insts->size());
        grid.reserve(insts->size() / 2 + 256);

        for (uint32_t i = 0; i < insts->size(); ++i) {
            const auto& inst = (*insts)[i];
            if (inst.mesh_id >= ms->size() || inst.mat_id >= mt->size()) continue;
            // Skip non-solid foliage cards and ocean water planes from solid ground/wall collision
            if ((*mt)[inst.mat_id].flags & (pksc::kMatFlagAlphaClip | pksc::kMatFlagWater)) continue;

            if (meshGrids[inst.mesh_id].built) {
                instInvMats[i] = invertAffine(inst.world_mat);
            }

            int32_t x0 = toCell(inst.world_aabb_min[0]);
            int32_t x1 = toCell(inst.world_aabb_max[0]);
            int32_t z0 = toCell(inst.world_aabb_min[2]);
            int32_t z1 = toCell(inst.world_aabb_max[2]);
            if ((x1 - x0) > 48 || (z1 - z0) > 48) {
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

    static m3d::Vec3 closestPointOnTriangle(const m3d::Vec3& p, const m3d::Vec3& a, const m3d::Vec3& b, const m3d::Vec3& c) {
        m3d::Vec3 ab = b - a, ac = c - a, ap = p - a;
        float d1 = m3d::dot(ab, ap), d2 = m3d::dot(ac, ap);
        if (d1 <= 0.0f && d2 <= 0.0f) return a;
        m3d::Vec3 bp = p - b;
        float d3 = m3d::dot(ab, bp), d4 = m3d::dot(ac, bp);
        if (d3 >= 0.0f && d4 <= d3) return b;
        float vc = d1 * d4 - d3 * d2;
        if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return a + ab * (d1 / (d1 - d3));
        m3d::Vec3 cp = p - c;
        float d5 = m3d::dot(ab, cp), d6 = m3d::dot(ac, cp);
        if (d6 >= 0.0f && d5 <= d6) return c;
        float vb = d5 * d2 - d1 * d6;
        if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return a + ac * (d2 / (d2 - d6));
        float va = d3 * d6 - d5 * d4;
        if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
            return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
        }
        float denom = 1.0f / (va + vb + vc);
        return a + ab * (vb * denom) + ac * (vc * denom);
    }

    template <typename Fn>
    void forEachCandidateTri(uint32_t instId, const m3d::Vec3& minP, const m3d::Vec3& maxP, Fn&& fn) const {
        const auto& inst = (*instances)[instId];
        const auto& mesh = (*meshes)[inst.mesh_id];
        const auto& mg = meshGrids[inst.mesh_id];
        if (!mg.built || !instInvMats[instId].valid) {
            uint32_t tc = mesh.idx_count / 3;
            for (uint32_t t = 0; t < tc; ++t) fn(t);
            return;
        }
        // Transform the 8 corners of the world query AABB into mesh local space
        const float* im = instInvMats[instId].m;
        float lx0 = 1e30f, lx1 = -1e30f, lz0 = 1e30f, lz1 = -1e30f;
        for (int ix = 0; ix < 2; ++ix) {
            for (int iy = 0; iy < 2; ++iy) {
                for (int iz = 0; iz < 2; ++iz) {
                    float pt[3] = { ix ? maxP.x : minP.x, iy ? maxP.y : minP.y, iz ? maxP.z : minP.z };
                    m3d::Vec3 lp = xformPoint(im, pt);
                    lx0 = std::min(lx0, lp.x); lx1 = std::max(lx1, lp.x);
                    lz0 = std::min(lz0, lp.z); lz1 = std::max(lz1, lp.z);
                }
            }
        }
        int32_t cx0 = mg.cellX(lx0), cx1 = mg.cellX(lx1);
        int32_t cz0 = mg.cellZ(lz0), cz1 = mg.cellZ(lz1);
        if ((cx1 - cx0 + 1) * (cz1 - cz0 + 1) >= 48) {
            uint32_t tc = mesh.idx_count / 3;
            for (uint32_t t = 0; t < tc; ++t) fn(t);
            return;
        }
        for (int32_t cz = cz0; cz <= cz1; ++cz) {
            int32_t row = cz * MeshTriGrid::kDim;
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                uint32_t b = mg.offsets[row + cx];
                uint32_t e = mg.offsets[row + cx + 1];
                for (uint32_t k = b; k < e; ++k) fn(mg.triIds[k]);
            }
        }
    }

    SphereResult resolvePlayer(m3d::Vec3 feetPos, float radius, float height) const {
        SphereResult res{};
        res.pos = feetPos;
        if (!verts || !indices || !instances || grid.empty()) return res;

        constexpr float kWalkableNy = 0.6428f; // 50 deg
        const float sphereOffsets[2] = { radius, std::max(radius, height - radius) };

        for (int iter = 0; iter < 3; ++iter) {
            m3d::Vec3 minP = { res.pos.x - radius - 0.1f, res.pos.y - 0.1f, res.pos.z - radius - 0.1f };
            m3d::Vec3 maxP = { res.pos.x + radius + 0.1f, res.pos.y + height + 0.1f, res.pos.z + radius + 0.1f };

            int32_t x0 = toCell(minP.x), x1 = toCell(maxP.x);
            int32_t z0 = toCell(minP.z), z1 = toCell(maxP.z);

            uint32_t stamp = ++curStamp;
            if (stamp == 0) { std::fill(visitStamp.begin(), visitStamp.end(), 0); stamp = ++curStamp; }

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

                        forEachCandidateTri(instId, minP, maxP, [&](uint32_t t) {
                            m3d::Vec3 a = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 0]].pos);
                            m3d::Vec3 b = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 1]].pos);
                            m3d::Vec3 c = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 2]].pos);
                            if (std::max({a.x, b.x, c.x}) < minP.x || std::min({a.x, b.x, c.x}) > maxP.x) return;
                            if (std::max({a.y, b.y, c.y}) < minP.y || std::min({a.y, b.y, c.y}) > maxP.y) return;
                            if (std::max({a.z, b.z, c.z}) < minP.z || std::min({a.z, b.z, c.z}) > maxP.z) return;

                            for (int s = 0; s < 2; ++s) {
                                m3d::Vec3 center = { res.pos.x, res.pos.y + sphereOffsets[s], res.pos.z };
                                m3d::Vec3 q = closestPointOnTriangle(center, a, b, c);
                                m3d::Vec3 diff = center - q;
                                float d2 = m3d::dot(diff, diff);
                                if (d2 < radius * radius && d2 > 1e-10f) {
                                    float d = std::sqrt(d2);
                                    m3d::Vec3 n = diff * (1.0f / d);
                                    res.pos = res.pos + n * (radius - d);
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
                        });
                    }
                }
            }
            if (!anyPush) break;
        }
        return res;
    }

    HitInfo raycast(m3d::Vec3 origin, m3d::Vec3 dir, float maxDist) const {
        HitInfo best{};
        best.dist = maxDist;
        if (!verts || !indices || !instances || grid.empty()) return best;

        m3d::Vec3 endP = origin + dir * maxDist;
        m3d::Vec3 minP = { std::min(origin.x, endP.x) - 0.1f, std::min(origin.y, endP.y) - 0.1f, std::min(origin.z, endP.z) - 0.1f };
        m3d::Vec3 maxP = { std::max(origin.x, endP.x) + 0.1f, std::max(origin.y, endP.y) + 0.1f, std::max(origin.z, endP.z) + 0.1f };

        int32_t x0 = toCell(minP.x), x1 = toCell(maxP.x);
        int32_t z0 = toCell(minP.z), z1 = toCell(maxP.z);

        uint32_t stamp = ++curStamp;
        if (stamp == 0) { std::fill(visitStamp.begin(), visitStamp.end(), 0); stamp = ++curStamp; }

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

                    forEachCandidateTri(instId, minP, maxP, [&](uint32_t t) {
                        m3d::Vec3 a = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 0]].pos);
                        m3d::Vec3 b = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 1]].pos);
                        m3d::Vec3 c = xformPoint(inst.world_mat, verts[baseV + indices[baseI + t * 3 + 2]].pos);

                        m3d::Vec3 e1 = b - a, e2 = c - a;
                        m3d::Vec3 h = m3d::cross(dir, e2);
                        float det = m3d::dot(e1, h);
                        if (std::fabs(det) < 1e-6f) return;
                        float invDet = 1.0f / det;
                        m3d::Vec3 s = origin - a;
                        float u = invDet * m3d::dot(s, h);
                        if (u < 0.0f || u > 1.0f) return;
                        m3d::Vec3 q = m3d::cross(s, e1);
                        float v = invDet * m3d::dot(dir, q);
                        if (v < 0.0f || u + v > 1.0f) return;
                        float dist = invDet * m3d::dot(e2, q);
                        if (dist > 0.05f && dist < best.dist) {
                            best.hit = true;
                            best.dist = dist;
                            best.point = origin + dir * dist;
                            m3d::Vec3 fn = m3d::normalize(m3d::cross(e1, e2));
                            if (m3d::dot(fn, dir) > 0.0f) fn = fn * -1.0f;
                            best.normal = fn;
                        }
                    });
                }
            }
        }
        return best;
    }
};

} // namespace col
