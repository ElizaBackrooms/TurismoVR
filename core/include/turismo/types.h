#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace turismo {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kQ12Scale = 4096.0f;
inline constexpr float kQ16Scale = 65536.0f;
inline constexpr int32_t kGt1AngleTurn = 4096;
inline constexpr float kPhysicsHz = 60.0f;
inline constexpr float kPhysicsDt = 1.0f / 60.0f;

enum class RegionCode : uint8_t {
    Unknown = 0,
    Japan = 1,      // SCPS-10045
    Usa = 2,        // SCUS-94194
    Europe = 3      // SCES-00984
};

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    constexpr Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    constexpr Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    constexpr Vec2 operator*(float s) const { return {x * s, y * s}; }
    constexpr float dot(const Vec2& o) const { return x * o.x + y * o.y; }
    float length() const { return std::sqrt(x * x + y * y); }
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    constexpr Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    constexpr Vec3 operator-() const { return {-x, -y, -z}; }
    constexpr Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    constexpr Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
    constexpr Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    constexpr Vec3& operator-=(const Vec3& o) { x -= o.x; y -= o.y; z -= o.z; return *this; }

    constexpr float dot(const Vec3& o) const { return x * o.x + y * o.y + z * o.z; }
    constexpr Vec3 cross(const Vec3& o) const {
        return {
            y * o.z - z * o.y,
            z * o.x - x * o.z,
            x * o.y - y * o.x
        };
    }
    float lengthSq() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(lengthSq()); }
    Vec3 normalized() const {
        const float len = length();
        return (len > 1e-6f) ? (*this / len) : Vec3{0.0f, 0.0f, 0.0f};
    }
};

struct Vec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    static constexpr Quat identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }

    Quat normalized() const {
        const float len = std::sqrt(x * x + y * y + z * z + w * w);
        if (len <= 1e-6f) {
            return identity();
        }
        const float inv = 1.0f / len;
        return {x * inv, y * inv, z * inv, w * inv};
    }

    constexpr Quat conjugate() const { return {-x, -y, -z, w}; }

    constexpr Quat operator*(const Quat& o) const {
        return {
            w * o.x + x * o.w + y * o.z - z * o.y,
            w * o.y - x * o.z + y * o.w + z * o.x,
            w * o.z + x * o.y - y * o.x + z * o.w,
            w * o.w - x * o.x - y * o.y - z * o.z
        };
    }

    Vec3 rotate(const Vec3& v) const {
        const Vec3 qv{x, y, z};
        const Vec3 t = qv.cross(v) * 2.0f;
        return v + (t * w) + qv.cross(t);
    }

    static Quat fromAxisAngle(const Vec3& axis, float radians) {
        const Vec3 n = axis.normalized();
        const float half = 0.5f * radians;
        const float s = std::sin(half);
        return Quat{n.x * s, n.y * s, n.z * s, std::cos(half)}.normalized();
    }

    static Quat slerp(const Quat& a, const Quat& b, float t) {
        float cosTheta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
        Quat bAdj = b;
        if (cosTheta < 0.0f) {
            cosTheta = -cosTheta;
            bAdj = {-b.x, -b.y, -b.z, -b.w};
        }
        if (cosTheta > 0.9995f) {
            return Quat{
                a.x + t * (bAdj.x - a.x),
                a.y + t * (bAdj.y - a.y),
                a.z + t * (bAdj.z - a.z),
                a.w + t * (bAdj.w - a.w)
            }.normalized();
        }
        const float angle = std::acos(std::clamp(cosTheta, -1.0f, 1.0f));
        const float sinAngle = std::sin(angle);
        const float w0 = std::sin((1.0f - t) * angle) / sinAngle;
        const float w1 = std::sin(t * angle) / sinAngle;
        return Quat{
            w0 * a.x + w1 * bAdj.x,
            w0 * a.y + w1 * bAdj.y,
            w0 * a.z + w1 * bAdj.z,
            w0 * a.w + w1 * bAdj.w
        }.normalized();
    }
};

struct Pose {
    Quat orientation = Quat::identity();
    Vec3 position{};

    Pose inverse() const {
        const Quat invQ = orientation.conjugate();
        return {invQ, invQ.rotate(-position)};
    }

