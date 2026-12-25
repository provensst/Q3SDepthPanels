#pragma once

#include <cmath>
#include <cstring>
#include <openxr/openxr.h>

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }

inline float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}
inline float Length(const Vec3& a) { return std::sqrt(Dot(a, a)); }
inline Vec3 Normalize(const Vec3& a) {
    float len = Length(a);
    return (len > 1e-6f) ? a * (1.0f / len) : Vec3{0.0f, 0.0f, 0.0f};
}

inline Vec3 Rotate(const XrQuaternionf& q, const Vec3& v) {
    Vec3 u{q.x, q.y, q.z};
    float s = q.w;
    return u * (2.0f * Dot(u, v))
         + v * (s * s - Dot(u, u))
         + Cross(u, v) * (2.0f * s);
}

inline XrQuaternionf QuatConjugate(const XrQuaternionf& q) {
    return {-q.x, -q.y, -q.z, q.w};
}

inline XrQuaternionf QuatMul(const XrQuaternionf& a, const XrQuaternionf& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z
    };
}

inline XrQuaternionf QuatLookAtYUp(const Vec3& forwardRaw) {
    Vec3 f = Normalize(forwardRaw);
    float yaw = std::atan2(f.x, f.z);
    float half = yaw * 0.5f;
    return {0.0f, std::sin(half), 0.0f, std::cos(half)};
}

// Column-major 4x4 matrix (OpenGL convention)
struct Mat4 {
    float m[16] = {};

    static Mat4 Identity() {
        Mat4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
        return r;
    }

    static Mat4 Translation(const Vec3& t) {
        Mat4 r = Identity();
        r.m[12] = t.x;
        r.m[13] = t.y;
        r.m[14] = t.z;
        return r;
    }

    static Mat4 Scale(const Vec3& s) {
        Mat4 r;
        r.m[0] = s.x;
        r.m[5] = s.y;
        r.m[10] = s.z;
        r.m[15] = 1.0f;
        return r;
    }

    static Mat4 FromQuat(const XrQuaternionf& q) {
        Mat4 r = Identity();
        const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
        const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
        const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;

        r.m[0] = 1.0f - 2.0f * (yy + zz);
        r.m[1] = 2.0f * (xy + wz);
        r.m[2] = 2.0f * (xz - wy);

        r.m[4] = 2.0f * (xy - wz);
        r.m[5] = 1.0f - 2.0f * (xx + zz);
        r.m[6] = 2.0f * (yz + wx);

        r.m[8] = 2.0f * (xz + wy);
        r.m[9] = 2.0f * (yz - wx);
        r.m[10] = 1.0f - 2.0f * (xx + yy);
        return r;
    }

    static Mat4 FromPose(const XrPosef& p) {
        Mat4 t = Translation({p.position.x, p.position.y, p.position.z});
        Mat4 r = FromQuat(p.orientation);
        return Mul(t, r);
    }

    static Mat4 InverseRigid(const XrPosef& p) {
        XrQuaternionf invQ = QuatConjugate(p.orientation);
        Mat4 invR = FromQuat(invQ);
        Vec3 invT = Rotate(invQ, {-p.position.x, -p.position.y, -p.position.z});
        invR.m[12] = invT.x;
        invR.m[13] = invT.y;
        invR.m[14] = invT.z;
        return invR;
    }

    // OpenGL asymmetric projection matrix supporting farZ == INFINITY for XR_META_environment_depth
    static Mat4 ProjectionFromFov(const XrFovf& fov, float nearZ, float farZ) {
        const float tanL = std::tan(fov.angleLeft);
        const float tanR = std::tan(fov.angleRight);
        const float tanD = std::tan(fov.angleDown);
        const float tanU = std::tan(fov.angleUp);

        const float w = tanR - tanL;
        const float h = tanU - tanD;

        Mat4 r;
        r.m[0] = 2.0f / w;
        r.m[5] = 2.0f / h;
        r.m[8] = (tanR + tanL) / w;
        r.m[9] = (tanU + tanD) / h;
        r.m[11] = -1.0f;

        if (std::isinf(farZ) || farZ <= nearZ) {
            // Exact infinite projection quadrant specified by Meta XR_META_environment_depth docs
            r.m[10] = -1.0f;
            r.m[14] = -2.0f * nearZ;
        } else {
            r.m[10] = -(farZ + nearZ) / (farZ - nearZ);
            r.m[14] = -(2.0f * farZ * nearZ) / (farZ - nearZ);
        }
        return r;
    }

    static Mat4 Mul(const Mat4& a, const Mat4& b) {
        Mat4 r;
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                r.m[col * 4 + row] =
                    a.m[0 * 4 + row] * b.m[col * 4 + 0] +
                    a.m[1 * 4 + row] * b.m[col * 4 + 1] +
                    a.m[2 * 4 + row] * b.m[col * 4 + 2] +
                    a.m[3 * 4 + row] * b.m[col * 4 + 3];
            }
        }
        return r;
    }
};
