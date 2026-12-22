#pragma once

#include <cmath>
#include <cstring>

namespace m3d {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
};

inline float dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline Vec3 normalize(const Vec3& v) {
    float l = std::sqrt(dot(v, v));
    return l > 1e-6f ? v * (1.0f / l) : Vec3{0.0f, 1.0f, 0.0f};
}

// Column-major 4x4 matrix matching GLSL / deko3d / PKSC
struct Mat4 {
    float m[16] = {};

    static Mat4 identity() {
        Mat4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    static Mat4 fromPtr(const float* p) {
        Mat4 r;
        std::memcpy(r.m, p, sizeof(r.m));
        return r;
    }

    static Mat4 mul(const Mat4& a, const Mat4& b) {
        Mat4 r;
        for (int c = 0; c < 4; ++c) {
            const float b0 = b.m[c * 4 + 0];
            const float b1 = b.m[c * 4 + 1];
            const float b2 = b.m[c * 4 + 2];
            const float b3 = b.m[c * 4 + 3];
            r.m[c * 4 + 0] = a.m[0] * b0 + a.m[4] * b1 + a.m[8] * b2 + a.m[12] * b3;
            r.m[c * 4 + 1] = a.m[1] * b0 + a.m[5] * b1 + a.m[9] * b2 + a.m[13] * b3;
            r.m[c * 4 + 2] = a.m[2] * b0 + a.m[6] * b1 + a.m[10] * b2 + a.m[14] * b3;
            r.m[c * 4 + 3] = a.m[3] * b0 + a.m[7] * b1 + a.m[11] * b2 + a.m[15] * b3;
        }
        return r;
    }

    // Left-handed perspective (depth 0..1) matching Unity world coords (+Z forward, +Y up, +X right)
    static Mat4 perspectiveLH_ZO(float fovYRad, float aspect, float zNear, float zFar) {
        float f = 1.0f / std::tan(fovYRad * 0.5f);
        Mat4 r;
        r.m[0] = f / aspect;
        r.m[5] = f;
        r.m[10] = zFar / (zFar - zNear);
        r.m[11] = 1.0f;
        r.m[14] = -(zNear * zFar) / (zFar - zNear);
        return r;
    }

    // Left-handed orthographic (depth 0..1) for directional sun shadow map
    static Mat4 orthoLH_ZO(float left, float right, float bottom, float top, float zNear, float zFar) {
        Mat4 r = identity();
        r.m[0]  = 2.0f / (right - left);
        r.m[5]  = 2.0f / (top - bottom);
        r.m[10] = 1.0f / (zFar - zNear);
        r.m[12] = -(right + left) / (right - left);
        r.m[13] = -(top + bottom) / (top - bottom);
        r.m[14] = -zNear / (zFar - zNear);
        return r;
    }

    static Mat4 lookAtLH(const Vec3& eye, const Vec3& target, const Vec3& up) {
        Vec3 f = normalize(target - eye);
        Vec3 s = normalize(cross(up, f));
        Vec3 u = cross(f, s);
        Mat4 r = identity();
        r.m[0] = s.x; r.m[4] = s.y; r.m[8]  = s.z; r.m[12] = -dot(s, eye);
        r.m[1] = u.x; r.m[5] = u.y; r.m[9]  = u.z; r.m[13] = -dot(u, eye);
        r.m[2] = f.x; r.m[6] = f.y; r.m[10] = f.z; r.m[14] = -dot(f, eye);
        return r;
    }
};

struct Plane {
    float a, b, c, d;
};

struct Frustum {
    Plane p[6];

    static Frustum fromVP(const Mat4& vp) {
        auto row = [&](int r, int c) { return vp.m[c * 4 + r]; };
        Frustum f;
        // Gribb-Hartmann extraction for Z in [0, 1]
        f.p[0] = { row(3,0)+row(0,0), row(3,1)+row(0,1), row(3,2)+row(0,2), row(3,3)+row(0,3) }; // left
        f.p[1] = { row(3,0)-row(0,0), row(3,1)-row(0,1), row(3,2)-row(0,2), row(3,3)-row(0,3) }; // right
        f.p[2] = { row(3,0)+row(1,0), row(3,1)+row(1,1), row(3,2)+row(1,2), row(3,3)+row(1,3) }; // bottom
        f.p[3] = { row(3,0)-row(1,0), row(3,1)-row(1,1), row(3,2)-row(1,2), row(3,3)-row(1,3) }; // top
        f.p[4] = { row(2,0),          row(2,1),          row(2,2),          row(2,3)          }; // near (z >= 0)
        f.p[5] = { row(3,0)-row(2,0), row(3,1)-row(2,1), row(3,2)-row(2,2), row(3,3)-row(2,3) }; // far
        for (int i = 0; i < 6; ++i) {
            float l = std::sqrt(f.p[i].a*f.p[i].a + f.p[i].b*f.p[i].b + f.p[i].c*f.p[i].c);
            if (l > 1e-6f) {
                float inv = 1.0f / l;
                f.p[i].a *= inv; f.p[i].b *= inv; f.p[i].c *= inv; f.p[i].d *= inv;
            }
        }
        return f;
    }

    bool intersectsAABB(const float bmin[3], const float bmax[3]) const {
        for (int i = 0; i < 6; ++i) {
            float px = f_sel(p[i].a, bmax[0], bmin[0]);
            float py = f_sel(p[i].b, bmax[1], bmin[1]);
            float pz = f_sel(p[i].c, bmax[2], bmin[2]);
            if (p[i].a * px + p[i].b * py + p[i].c * pz + p[i].d < 0.0f) {
                return false;
            }
        }
        return true;
    }

private:
    static float f_sel(float n, float hi, float lo) { return n >= 0.0f ? hi : lo; }
};

} // namespace m3d