    Pose operator*(const Pose& child) const {
        return {
            (orientation * child.orientation).normalized(),
            position + orientation.rotate(child.position)
        };
    }

    Vec3 transformPoint(const Vec3& p) const {
        return position + orientation.rotate(p);
    }

    Vec3 transformDirection(const Vec3& d) const {
        return orientation.rotate(d);
    }

    static Pose lerp(const Pose& a, const Pose& b, float alpha) {
        return {
            Quat::slerp(a.orientation, b.orientation, alpha),
            a.position + (b.position - a.position) * alpha
        };
    }
};

// Column-major 4x4 matrix matching OpenGL / OpenXR conventions.
struct Mat4 {
    std::array<float, 16> m{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };

    static constexpr Mat4 identity() { return Mat4{}; }

    static Mat4 fromPose(const Pose& pose) {
        const Quat q = pose.orientation.normalized();
        const float xx = q.x * q.x;
        const float yy = q.y * q.y;
        const float zz = q.z * q.z;
        const float xy = q.x * q.y;
        const float xz = q.x * q.z;
        const float yz = q.y * q.z;
        const float wx = q.w * q.x;
        const float wy = q.w * q.y;
        const float wz = q.w * q.z;

        Mat4 out{};
        out.m[0] = 1.0f - 2.0f * (yy + zz);
        out.m[1] = 2.0f * (xy + wz);
        out.m[2] = 2.0f * (xz - wy);
        out.m[3] = 0.0f;

        out.m[4] = 2.0f * (xy - wz);
        out.m[5] = 1.0f - 2.0f * (xx + zz);
        out.m[6] = 2.0f * (yz + wx);
        out.m[7] = 0.0f;

        out.m[8] = 2.0f * (xz + wy);
        out.m[9] = 2.0f * (yz - wx);
        out.m[10] = 1.0f - 2.0f * (xx + yy);
        out.m[11] = 0.0f;

        out.m[12] = pose.position.x;
        out.m[13] = pose.position.y;
        out.m[14] = pose.position.z;
        out.m[15] = 1.0f;
        return out;
    }

    static Mat4 perspectiveAsymmetric(float angleLeft, float angleRight,
                                      float angleUp, float angleDown,
                                      float nearZ, float farZ) {
        const float tanLeft = std::tan(angleLeft);
        const float tanRight = std::tan(angleRight);
        const float tanDown = std::tan(angleDown);
        const float tanUp = std::tan(angleUp);
        const float tanWidth = tanRight - tanLeft;
        const float tanHeight = tanUp - tanDown;

        Mat4 out{};
        out.m.fill(0.0f);
        out.m[0] = 2.0f / tanWidth;
        out.m[5] = 2.0f / tanHeight;
        out.m[8] = (tanRight + tanLeft) / tanWidth;
        out.m[9] = (tanUp + tanDown) / tanHeight;
        out.m[10] = -(farZ + nearZ) / (farZ - nearZ);
        out.m[11] = -1.0f;
        out.m[14] = -(2.0f * farZ * nearZ) / (farZ - nearZ);
        return out;
    }

    Mat4 operator*(const Mat4& r) const {
        Mat4 out{};
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                float sum = 0.0f;
                for (int k = 0; k < 4; ++k) {
                    sum += m[k * 4 + row] * r.m[col * 4 + k];
                }
                out.m[col * 4 + row] = sum;
            }
        }
        return out;
    }
};

struct Aabb {
    Vec3 min{1e9f, 1e9f, 1e9f};
    Vec3 max{-1e9f, -1e9f, -1e9f};

    bool valid() const {
        return min.x <= max.x && min.y <= max.y && min.z <= max.z;
    }

    void expand(const Vec3& p) {
        min.x = std::min(min.x, p.x);
        min.y = std::min(min.y, p.y);
        min.z = std::min(min.z, p.z);
        max.x = std::max(max.x, p.x);
        max.y = std::max(max.y, p.y);
        max.z = std::max(max.z, p.z);
    }

    Vec3 center() const { return (min + max) * 0.5f; }
    Vec3 size() const { return max - min; }
};

