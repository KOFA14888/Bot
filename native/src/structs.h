#pragma once
#include <cmath>
#include <cstdint>

struct Vec3 { float x, y, z; };
struct Quat { float x, y, z, w; };

static inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static inline float dot3(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float len3(Vec3 a) { return std::sqrt(dot3(a, a)); }
static inline Vec3 norm3(Vec3 a) { float l = len3(a); return l > 1e-6f ? a * (1.0f / l) : Vec3{0, 0, 0}; }

static inline float quat_len(Quat q) { return std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); }
static inline Quat quat_norm(Quat q) {
    float l = quat_len(q);
    if (l < 1e-8f) return {0, 0, 0, 1};
    return {q.x / l, q.y / l, q.z / l, q.w / l};
}
static inline Quat quat_mul(Quat a, Quat b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}
static inline Quat quat_axis_angle(Vec3 axis, float rad) {
    float s = std::sin(rad * 0.5f);
    return {axis.x * s, axis.y * s, axis.z * s, std::cos(rad * 0.5f)};
}
static inline float quat_dot(Quat a, Quat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
static inline Quat quat_slerp(Quat a, Quat b, float t) {
    a = quat_norm(a); b = quat_norm(b);
    float d = quat_dot(a, b);
    if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}; d = -d; }
    if (d > 0.9995f) {
        Quat r{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t};
        return quat_norm(r);
    }
    float th = std::acos(d > 1 ? 1 : d);
    float s = std::sin(th);
    float wa = std::sin((1 - t) * th) / s;
    float wb = std::sin(t * th) / s;
    return quat_norm({a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}
// Unity Euler(pitchDeg, yawDeg, 0) = qy * qx  (rotation order ZXY)
static inline Quat quat_euler_pitch_yaw(float pitch_deg, float yaw_deg) {
    const float d2r = 3.14159265358979323846f / 180.0f;
    Quat qx = quat_axis_angle({1, 0, 0}, pitch_deg * d2r);
    Quat qy = quat_axis_angle({0, 1, 0}, yaw_deg * d2r);
    return quat_norm(quat_mul(qy, qx));
}
static inline Quat quat_yaw_only(float yaw_deg) {
    const float d2r = 3.14159265358979323846f / 180.0f;
    return quat_norm(quat_axis_angle({0, 1, 0}, yaw_deg * d2r));
}
static inline Vec3 quat_forward(Quat q) {
    return {2.0f * (q.x * q.z + q.w * q.y), 2.0f * (q.y * q.z - q.w * q.x), 1.0f - 2.0f * (q.x * q.x + q.y * q.y)};
}
static inline bool finite3(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