struct ColorRgba8 {
    uint8_t r = 255;
    uint8_t g = 255;
    uint8_t b = 255;
    uint8_t a = 255;
};

// ============================================================================
// GT1 <-> OpenXR Coordinate System Specification
// ============================================================================
// 1) GT1 Physics Space (CarPhys, TrackNode):
//      X: lateral/East (Q12 meters, 4096 = 1.0 m)
//      Y: longitudinal/North (Q12 meters, 4096 = 1.0 m)
//      Z: height / UP (Q12 meters, 4096 = 1.0 m)
//      Car basis: axis_x = forward, axis_y = right, axis_z = up.
// 2) GT1 Render Space (physics_to_render_pose, CAR.DAT, COURSE.DAT):
//      gx = px (Right)
//      gy = pz (Up)
//      gz = py (Forward, into screen in PS1)
//      Raw geometry is left-handed (X=Right, Y=Up, Z=Forward), scaled in Q16/model shift.
// 3) OpenXR World Space (TurismoVR standard):
//      Right-handed, Y-up, meters, -Z forward:
//      ox =  gx_meters =  px / 4096.0f   (+X = Right)
//      oy =  gy_meters =  pz / 4096.0f   (+Y = Up)
//      oz = -gz_meters = -py / 4096.0f   (-Z = Forward)
//
// NOTE ON TRIANGLE WINDING:
// Mapping (x, y, z) -> (x, y, -z) has determinant -1, which flips raw GT1
// triangle winding. Asset loaders (`car_loader`, `course_loader`) MUST emit
// OpenXR-space positions/normals AND standard OpenGL CCW front-facing indices.

inline constexpr Vec3 gt1RenderMetersToOpenXR(float gx, float gy, float gz) {
    return {gx, gy, -gz};
}

inline constexpr Vec3 gt1RenderQ16ToOpenXR(int32_t gx, int32_t gy, int32_t gz) {
    return {
        static_cast<float>(gx) / kQ16Scale,
        static_cast<float>(gy) / kQ16Scale,
        -static_cast<float>(gz) / kQ16Scale
    };
}

inline constexpr Vec3 gt1PhysQ12ToOpenXR(int32_t px, int32_t py, int32_t pz) {
    return {
        static_cast<float>(px) / kQ12Scale,
        static_cast<float>(pz) / kQ12Scale,
        -static_cast<float>(py) / kQ12Scale
    };
}

inline void openXRToGt1PhysQ12(const Vec3& oxr, int32_t& px, int32_t& py, int32_t& pz) {
    px = static_cast<int32_t>(std::llround(oxr.x * kQ12Scale));
    py = static_cast<int32_t>(std::llround(-oxr.z * kQ12Scale));
    pz = static_cast<int32_t>(std::llround(oxr.y * kQ12Scale));
}

// Converts GT1 orthonormal right-handed OpenXR basis columns:
//   right   = gt1PhysVec(axis_y) = (axis_y[0], axis_y[2], -axis_y[1]) / 4096
//   up      = gt1PhysVec(axis_z) = (axis_z[0], axis_z[2], -axis_z[1]) / 4096
//   forward = gt1PhysVec(axis_x) = (axis_x[0], axis_x[2], -axis_x[1]) / 4096  (-Z local)
inline Quat gt1BasisToOpenXRQuat(const int16_t axisX[3],
                                 const int16_t axisY[3],
                                 const int16_t axisZ[3]) {
    const Vec3 colX = gt1PhysQ12ToOpenXR(axisY[0], axisY[1], axisY[2]).normalized();
    const Vec3 colY = gt1PhysQ12ToOpenXR(axisZ[0], axisZ[1], axisZ[2]).normalized();
    // OpenXR local +Z is backward (-forward)
    const Vec3 colZ = (-gt1PhysQ12ToOpenXR(axisX[0], axisX[1], axisX[2])).normalized();

    const float m00 = colX.x, m01 = colY.x, m02 = colZ.x;
    const float m10 = colX.y, m11 = colY.y, m12 = colZ.y;
    const float m20 = colX.z, m21 = colY.z, m22 = colZ.z;

    Quat q{};
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return q.normalized();
}

}  // namespace turismo
