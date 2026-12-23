#include "turismo/cockpit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "render_internal.h"

namespace turismo {

namespace {

struct AtlasTile {
    float u0;
    float v0;
    float u1;
    float v1;
    float envWeight;
    uint8_t alpha = 255;
};

constexpr AtlasTile kTileCarbon{0.02f, 0.02f, 0.48f, 0.48f, 0.58f, 255};
constexpr AtlasTile kTileLeather{0.52f, 0.06f, 0.98f, 0.48f, 0.34f, 255};
constexpr AtlasTile kTileLeatherStitch{0.52f, 0.014f, 0.98f, 0.044f, 0.36f, 255};
constexpr AtlasTile kTileAlcantara{0.53f, 0.52f, 0.73f, 0.73f, 0.12f, 255};
constexpr AtlasTile kTileAluminum{0.02f, 0.52f, 0.48f, 0.73f, 0.88f, 255};
constexpr AtlasTile kTileCarpet{0.52f, 0.52f, 0.73f, 0.73f, 0.03f, 255};
constexpr AtlasTile kTileSpeaker{0.77f, 0.52f, 0.98f, 0.73f, 0.18f, 255};
constexpr AtlasTile kTileCenterStack{0.01f, 0.76f, 0.49f, 0.99f, 0.32f, 215};
constexpr AtlasTile kTileSeatSuede{0.52f, 0.77f, 0.76f, 0.98f, 0.12f, 255};
constexpr AtlasTile kTileSeatRed{0.80f, 0.77f, 0.90f, 0.98f, 0.18f, 255};
constexpr AtlasTile kTileHarness{0.93f, 0.77f, 0.985f, 0.98f, 0.22f, 255};

inline float safeClamp(float v, float lo, float hi) {
    if (hi < lo) {
        hi = lo;
    }
    return std::clamp(v, lo, hi);
}

inline Vec2 mapTileUv(const AtlasTile& t, float u, float v) {
    return {
        t.u0 + std::clamp(u, 0.0f, 1.0f) * (t.u1 - t.u0),
        t.v0 + std::clamp(v, 0.0f, 1.0f) * (t.v1 - t.v0)
    };
}

inline ColorRgba8 shadeColor(uint8_t r, uint8_t g, uint8_t b, float aoMul, uint8_t a = 255) {
    const float m = std::clamp(aoMul, 0.25f, 1.15f);
    return {
        static_cast<uint8_t>(std::clamp(r * m, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(g * m, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(b * m, 0.0f, 255.0f)),
        a
    };
}

inline ColorRgba8 tintFromTile(const AtlasTile& t, float ao = 1.0f) {
    return shadeColor(255, 255, 255, ao, t.alpha);
}

void appendTri(SubMesh& mesh,
               const Vec3& p0, const Vec3& p1, const Vec3& p2,
               const Vec2& uv0, const Vec2& uv1, const Vec2& uv2,
               ColorRgba8 c0, ColorRgba8 c1, ColorRgba8 c2,
               float envWeight,
               const Vec3* overrideNormal = nullptr) {
    Vec3 crossN = (p1 - p0).cross(p2 - p0);
    if (crossN.lengthSq() < 1e-12f) {
        return;
    }
    Vec3 n = crossN.normalized();
    if (overrideNormal != nullptr && overrideNormal->lengthSq() > 1e-8f) {
        n = overrideNormal->normalized();
    }
    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back(Vertex{p0, n, uv0, c0, envWeight});
    mesh.vertices.push_back(Vertex{p1, n, uv1, c1, envWeight});
    mesh.vertices.push_back(Vertex{p2, n, uv2, c2, envWeight});
    mesh.indices.push_back(base + 0);
    mesh.indices.push_back(base + 1);
    mesh.indices.push_back(base + 2);
}

void appendQuad(SubMesh& mesh,
                const Vec3& bl, const Vec3& br, const Vec3& tr, const Vec3& tl,
                const AtlasTile& tile,
                ColorRgba8 cBl, ColorRgba8 cBr, ColorRgba8 cTr, ColorRgba8 cTl,
                const Vec2& u0 = {0.0f, 0.0f}, const Vec2& u1 = {1.0f, 1.0f}) {
    const Vec3 crossN = (br - bl).cross(tr - bl);
    if (crossN.lengthSq() < 1e-12f) {
        return;
    }
    const Vec3 n = crossN.normalized();
    const Vec2 uvBl = mapTileUv(tile, u0.x, u0.y);
    const Vec2 uvBr = mapTileUv(tile, u1.x, u0.y);
    const Vec2 uvTr = mapTileUv(tile, u1.x, u1.y);
    const Vec2 uvTl = mapTileUv(tile, u0.x, u1.y);
    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    mesh.vertices.push_back(Vertex{bl, n, uvBl, cBl, tile.envWeight});
    mesh.vertices.push_back(Vertex{br, n, uvBr, cBr, tile.envWeight});
    mesh.vertices.push_back(Vertex{tr, n, uvTr, cTr, tile.envWeight});
    mesh.vertices.push_back(Vertex{tl, n, uvTl, cTl, tile.envWeight});
    mesh.indices.push_back(base + 0);
    mesh.indices.push_back(base + 1);
    mesh.indices.push_back(base + 2);
    mesh.indices.push_back(base + 0);
    mesh.indices.push_back(base + 2);
    mesh.indices.push_back(base + 3);
}

void appendSmoothGrid(SubMesh& mesh,
                      int cols,
                      int rows,
                      const std::vector<Vec3>& pts,
                      const std::vector<ColorRgba8>& colsRgba,
                      const AtlasTile& tile,
                      bool flipWinding = false) {
    if (cols < 1 || rows < 1 ||
        pts.size() != static_cast<size_t>((cols + 1) * (rows + 1)) ||
        colsRgba.size() != pts.size()) {
        return;
    }

    const int stride = cols + 1;
    std::vector<Vec3> normals(pts.size(), Vec3{0.0f, 0.0f, 0.0f});
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const int i00 = r * stride + c;
            const int i10 = i00 + 1;
            const int i01 = (r + 1) * stride + c;
            const int i11 = i01 + 1;
            Vec3 n0 = (pts[i10] - pts[i00]).cross(pts[i11] - pts[i00]);
            Vec3 n1 = (pts[i11] - pts[i00]).cross(pts[i01] - pts[i00]);
            if (flipWinding) {
                n0 = -n0;
                n1 = -n1;
            }
            normals[i00] += n0 + n1;
            normals[i10] += n0;
            normals[i11] += n0 + n1;
            normals[i01] += n1;
        }
    }

    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    for (int r = 0; r <= rows; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(rows);
        for (int c = 0; c <= cols; ++c) {
            const float u = static_cast<float>(c) / static_cast<float>(cols);
            const int idx = r * stride + c;
            Vec3 n = normals[idx];
            if (n.lengthSq() < 1e-10f) {
                n = {0.0f, 1.0f, 0.0f};
            } else {
                n = n.normalized();
            }
            mesh.vertices.push_back(Vertex{pts[idx], n, mapTileUv(tile, u, v), colsRgba[idx], tile.envWeight});
        }
    }

    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const uint32_t i00 = base + static_cast<uint32_t>(r * stride + c);
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = base + static_cast<uint32_t>((r + 1) * stride + c);
            const uint32_t i11 = i01 + 1;
            if (!flipWinding) {
                mesh.indices.push_back(i00);
                mesh.indices.push_back(i10);
                mesh.indices.push_back(i11);
                mesh.indices.push_back(i00);
                mesh.indices.push_back(i11);
                mesh.indices.push_back(i01);
            } else {
                mesh.indices.push_back(i00);
                mesh.indices.push_back(i11);
                mesh.indices.push_back(i10);
                mesh.indices.push_back(i00);
                mesh.indices.push_back(i01);
                mesh.indices.push_back(i11);
            }
        }
    }
}

void appendOrientedBox(SubMesh& mesh,
                       const Pose& pose,
                       const Vec3& halfExtents,
                       const AtlasTile& tile,
                       float ao = 1.0f,
                       ColorRgba8 tint = {255, 255, 255, 255}) {
    const float hx = halfExtents.x;
    const float hy = halfExtents.y;
    const float hz = halfExtents.z;

    const std::array<Vec3, 8> corners{
        pose.transformPoint({-hx, -hy,  hz}),
        pose.transformPoint({ hx, -hy,  hz}),
        pose.transformPoint({ hx,  hy,  hz}),
        pose.transformPoint({-hx,  hy,  hz}),
        pose.transformPoint({-hx, -hy, -hz}),
        pose.transformPoint({ hx, -hy, -hz}),
        pose.transformPoint({ hx,  hy, -hz}),
        pose.transformPoint({-hx,  hy, -hz}),
    };

    auto sc = [&](float mul) {
        return shadeColor(tint.r, tint.g, tint.b, ao * mul, tile.alpha);
    };

    const ColorRgba8 cFront = sc(1.00f);
    const ColorRgba8 cBack  = sc(0.85f);
    const ColorRgba8 cTop   = sc(1.06f);
    const ColorRgba8 cBot   = sc(0.72f);
    const ColorRgba8 cSide  = sc(0.92f);

    appendQuad(mesh, corners[0], corners[1], corners[2], corners[3], tile, cFront, cFront, cFront, cFront);
    appendQuad(mesh, corners[5], corners[4], corners[7], corners[6], tile, cBack, cBack, cBack, cBack);
    appendQuad(mesh, corners[3], corners[2], corners[6], corners[7], tile, cTop, cTop, cTop, cTop);
    appendQuad(mesh, corners[4], corners[5], corners[1], corners[0], tile, cBot, cBot, cBot, cBot);
    appendQuad(mesh, corners[1], corners[5], corners[6], corners[2], tile, cSide, cSide, cSide, cSide);
    appendQuad(mesh, corners[4], corners[0], corners[3], corners[7], tile, cSide, cSide, cSide, cSide);
}

void appendTubeSegment(SubMesh& mesh,
                       const Vec3& a,
                       const Vec3& b,
                       float radiusA,
                       float radiusB,
                       int sides,
                       const AtlasTile& tile,
                       float ao = 1.0f,
                       ColorRgba8 tint = {255, 255, 255, 255},
                       bool capEnds = false) {
    const Vec3 delta = b - a;
    const float len = delta.length();
    if (len < 1e-5f || sides < 3) {
        return;
    }
    const Vec3 axis = delta / len;
    Vec3 ref{0.0f, 0.0f, 1.0f};
    if (std::abs(axis.dot(ref)) > 0.90f) {
        ref = {1.0f, 0.0f, 0.0f};
    }
    const Vec3 right = axis.cross(ref).normalized();
    const Vec3 fwd = right.cross(axis).normalized();

    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
    const ColorRgba8 col = shadeColor(tint.r, tint.g, tint.b, ao, tile.alpha);

    for (int ring = 0; ring <= 1; ++ring) {
        const Vec3 center = (ring == 0) ? a : b;
        const float r = (ring == 0) ? radiusA : radiusB;
        const float v = static_cast<float>(ring);
        for (int s = 0; s <= sides; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(sides);
            const float ang = u * 2.0f * kPi;
            const Vec3 n = (right * std::cos(ang) + fwd * std::sin(ang)).normalized();
            const Vec3 p = center + n * r;
            mesh.vertices.push_back(Vertex{p, n, mapTileUv(tile, u, v), col, tile.envWeight});
        }
    }

    const int stride = sides + 1;
    for (int s = 0; s < sides; ++s) {
        const uint32_t i00 = base + static_cast<uint32_t>(s);
        const uint32_t i10 = i00 + 1;
        const uint32_t i01 = base + static_cast<uint32_t>(stride + s);
        const uint32_t i11 = i01 + 1;
        mesh.indices.push_back(i00);
        mesh.indices.push_back(i11);
        mesh.indices.push_back(i10);
        mesh.indices.push_back(i00);
        mesh.indices.push_back(i01);
        mesh.indices.push_back(i11);
    }

    if (capEnds) {
        const Vec2 cUv = mapTileUv(tile, 0.5f, 0.5f);
        for (int s = 0; s < sides; ++s) {
            const float a0 = (static_cast<float>(s) / sides) * 2.0f * kPi;
            const float a1 = (static_cast<float>(s + 1) / sides) * 2.0f * kPi;
            const Vec3 p0a = a + (right * std::cos(a0) + fwd * std::sin(a0)) * radiusA;
            const Vec3 p1a = a + (right * std::cos(a1) + fwd * std::sin(a1)) * radiusA;
            appendTri(mesh, a, p0a, p1a, cUv, cUv, cUv, col, col, col, tile.envWeight);
            const Vec3 p0b = b + (right * std::cos(a0) + fwd * std::sin(a0)) * radiusB;
            const Vec3 p1b = b + (right * std::cos(a1) + fwd * std::sin(a1)) * radiusB;
            appendTri(mesh, b, p1b, p0b, cUv, cUv, cUv, col, col, col, tile.envWeight);
        }
    }
}

void appendGaugeBarrelAndBezel(SubMesh& mesh,
                               const Vec3& center,
                               const Quat& tiltQ,
                               float innerR,
                               float outerR,
                               float barrelDepth,
                               float lipDepth,
                               int segs,
                               const AtlasTile& tile,
                               float ao = 1.0f) {
    const float midR = 0.5f * (innerR + outerR);
    // 5-point profile: recessed barrel inner wall -> beveled outer lip -> front face -> outer wall
    const std::array<Vec2, 5> profile{
        Vec2{innerR, -barrelDepth * 0.4f},
        Vec2{innerR, lipDepth},
        Vec2{innerR + 0.002f, lipDepth + 0.003f},
        Vec2{outerR - 0.0015f, lipDepth + 0.002f},
        Vec2{outerR, -barrelDepth * 0.4f}
    };
    const ColorRgba8 c = tintFromTile(tile, ao);
    const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());

    for (int s = 0; s <= segs; ++s) {
        const float u = static_cast<float>(s) / static_cast<float>(segs);
        const float ang = u * 2.0f * kPi;
        const float ca = std::cos(ang);
        const float sa = std::sin(ang);
        for (int p = 0; p < 5; ++p) {
            const float r = profile[p].x;
            const float z = profile[p].y;
            const Vec3 local{r * ca, r * sa, z};
            Vec3 radialNorm{(r - midR) * ca, (r - midR) * sa, (p >= 1 && p <= 3) ? 0.008f : 0.0f};
            if (radialNorm.lengthSq() < 1e-8f) {
                radialNorm = {ca, sa, 0.5f};
            }
            mesh.vertices.push_back(Vertex{
                center + tiltQ.rotate(local),
                tiltQ.rotate(radialNorm.normalized()).normalized(),
                mapTileUv(tile, u, static_cast<float>(p) / 4.0f),
                c,
                tile.envWeight
            });
        }
    }

    for (int s = 0; s < segs; ++s) {
        for (int p = 0; p < 4; ++p) {
            const uint32_t i00 = base + static_cast<uint32_t>(s * 5 + p);
            const uint32_t i10 = base + static_cast<uint32_t>((s + 1) * 5 + p);
            const uint32_t i01 = i00 + 1;
            const uint32_t i11 = i10 + 1;
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i10);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i00);
            mesh.indices.push_back(i11);
            mesh.indices.push_back(i01);
        }
    }
}

void appendSeatBucket(SubMesh& mesh,
                      const Vec3& seatCenter,
                      float yawRad,
                      bool fullBackrest,
                      float scaleW) {
    const Quat yawQ = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad);
    auto xf = [&](const Vec3& p) {
        return seatCenter + yawQ.rotate({p.x * scaleW, p.y, p.z});
    };

    // Seat cushion base (dark suede center + crimson side thigh bolsters)
    appendOrientedBox(mesh, Pose{yawQ, xf({0.0f, 0.05f, -0.02f})}, {0.165f * scaleW, 0.045f, 0.22f}, kTileSeatSuede, 0.92f);
    appendOrientedBox(mesh, Pose{yawQ * Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, 0.26f), xf({-0.205f, 0.09f, -0.02f})},
                      {0.050f * scaleW, 0.052f, 0.22f}, kTileSeatRed, 0.95f);
    appendOrientedBox(mesh, Pose{yawQ * Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, -0.26f), xf({0.205f, 0.09f, -0.02f})},
                      {0.050f * scaleW, 0.052f, 0.22f}, kTileSeatRed, 0.95f);

    if (!fullBackrest) {
        return;
    }

    // Reclined racing bucket backrest + curved carbon shell + red bolster piping + 4-point racing harness
    const Quat reclineQ = yawQ * Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.24f);
    const Vec3 backOrigin = xf({0.0f, 0.08f, 0.17f});
    auto xfB = [&](const Vec3& p) {
        return backOrigin + reclineQ.rotate({p.x * scaleW, p.y, p.z});
    };

    // Main center suede backrest pad & curved carbon rear shell
    appendOrientedBox(mesh, Pose{reclineQ, xfB({0.0f, 0.28f, 0.02f})}, {0.145f * scaleW, 0.27f, 0.045f}, kTileSeatSuede, 0.95f);
    appendOrientedBox(mesh, Pose{reclineQ, xfB({0.0f, 0.30f, 0.072f})}, {0.185f * scaleW, 0.29f, 0.014f}, kTileCarbon, 0.92f);
    // Deep crimson side rib bolsters + shoulder wings
    appendOrientedBox(mesh, Pose{reclineQ * Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.24f), xfB({-0.180f, 0.26f, -0.025f})},
                      {0.040f * scaleW, 0.24f, 0.050f}, kTileSeatRed, 0.96f);
    appendOrientedBox(mesh, Pose{reclineQ * Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -0.24f), xfB({0.180f, 0.26f, -0.025f})},
                      {0.040f * scaleW, 0.24f, 0.050f}, kTileSeatRed, 0.96f);
    appendOrientedBox(mesh, Pose{reclineQ * Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.18f), xfB({-0.190f, 0.49f, -0.015f})},
                      {0.060f * scaleW, 0.085f, 0.046f}, kTileSeatRed, 1.0f);
    appendOrientedBox(mesh, Pose{reclineQ * Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -0.18f), xfB({0.190f, 0.49f, -0.015f})},
                      {0.060f * scaleW, 0.085f, 0.046f}, kTileSeatRed, 1.0f);
    // Bolster edge piping tubes
    appendTubeSegment(mesh, xfB({-0.15f, 0.05f, -0.045f}), xfB({-0.15f, 0.56f, -0.042f}),
                      0.008f, 0.008f, 6, kTileSeatRed, 1.05f, {255, 255, 255, 255}, true);
    appendTubeSegment(mesh, xfB({0.15f, 0.05f, -0.045f}), xfB({0.15f, 0.56f, -0.042f}),
                      0.008f, 0.008f, 6, kTileSeatRed, 1.05f, {255, 255, 255, 255}, true);
    // Metallic harness eyelets + integrated headrest
    appendOrientedBox(mesh, Pose{reclineQ, xfB({-0.08f, 0.52f, -0.01f})}, {0.042f, 0.024f, 0.045f}, kTileAluminum, 1.0f);
    appendOrientedBox(mesh, Pose{reclineQ, xfB({0.08f, 0.52f, -0.01f})}, {0.042f, 0.024f, 0.045f}, kTileAluminum, 1.0f);
    appendOrientedBox(mesh, Pose{reclineQ, xfB({0.0f, 0.65f, -0.01f})}, {0.12f * scaleW, 0.11f, 0.052f}, kTileSeatSuede, 1.0f);

    // 4-Point Red Racing Harness Straps draped over shoulders down to central cam-lock buckle
    const Vec3 bucklePos = xf({0.0f, 0.13f, -0.03f});
    appendTubeSegment(mesh, bucklePos, bucklePos + yawQ.rotate({0.0f, 0.0f, -0.024f}),
                      0.030f, 0.028f, 10, kTileAluminum, 1.0f, {255, 255, 255, 255}, true);
    appendOrientedBox(mesh, Pose{yawQ, bucklePos + yawQ.rotate({0.0f, 0.0f, -0.026f})},
                      {0.012f, 0.012f, 0.004f}, kTileSeatRed, 1.0f);

    for (int side = -1; side <= 1; side += 2) {
        const float sx = static_cast<float>(side);
        // Shoulder strap from harness eyelet -> chest -> cam-lock buckle
        const Vec3 shTop = xfB({sx * 0.08f, 0.52f, -0.028f});
        const Vec3 shMid = xfB({sx * 0.075f, 0.30f, -0.034f});
        const Vec3 shBot = bucklePos + yawQ.rotate({sx * 0.022f, 0.015f, -0.005f});
        appendTubeSegment(mesh, shTop, shMid, 0.022f, 0.022f, 6, kTileHarness, 1.0f, {255, 255, 255, 255}, true);
        appendTubeSegment(mesh, shMid, shBot, 0.022f, 0.020f, 6, kTileHarness, 1.0f, {255, 255, 255, 255}, true);
        // Lap belt from side hip -> cam-lock buckle
        const Vec3 lapOuter = xf({sx * 0.16f, 0.10f, 0.04f});
        appendTubeSegment(mesh, lapOuter, bucklePos + yawQ.rotate({sx * 0.024f, 0.0f, 0.0f}),
                          0.020f, 0.020f, 6, kTileHarness, 0.96f, {255, 255, 255, 255}, true);
    }
}

void appendNeedleMesh(SubMesh& needle,
                      const Vec3& centerLocal,
                      float tiltRad,
                      float lengthMeters) {
    const Quat tiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, tiltRad);
    const Vec3 normal = tiltQ.rotate({0.0f, 0.0f, 1.0f}).normalized();
    const Vec3 origin = centerLocal + normal * 0.003f;

    auto xf = [&](const Vec3& p) -> Vec3 {
        return origin + tiltQ.rotate(p);
    };

    const ColorRgba8 tipCol{255, 76, 30, 255};
    const ColorRgba8 hubCol{220, 48, 20, 255};
    const Vec2 u0 = mapTileUv(kTileAluminum, 0.2f, 0.2f);
    const Vec2 u1 = mapTileUv(kTileAluminum, 0.8f, 0.8f);

    const Vec3 bl = xf({-0.0022f, -0.006f, 0.0f});
    const Vec3 br = xf({ 0.0022f, -0.006f, 0.0f});
    const Vec3 tr = xf({ 0.0007f, lengthMeters, 0.0f});
    const Vec3 tl = xf({-0.0007f, lengthMeters, 0.0f});
    appendTri(needle, bl, br, tr, u0, u1, u1, tipCol, tipCol, tipCol, 0.5f, &normal);
    appendTri(needle, bl, tr, tl, u0, u1, u0, tipCol, tipCol, tipCol, 0.5f, &normal);

    const int segs = 10;
    const float capR = 0.0055f;
    for (int i = 0; i < segs; ++i) {
        const float a0 = (static_cast<float>(i) / segs) * 2.0f * kPi;
        const float a1 = (static_cast<float>(i + 1) / segs) * 2.0f * kPi;
        const Vec3 p0 = xf({0.0f, 0.0f, 0.0008f});
        const Vec3 p1 = xf({std::cos(a0) * capR, std::sin(a0) * capR, 0.0005f});
        const Vec3 p2 = xf({std::cos(a1) * capR, std::sin(a1) * capR, 0.0005f});
        appendTri(needle, p0, p1, p2, u0, u1, u0, hubCol, hubCol, hubCol, 0.7f, &normal);
    }
}

}  // namespace

namespace render_internal {

GaugeClusterLayout computeGaugeClusterLayout(const CockpitConfig& cfg) {
    GaugeClusterLayout layout{};
    layout.gaugeTiltRad = 0.22f;
    layout.dialRadiusMeters = 0.039f;
    layout.digitalSizeMeters = {0.056f, 0.038f};

    // Positioned cleanly inside the upper steering-wheel window so dials & LCD are unobstructed
    // while keeping 55-60%+ of vertical FOV as wide-open panoramic windshield.
    const Vec3 clusterCenter{
        cfg.steeringWheelHubLocal.x,
        std::min(cfg.driverEyeLocal.y - 0.165f, cfg.steeringWheelHubLocal.y + 0.105f),
        cfg.steeringWheelHubLocal.z - 0.195f
    };

    layout.tachCenterLocal = clusterCenter + Vec3{-0.074f, 0.002f, 0.0f};
    layout.speedCenterLocal = clusterCenter + Vec3{0.074f, 0.002f, 0.0f};
    layout.digitalCenterLocal = clusterCenter + Vec3{0.0f, -0.001f, 0.0015f};
    layout.shiftLightCenterLocal = clusterCenter + Vec3{0.0f, 0.052f, 0.012f};
    return layout;
}

}  // namespace render_internal

CockpitConfig buildCockpitConfig(const CarModel& car) {
    CockpitConfig cfg{};

    const float halfW = std::clamp(car.spec.widthMeters * 0.5f, 0.72f, 1.05f);
    const float frontLen = std::clamp(car.spec.frontLenMeters, 1.50f, 2.55f);
    const float rearLen = std::clamp(car.spec.rearLenMeters, 1.40f, 2.55f);
    const float carH = std::clamp(car.spec.heightMeters, 1.08f, 1.65f);

    if (car.hoodBounds.valid()) {
        cfg.hoodBounds = car.hoodBounds;
    } else if (car.bodyBounds.valid()) {
        const float minZ = car.bodyBounds.min.z;
        const float spanZ = car.bodyBounds.size().z;
        cfg.hoodBounds.min = {car.bodyBounds.min.x * 0.90f, car.bodyBounds.min.y + 0.22f, minZ};
        cfg.hoodBounds.max = {car.bodyBounds.max.x * 0.90f,
                              car.bodyBounds.min.y + car.bodyBounds.size().y * 0.65f,
                              minZ + spanZ * 0.36f};
    } else {
        cfg.hoodBounds.min = {-halfW * 0.88f, 0.30f, -frontLen};
        cfg.hoodBounds.max = {halfW * 0.88f, carH * 0.64f, -0.55f};
    }

    if (car.cabinBounds.valid()) {
        cfg.cabinBounds = car.cabinBounds;
    } else if (car.bodyBounds.valid()) {
        const float minZ = car.bodyBounds.min.z;
        const float spanZ = car.bodyBounds.size().z;
        cfg.cabinBounds.min = {car.bodyBounds.min.x * 0.82f, car.bodyBounds.min.y + 0.35f,
                               minZ + spanZ * 0.32f};
        cfg.cabinBounds.max = {car.bodyBounds.max.x * 0.82f, car.bodyBounds.max.y,
                               minZ + spanZ * 0.78f};
    } else {
        cfg.cabinBounds.min = {-halfW * 0.80f, 0.38f, -0.60f};
        cfg.cabinBounds.max = {halfW * 0.80f, carH, rearLen * 0.55f};
    }

    const float hoodTopY = cfg.hoodBounds.max.y;
    const float hoodBackZ = cfg.hoodBounds.max.z;
    const float rawRoofY = std::max(cfg.cabinBounds.max.y, hoodTopY + 0.36f);
    const float cabinHalfW = std::clamp(cfg.cabinBounds.size().x * 0.5f, 0.74f, 0.92f);

    // Position driver eye realistically behind & above the real GT1 hood.
    const float defaultEyeX = (std::abs(car.driverEyeLocal.x) > 0.05f) ? car.driverEyeLocal.x : -0.33f;
    const float eyeX = safeClamp(defaultEyeX, -cabinHalfW * 0.50f, cabinHalfW * 0.50f);

    const float minEyeZ = hoodBackZ + 0.52f;
    const float maxEyeZ = std::max(minEyeZ + 0.25f, cfg.cabinBounds.max.z - 0.16f);
    const float eyeZ = safeClamp(car.driverEyeLocal.z, minEyeZ, maxEyeZ);

    const float minEyeY = hoodTopY + 0.20f;
    const float maxEyeY = std::max(minEyeY + 0.04f, rawRoofY - 0.10f);
    const float preferredEyeY = std::max(car.driverEyeLocal.y, hoodTopY + 0.25f);
    const float eyeY = safeClamp(preferredEyeY, minEyeY, maxEyeY);

    cfg.driverEyeLocal = {eyeX, eyeY, eyeZ};

    // Panoramic VR headroom: +30 cm above eyeY (and >= cabinBounds.max.y + 0.16 m)
    const float roofY = std::max(cfg.cabinBounds.max.y + 0.16f, eyeY + 0.30f);

    // Steering wheel positioned naturally forward & lower (~44 cm forward, ~27 cm below eye)
    const float minWheelZ = hoodBackZ + 0.14f;
    const float maxWheelZ = std::max(minWheelZ, eyeZ - 0.30f);
    const float wheelZ = safeClamp(eyeZ - 0.44f, minWheelZ, maxWheelZ);
    const float minWheelY = hoodTopY - 0.08f;
    const float maxWheelY = std::max(minWheelY, eyeY - 0.18f);
    const float wheelY = safeClamp(eyeY - 0.27f, minWheelY, maxWheelY);
    cfg.steeringWheelHubLocal = {eyeX, wheelY, wheelZ};
    cfg.steeringWheelRadius = 0.155f;
    cfg.steeringWheelTiltRad = 0.35f;

    // Compact rear-view mirror tucked high at eyeY + 0.20m
    const float minMirrorY = eyeY + 0.15f;
    const float maxMirrorY = std::max(minMirrorY, roofY - 0.055f);
    const float mirrorY = safeClamp(eyeY + 0.20f, minMirrorY, maxMirrorY);
    const float mirrorZ = std::min(eyeZ - 0.46f, wheelZ - 0.04f);
    cfg.mirrorLocal = {0.0f, mirrorY, mirrorZ};
    cfg.mirrorSizeMeters = {0.20f, 0.055f};

    return cfg;
}

CockpitMeshSet buildCockpitMeshes(const CockpitConfig& cfg) {
    CockpitMeshSet out{};

    // Wide panoramic cabin + high roof (+30 cm headroom) + low sculpted dash
    const float cabinHalfW = std::max(0.78f, std::clamp(cfg.cabinBounds.size().x * 0.5f, 0.78f, 0.92f));
    const float cowlZ = std::min(cfg.steeringWheelHubLocal.z - 0.24f, cfg.hoodBounds.max.z + 0.02f);
    const float cowlFrontZ = std::min(cowlZ - 0.06f, cfg.hoodBounds.max.z - 0.10f);
    const float firewallZ = cowlFrontZ - 0.04f;
    const float dashFrontZ = cfg.steeringWheelHubLocal.z - 0.12f;
    const float dashTopY = std::min(cfg.driverEyeLocal.y - 0.23f, cfg.steeringWheelHubLocal.y + 0.055f);
    const float floorY = std::min(dashTopY - 0.44f, std::max(0.22f, cfg.hoodBounds.min.y - 0.04f));
    const float kneeBottomY = dashTopY - 0.165f;
    const float roofY = std::max(cfg.cabinBounds.max.y + 0.16f, cfg.driverEyeLocal.y + 0.30f);
    const float roofFrontZ = std::min(cfg.mirrorLocal.z - 0.06f, cfg.driverEyeLocal.z - 0.54f);
    const float rearBulkZ = std::max(cfg.driverEyeLocal.z + 0.66f, cfg.cabinBounds.max.z + 0.05f);
    const float driverSideSign = (cfg.driverEyeLocal.x <= 0.0f) ? -1.0f : 1.0f;
    const float beltY = dashTopY + 0.015f;

    const auto glayout = render_internal::computeGaugeClusterLayout(cfg);

    // =========================================================================
    // 1. ENCLOSED FLOOR TUB, FIREWALL TOE-BOARD, FOOTREST & DRILLED PEDALS
    // =========================================================================
    {
        const int cols = 8;
        const int rows = 8;
        std::vector<Vec3> pts;
        std::vector<ColorRgba8> colsRgba;
        pts.reserve((cols + 1) * (rows + 1));
        colsRgba.reserve((cols + 1) * (rows + 1));

        for (int r = 0; r <= rows; ++r) {
            const float tz = static_cast<float>(r) / static_cast<float>(rows);
            const float z = firewallZ + tz * (rearBulkZ - firewallZ);
            for (int c = 0; c <= cols; ++c) {
                const float tx = static_cast<float>(c) / static_cast<float>(cols);
                const float x = -cabinHalfW + tx * (2.0f * cabinHalfW);
                const float edgeRaise = (std::abs(tx - 0.5f) > 0.42f) ? 0.045f : 0.0f;
                const float tunnelHump = std::exp(-x * x * 32.0f) * 0.06f;
                const float ao = (tz < 0.25f) ? 0.70f : 0.90f;
                pts.push_back({x, floorY + edgeRaise + tunnelHump, z});
                colsRgba.push_back(tintFromTile(kTileCarpet, ao));
            }
        }
        appendSmoothGrid(out.interiorShell, cols, rows, pts, colsRgba, kTileCarpet, true);

        // Angled firewall toe-board rising seamlessly from floor tub to front cowl
        std::vector<Vec3> fwPts;
        std::vector<ColorRgba8> fwCols;
        for (int r = 0; r <= 5; ++r) {
            const float ty = static_cast<float>(r) / 5.0f;
            const float y = floorY + ty * (dashTopY - 0.01f - floorY);
            const float z = (firewallZ + 0.14f) + ty * (cowlFrontZ - (firewallZ + 0.14f));
            for (int c = 0; c <= 8; ++c) {
                const float tx = static_cast<float>(c) / 8.0f;
                const float x = -cabinHalfW + tx * (2.0f * cabinHalfW);
                fwPts.push_back({x, y, z});
                fwCols.push_back(tintFromTile(kTileCarpet, 0.62f + 0.28f * ty));
            }
        }
        appendSmoothGrid(out.interiorShell, 8, 5, fwPts, fwCols, kTileCarpet, false);

        // Dead-pedal footrest + 3D drilled brushed-aluminum racing pedals (Clutch, Brake, Gas)
        const float px = cfg.steeringWheelHubLocal.x;
        const float pedalY = floorY + 0.105f;
        const float pedalZ = firewallZ + 0.16f;
        const Quat pedalTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.42f);
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.55f),
                               {px - 0.19f, floorY + 0.075f, firewallZ + 0.14f}},
                          {0.036f, 0.095f, 0.008f}, kTileAluminum, 0.92f);
        const std::array<float, 3> pedalOffsets{-0.105f, -0.025f, 0.065f};
        const std::array<float, 3> pedalHeights{0.050f, 0.054f, 0.074f};
        const std::array<float, 3> pedalWidths{0.028f, 0.036f, 0.026f};
        for (size_t i = 0; i < 3; ++i) {
            const Vec3 pPos{px + pedalOffsets[i], pedalY, pedalZ};
            appendTubeSegment(out.interiorShell, pPos + Vec3{0.0f, 0.02f, -0.01f},
                              pPos + Vec3{0.0f, 0.14f, 0.03f}, 0.006f, 0.006f, 6, kTileCarbon, 0.85f);
            appendOrientedBox(out.interiorShell, Pose{pedalTilt, pPos},
                              {pedalWidths[i], pedalHeights[i], 0.006f}, kTileAluminum, 1.0f);
            // Dark rubber grip ribs across pedal face
            appendOrientedBox(out.interiorShell, Pose{pedalTilt, pPos + pedalTilt.rotate({0.0f, 0.0f, 0.006f})},
                              {pedalWidths[i] * 0.72f, pedalHeights[i] * 0.18f, 0.002f}, kTileCarbon, 0.90f);
        }
    }

    // =========================================================================
    // 2. SCULPTED WRAPAROUND JDM DASHBOARD + ALUMINUM TRIM + GT BADGE +
    //    4x 3D MULTI-SLAT AC VENTS
    // =========================================================================
    {
        const int cols = 20;
        const int rows = 7;
        std::vector<Vec3> pts;
        std::vector<ColorRgba8> colsRgba;
        pts.reserve((cols + 1) * (rows + 1));
        colsRgba.reserve((cols + 1) * (rows + 1));

        const std::array<Vec2, 8> dashProfile{
            Vec2{dashTopY - 0.018f, cowlFrontZ},
            Vec2{dashTopY + 0.005f, cowlZ + 0.015f},
            Vec2{dashTopY + 0.007f, dashFrontZ - 0.04f},
            Vec2{dashTopY - 0.005f, dashFrontZ + 0.02f},
            Vec2{dashTopY - 0.062f, dashFrontZ + 0.035f},
            Vec2{dashTopY - 0.120f, dashFrontZ + 0.018f},
            Vec2{kneeBottomY,       dashFrontZ - 0.035f},
            Vec2{kneeBottomY - 0.02f, cowlFrontZ + 0.02f}
        };

        for (int r = 0; r <= rows; ++r) {
            const float profY = dashProfile[r].x;
            const float profZ = dashProfile[r].y;
            const float ao = (r >= 6) ? 0.68f : ((r <= 2) ? 1.0f : 0.94f);
            for (int c = 0; c <= cols; ++c) {
                const float tx = static_cast<float>(c) / static_cast<float>(cols);
                const float u = tx * 2.0f - 1.0f;
                const float x = u * cabinHalfW;
                const float wrapBack = 0.075f * (u * u);
                const float domeCrown = 0.010f * (1.0f - u * u);
                pts.push_back({x, profY + domeCrown, profZ + wrapBack});
                colsRgba.push_back(tintFromTile(kTileLeather, ao));
            }
        }
        appendSmoothGrid(out.interiorShell, cols, rows, pts, colsRgba, kTileLeather, true);

        // Delicate red double-stitched leather accent strip along front dashboard brow
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.18f),
                               {0.0f, dashTopY + 0.004f, dashFrontZ + 0.018f}},
                          {cabinHalfW * 0.75f, 0.0045f, 0.009f}, kTileLeatherStitch, 1.0f);

        // Brushed-Aluminum Passenger Dash Trim Strip + Metallic GT Badge
        const float trimX = -driverSideSign * (cabinHalfW * 0.44f);
        const float trimY = dashTopY - 0.056f;
        const float trimZ = dashFrontZ + 0.048f;
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.08f),
                               {trimX, trimY, trimZ}},
                          {cabinHalfW * 0.34f, 0.018f, 0.008f}, kTileAluminum, 1.0f);
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.08f),
                               {trimX, trimY, trimZ + 0.008f}},
                          {cabinHalfW * 0.31f, 0.010f, 0.003f}, kTileCarbon, 0.96f);
        // Metallic GT Badge Plaque on passenger dash
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::identity(), {trimX - driverSideSign * 0.10f, trimY + 0.028f, trimZ + 0.006f}},
                          {0.028f, 0.010f, 0.004f}, kTileAluminum, 1.05f);
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::identity(), {trimX - driverSideSign * 0.088f, trimY + 0.028f, trimZ + 0.010f}},
                          {0.010f, 0.007f, 0.002f}, kTileSeatRed, 1.0f);

        // 4x 3D Multi-Slat AC Vents (aluminum bezel barrel + 3 horizontal louvers + chrome tab)
        const std::array<float, 4> ventX{-cabinHalfW + 0.13f, -0.15f, 0.15f, cabinHalfW - 0.13f};
        for (float vx : ventX) {
            const float u = vx / cabinHalfW;
            const float vz = dashFrontZ + 0.036f + 0.075f * (u * u);
            const float vy = dashTopY - 0.052f + 0.010f * (1.0f - u * u);
            const Quat ventQ = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -u * 0.18f);
            appendGaugeBarrelAndBezel(out.interiorShell, {vx, vy, vz}, ventQ,
                                      0.022f, 0.029f, 0.014f, 0.004f, 16, kTileAluminum, 1.0f);
            appendTubeSegment(out.interiorShell, {vx, vy, vz - 0.010f}, {vx, vy, vz + 0.001f},
                              0.021f, 0.021f, 12, kTileCarbon, 0.55f, {255, 255, 255, 255}, true);
            // 3 angled horizontal 3D slats + chrome directional tab
            for (int sl = -1; sl <= 1; ++sl) {
                appendOrientedBox(out.interiorShell,
                                  Pose{ventQ * Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, 0.25f),
                                       {vx, vy + static_cast<float>(sl) * 0.009f, vz + 0.002f}},
                                  {0.019f, 0.0018f, 0.005f}, kTileCarbon, 0.90f);
            }
            appendOrientedBox(out.interiorShell, Pose{ventQ, {vx, vy, vz + 0.006f}},
                              {0.004f, 0.004f, 0.003f}, kTileAluminum, 1.05f);
        }
    }

    // =========================================================================
    // 3. DEEP 3D BRUSHED-ALUMINUM GAUGE BARRELS, MINI FUEL/TEMP GAUGES,
    //    SCULPTED BINNACLE & 3D 7-LED SHIFT-LIGHT POD
    // =========================================================================
    {
        const Quat gTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, glayout.gaugeTiltRad);
        const Vec3 clusterCenter = (glayout.tachCenterLocal + glayout.speedCenterLocal) * 0.5f;

        // Low-profile 16-seg arched binnacle cowl (well below eye horizon for panoramic windshield)
        const int archSegs = 16;
        const int depthSegs = 4;
        std::vector<Vec3> bOuterPts;
        std::vector<Vec3> bInnerPts;
        std::vector<ColorRgba8> bCols;
        const float archW = 0.148f;
        const float archH = 0.048f;
        const float binnacleBackZ = clusterCenter.z - 0.025f;
        const float binnacleFrontZ = clusterCenter.z + 0.068f;

        for (int r = 0; r <= depthSegs; ++r) {
            const float tz = static_cast<float>(r) / static_cast<float>(depthSegs);
            const float z = binnacleBackZ + tz * (binnacleFrontZ - binnacleBackZ);
            const float archScale = 0.95f + 0.06f * std::sin(tz * kPi * 0.6f);
            const float ao = (r == 0) ? 0.78f : ((r == depthSegs) ? 1.0f : 0.94f);
            for (int c = 0; c <= archSegs; ++c) {
                const float t = static_cast<float>(c) / static_cast<float>(archSegs);
                const float ang = kPi * (1.0f - t);
                const float ca = std::cos(ang);
                const float sa = std::sin(ang);
                bOuterPts.push_back({clusterCenter.x + archW * archScale * ca,
                                     clusterCenter.y + (archH * archScale) * sa - 0.005f, z});
                bInnerPts.push_back({clusterCenter.x + (archW * archScale - 0.004f) * ca,
                                     clusterCenter.y + (archH * archScale - 0.004f) * sa - 0.005f, z});
                bCols.push_back(tintFromTile(kTileAlcantara, ao));
            }
        }
        appendSmoothGrid(out.interiorShell, archSegs, depthSegs, bOuterPts, bCols, kTileAlcantara, true);
        appendSmoothGrid(out.interiorShell, archSegs, depthSegs, bInnerPts, bCols, kTileCarbon, false);

        // Deep 3D Cylindrical Brushed-Aluminum Gauge Barrels + Bezel Rings (Tach & Speedo)
        appendGaugeBarrelAndBezel(out.interiorShell, glayout.tachCenterLocal, gTilt,
                                  0.036f, 0.043f, 0.020f, 0.012f, 28, kTileAluminum, 1.0f);
        appendGaugeBarrelAndBezel(out.interiorShell, glayout.speedCenterLocal, gTilt,
                                  0.036f, 0.043f, 0.020f, 0.012f, 28, kTileAluminum, 1.0f);

        // Two Mini Fuel & Coolant Temp Auxiliary Gauge Barrels flanking the main cluster
        for (int side = -1; side <= 1; side += 2) {
            const float sx = static_cast<float>(side);
            const Vec3 miniCenter = clusterCenter + Vec3{sx * 0.125f, -0.012f, 0.008f};
            appendGaugeBarrelAndBezel(out.interiorShell, miniCenter, gTilt,
                                      0.013f, 0.017f, 0.012f, 0.007f, 16, kTileAluminum, 1.0f);
            appendTubeSegment(out.interiorShell, miniCenter, miniCenter + gTilt.rotate({0.0f, 0.0f, 0.002f}),
                              0.0125f, 0.0125f, 14, kTileCarbon, 0.85f, {255, 255, 255, 255}, true);
            appendOrientedBox(out.interiorShell,
                              Pose{gTilt * Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, sx * 0.4f),
                                   miniCenter + gTilt.rotate({0.0f, 0.003f, 0.003f})},
                              {0.0012f, 0.008f, 0.001f}, kTileSeatRed, 1.05f);
        }

        // 3D Sculpted 7-LED Shift-Light Pod Housing along top brow of binnacle
        const Vec3 podBarPos = glayout.shiftLightCenterLocal + Vec3{0.0f, 0.0f, -0.004f};
        appendOrientedBox(out.interiorShell, Pose{gTilt, podBarPos},
                          {0.060f, 0.0065f, 0.008f}, kTileCarbon, 0.98f);
        for (int led = 0; led < 7; ++led) {
            const float lx = (static_cast<float>(led) - 3.0f) * 0.015f;
            appendGaugeBarrelAndBezel(out.interiorShell, glayout.shiftLightCenterLocal + Vec3{lx, 0.0f, 0.0f},
                                      gTilt, 0.0032f, 0.0048f, 0.003f, 0.002f, 10, kTileAluminum, 1.0f);
        }

        // Sculpted Steering Column Shroud + Dual Behind-Wheel Stalks (strictly behind wheel hub)
        const Quat wheelTiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, cfg.steeringWheelTiltRad);
        auto xfCol = [&](const Vec3& p) -> Vec3 {
            return cfg.steeringWheelHubLocal + wheelTiltQ.rotate(p);
        };
        appendTubeSegment(out.interiorShell,
                          xfCol({0.0f, 0.0f, -0.22f}),
                          xfCol({0.0f, 0.0f, -0.038f}),
                          0.034f, 0.027f, 14, kTileCarbon, 0.94f, {255, 255, 255, 255}, true);
        const Vec3 stalkBase = xfCol({0.0f, 0.004f, -0.068f});
        // Turn-signal & wiper stalks with metallic end tips
        for (int side = -1; side <= 1; side += 2) {
            const float sx = static_cast<float>(side);
            const Vec3 s0 = stalkBase + wheelTiltQ.rotate({sx * 0.025f, 0.0f, 0.0f});
            const Vec3 s1 = stalkBase + wheelTiltQ.rotate({sx * 0.125f, 0.024f, 0.006f});
            appendTubeSegment(out.interiorShell, s0, s1, 0.0055f, 0.0085f, 8, kTileCarbon, 0.92f, {255, 255, 255, 255}, true);
            appendTubeSegment(out.interiorShell, s1, s1 + wheelTiltQ.rotate({sx * 0.014f, 0.003f, 0.001f}),
                              0.0085f, 0.0075f, 8, kTileAluminum, 1.0f, {255, 255, 255, 255}, true);
        }
    }

    // =========================================================================
    // 4. DRIVER-ANGLED JDM CENTER STACK (3D KNOBS & TOGGLES), TUNNEL,
    //    3D ALUMINUM GATED H-PATTERN SHIFTER & HANDBRAKE
    // =========================================================================
    {
        const int tCols = 8;
        const int tRows = 8;
        std::vector<Vec3> tPts;
        std::vector<ColorRgba8> tColsRgba;
        const float tunnelTopY = floorY + 0.22f;
        const float tunnelHalfW = 0.135f;

        for (int r = 0; r <= tRows; ++r) {
            const float tz = static_cast<float>(r) / static_cast<float>(tRows);
            const float z = (firewallZ + 0.08f) + tz * (rearBulkZ - (firewallZ + 0.08f));
            const float heightScale = 1.0f - 0.35f * tz;
            const float ao = 0.80f + 0.16f * std::sin(tz * kPi);
            for (int c = 0; c <= tCols; ++c) {
                const float tx = static_cast<float>(c) / static_cast<float>(tCols);
                const float theta = (tx - 0.5f) * kPi;
                const float x = tunnelHalfW * std::sin(theta);
                const float y = floorY + (tunnelTopY - floorY) * heightScale * std::cos(theta);
                tPts.push_back({x, y, z});
                tColsRgba.push_back(tintFromTile(kTileLeather, ao));
            }
        }
        appendSmoothGrid(out.interiorShell, tCols, tRows, tPts, tColsRgba, kTileLeather, true);

        const float deckY = tunnelTopY - 0.01f;
        const float deckZ = dashFrontZ + 0.23f;
        appendOrientedBox(out.interiorShell, Pose{Quat::identity(), {0.0f, deckY, deckZ}},
                          {0.105f, 0.014f, 0.22f}, kTileCarbon, 1.0f);

        // Driver-Angled 90s JDM Center Stack + Protruding 3D Knobs & Toggle Switches
        const Quat stackYaw = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, driverSideSign * 0.16f);
        const Quat stackTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.34f);
        const Quat stackQ = stackYaw * stackTilt;
        const Vec3 stackCenter{0.0f, (dashTopY + deckY) * 0.5f + 0.012f, dashFrontZ + 0.048f};

        appendOrientedBox(out.interiorShell, Pose{stackQ, stackCenter}, {0.118f, 0.108f, 0.020f}, kTileCarbon, 0.96f);
        auto xfStack = [&](const Vec3& p) {
            return stackCenter + stackQ.rotate(p);
        };
        const ColorRgba8 glowCol = tintFromTile(kTileCenterStack, 1.0f);
        appendQuad(out.interiorShell,
                   xfStack({-0.102f, -0.092f, 0.021f}),
                   xfStack({ 0.102f, -0.092f, 0.021f}),
                   xfStack({ 0.102f,  0.092f, 0.021f}),
                   xfStack({-0.102f,  0.092f, 0.021f}),
                   kTileCenterStack, glowCol, glowCol, glowCol, glowCol);

        // 2x 3D Protruding Machined-Aluminum Rotary Knobs on audio/climate section
        for (float kx : {0.052f, 0.078f}) {
            const Vec3 k0 = xfStack({kx, -0.010f, 0.021f});
            const Vec3 k1 = xfStack({kx, -0.010f, 0.036f});
            appendTubeSegment(out.interiorShell, k0, k1, 0.010f, 0.009f, 12, kTileAluminum, 1.0f, {255, 255, 255, 255}, true);
        }
        // 2x 3D Toggle Switches with Red Flip Covers & Chrome Bat Handles
        for (float tx : {0.060f, 0.082f}) {
            const Vec3 swBase = xfStack({tx, -0.068f, 0.021f});
            appendOrientedBox(out.interiorShell, Pose{stackQ, xfStack({tx, -0.060f, 0.026f})},
                              {0.007f, 0.009f, 0.005f}, kTileSeatRed, 1.0f);
            appendTubeSegment(out.interiorShell, swBase, swBase + stackQ.rotate({0.0f, -0.008f, 0.016f}),
                              0.0025f, 0.0032f, 6, kTileAluminum, 1.05f, {255, 255, 255, 255}, true);
        }

        // 3D Aluminum Gated H-Pattern Shifter Plate + 4 Corner Hex Bolts + Boot + Titanium Knob
        const Vec3 shifterBase{0.0f, deckY + 0.015f, dashFrontZ + 0.175f};
        appendOrientedBox(out.interiorShell, Pose{Quat::identity(), shifterBase},
                          {0.056f, 0.005f, 0.062f}, kTileAluminum, 1.0f);
        // Dark recessed H-gate interior + 4 H-pattern gate rails
        appendOrientedBox(out.interiorShell, Pose{Quat::identity(), shifterBase + Vec3{0.0f, 0.003f, 0.0f}},
                          {0.040f, 0.0025f, 0.044f}, kTileCarbon, 0.80f);
        for (float gx : {-0.016f, 0.016f}) {
            appendOrientedBox(out.interiorShell, Pose{Quat::identity(), shifterBase + Vec3{gx, 0.0055f, -0.022f}},
                              {0.004f, 0.003f, 0.014f}, kTileAluminum, 1.02f);
            appendOrientedBox(out.interiorShell, Pose{Quat::identity(), shifterBase + Vec3{gx, 0.0055f,  0.022f}},
                              {0.004f, 0.003f, 0.014f}, kTileAluminum, 1.02f);
        }
        // 4 Silver Corner Hex Bolts
        for (float bx : {-0.046f, 0.046f}) {
            for (float bz : {-0.052f, 0.052f}) {
                appendTubeSegment(out.interiorShell,
                                  shifterBase + Vec3{bx, 0.005f, bz},
                                  shifterBase + Vec3{bx, 0.008f, bz},
                                  0.003f, 0.0028f, 6, kTileAluminum, 1.05f, {255, 255, 255, 255}, true);
            }
        }
        // 5-Ring Stitched Leather Boot
        for (int r = 0; r < 5; ++r) {
            const float t0 = static_cast<float>(r) / 5.0f;
            const float t1 = static_cast<float>(r + 1) / 5.0f;
            const float rad0 = 0.032f * (1.0f - 0.65f * t0) + 0.0035f * ((r & 1) ? 1.0f : -1.0f);
            const float rad1 = 0.032f * (1.0f - 0.65f * t1) + 0.0035f * (((r + 1) & 1) ? 1.0f : -1.0f);
            appendTubeSegment(out.interiorShell,
                              shifterBase + Vec3{0.0f, 0.005f + t0 * 0.068f, 0.0f},
                              shifterBase + Vec3{0.0f, 0.005f + t1 * 0.068f, 0.005f},
                              rad0, rad1, 12, kTileLeather, 0.92f);
        }
        // Chrome Stalk + Lathe-Turned Titanium Shift Knob + Red Shift-Pattern Cap
        const Vec3 stalkBot = shifterBase + Vec3{0.0f, 0.072f, 0.005f};
        const Vec3 stalkTop = shifterBase + Vec3{0.0f, 0.114f, 0.010f};
        appendTubeSegment(out.interiorShell, stalkBot, stalkTop, 0.0065f, 0.0065f, 8, kTileAluminum, 1.02f);
        const std::array<Vec2, 6> knobProf{
            Vec2{0.007f, 0.0f}, Vec2{0.016f, 0.012f}, Vec2{0.022f, 0.026f},
            Vec2{0.021f, 0.038f}, Vec2{0.014f, 0.048f}, Vec2{0.006f, 0.052f}
        };
        for (int k = 0; k < 5; ++k) {
            appendTubeSegment(out.interiorShell,
                              stalkTop + Vec3{0.0f, knobProf[k].y, 0.0f},
                              stalkTop + Vec3{0.0f, knobProf[k + 1].y, 0.0f},
                              knobProf[k].x, knobProf[k + 1].x, 14, kTileAluminum, 1.02f,
                              {255, 255, 255, 255}, k == 4);
        }
        appendTubeSegment(out.interiorShell,
                          stalkTop + Vec3{0.0f, 0.050f, 0.0f},
                          stalkTop + Vec3{0.0f, 0.0535f, 0.0f},
                          0.0085f, 0.0080f, 12, kTileSeatRed, 1.0f, {255, 255, 255, 255}, true);

        // Leather Handbrake Lever + Chrome Release Button
        const Vec3 hbBase{-driverSideSign * 0.065f, deckY + 0.012f, dashFrontZ + 0.34f};
        const Vec3 hbMid = hbBase + Vec3{0.0f, 0.032f, -0.07f};
        const Vec3 hbTip = hbBase + Vec3{0.0f, 0.060f, -0.15f};
        appendTubeSegment(out.interiorShell, hbBase, hbMid, 0.012f, 0.015f, 8, kTileLeather, 0.94f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, hbMid, hbTip, 0.015f, 0.013f, 8, kTileLeather, 0.98f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, hbTip, hbTip + Vec3{0.0f, 0.004f, -0.010f},
                          0.0065f, 0.006f, 8, kTileAluminum, 1.05f, {255, 255, 255, 255}, true);
    }

    // =========================================================================
    // 5. DETAILED DOOR CARDS (WIDE OPEN SIDE WINDOWS)
    // =========================================================================
    {
        const float doorStartZ = cowlFrontZ;
        const float doorEndZ = rearBulkZ;

        for (int side = -1; side <= 1; side += 2) {
            const float s = static_cast<float>(side);
            const float outerX = s * cabinHalfW;
            const float innerX = s * (cabinHalfW - 0.042f);
            const bool flip = (side < 0);

            std::vector<Vec3> dPts;
            std::vector<ColorRgba8> dCols;
            for (int r = 0; r <= 5; ++r) {
                const float ty = static_cast<float>(r) / 5.0f;
                const float y = floorY + ty * (beltY - floorY);
                const float sculptX = (ty > 0.32f && ty < 0.78f) ? (outerX - s * 0.030f) : outerX;
                const float ao = (r == 0) ? 0.68f : ((r == 5) ? 1.0f : 0.90f);
                for (int c = 0; c <= 8; ++c) {
                    const float tz = static_cast<float>(c) / 8.0f;
                    const float z = doorStartZ + tz * (doorEndZ - doorStartZ);
                    dPts.push_back({sculptX, y, z});
                    dCols.push_back(tintFromTile(kTileLeather, ao));
                }
            }
            appendSmoothGrid(out.interiorShell, 8, 5, dPts, dCols, kTileLeather, flip);

            // Upper beltline trim (low & flush for wide open side windows)
            appendOrientedBox(out.interiorShell,
                              Pose{Quat::identity(), {outerX - s * 0.020f, beltY, 0.5f * (doorStartZ + doorEndZ)}},
                              {0.022f, 0.016f, 0.5f * (doorEndZ - doorStartZ)}, kTileAlcantara, 0.96f);

            // Recessed Leather Armrest + Backlit Power-Window Switch Pod + Angled Metallic Door Pull
            const float armY = floorY + 0.27f;
            const float armZ = dashFrontZ + 0.26f;
            appendOrientedBox(out.interiorShell,
                              Pose{Quat::identity(), {innerX - s * 0.018f, armY, armZ}},
                              {0.034f, 0.024f, 0.22f}, kTileLeather, 0.98f);
            // Backlit power-window switch pod on armrest front
            appendOrientedBox(out.interiorShell,
                              Pose{Quat::identity(), {innerX - s * 0.018f, armY + 0.025f, armZ - 0.10f}},
                              {0.018f, 0.004f, 0.042f}, kTileCarbon, 1.0f);
            appendOrientedBox(out.interiorShell,
                              Pose{Quat::identity(), {innerX - s * 0.018f, armY + 0.029f, armZ - 0.10f}},
                              {0.009f, 0.002f, 0.022f}, kTileCenterStack, 1.0f);

            // Angled brushed-metallic inner door pull handle
            appendTubeSegment(out.interiorShell,
                              {innerX - s * 0.032f, armY + 0.025f, armZ - 0.16f},
                              {innerX - s * 0.022f, armY + 0.095f, armZ - 0.19f},
                              0.011f, 0.011f, 10, kTileAluminum, 1.02f, {255, 255, 255, 255}, true);

            // Circular metallic speaker bezel + grille
            const float spkY = floorY + 0.135f;
            const float spkZ = dashFrontZ + 0.06f;
            const Quat spkQ = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -s * kPi * 0.5f);
            appendGaugeBarrelAndBezel(out.interiorShell, {outerX - s * 0.006f, spkY, spkZ}, spkQ,
                                      0.056f, 0.068f, 0.008f, 0.006f, 20, kTileAluminum, 0.94f);
            appendOrientedBox(out.interiorShell,
                              Pose{Quat::identity(), {outerX - s * 0.005f, spkY, spkZ}},
                              {0.004f, 0.054f, 0.054f}, kTileSpeaker, 0.88f);
        }
    }

    // =========================================================================
    // 6. SLIM SWEPT A-PILLARS (0.022m), HIGH PANORAMIC ROOF (+30cm HEADROOM),
    //    ULTRA-SLIM HEADER TRIM, REAR BULKHEAD & TUBULAR GT ROLL-CAGE
    // =========================================================================
    {
        const float roofHalfW = cabinHalfW - 0.10f;

        for (int side = -1; side <= 1; side += 2) {
            const float s = static_cast<float>(side);
            const Vec3 pBase{s * (cabinHalfW - 0.020f), beltY, cowlFrontZ + 0.04f};
            const Vec3 pMid{s * (cabinHalfW - 0.050f), 0.5f * (beltY + roofY - 0.025f), 0.5f * (cowlFrontZ + roofFrontZ) - 0.01f};
            const Vec3 pTop{s * roofHalfW, roofY - 0.020f, roofFrontZ};
            const Vec3 pRear{s * roofHalfW, roofY - 0.020f, rearBulkZ};
            const Vec3 pBFloor{s * (cabinHalfW - 0.02f), beltY, rearBulkZ};

            // Slimmer 0.022m A-pillars for wide panoramic windshield + side window view
            appendTubeSegment(out.interiorShell, pBase, pMid, 0.024f, 0.022f, 10, kTileAlcantara, 0.92f, {255, 255, 255, 255}, true);
            appendTubeSegment(out.interiorShell, pMid, pTop, 0.022f, 0.021f, 10, kTileAlcantara, 0.94f, {255, 255, 255, 255}, true);
            appendTubeSegment(out.interiorShell, pTop, pRear, 0.024f, 0.024f, 10, kTileAlcantara, 0.94f, {255, 255, 255, 255}, true);
            appendTubeSegment(out.interiorShell, pRear, pBFloor, 0.036f, 0.040f, 10, kTileAlcantara, 0.90f, {255, 255, 255, 255}, true);
        }

        // High Enclosed Curved Roof Headliner
        const int rCols = 10;
        const int rRows = 6;
        std::vector<Vec3> roofInPts;
        std::vector<Vec3> roofOutPts;
        std::vector<ColorRgba8> roofCols;
        for (int r = 0; r <= rRows; ++r) {
            const float tz = static_cast<float>(r) / static_cast<float>(rRows);
            const float z = roofFrontZ + tz * (rearBulkZ - roofFrontZ);
            for (int c = 0; c <= rCols; ++c) {
                const float tx = static_cast<float>(c) / static_cast<float>(rCols);
                const float u = tx * 2.0f - 1.0f;
                const float x = u * roofHalfW;
                const float crown = 0.032f * (1.0f - u * u);
                roofInPts.push_back({x, roofY + crown - 0.008f, z});
                roofOutPts.push_back({x, roofY + crown, z});
                roofCols.push_back(tintFromTile(kTileAlcantara, 0.90f + 0.08f * (1.0f - u * u)));
            }
        }
        appendSmoothGrid(out.interiorShell, rCols, rRows, roofInPts, roofCols, kTileAlcantara, false);
        appendSmoothGrid(out.interiorShell, rCols, rRows, roofOutPts, roofCols, kTileCarbon, true);

        // Ultra-slim 0.006m flush top header trim (no hanging sun visors!)
        appendOrientedBox(out.interiorShell,
                          Pose{Quat::identity(), {0.0f, roofY - 0.014f, roofFrontZ + 0.022f}},
                          {roofHalfW, 0.006f, 0.024f}, kTileAlcantara, 0.92f);

        // Closed Rear Bulkhead Wall
        std::vector<Vec3> bkPts;
        std::vector<ColorRgba8> bkCols;
        for (int r = 0; r <= 4; ++r) {
            const float ty = static_cast<float>(r) / 4.0f;
            const float y = floorY + ty * (roofY - floorY);
            const float w = cabinHalfW - ty * (cabinHalfW - roofHalfW);
            const float ao = 0.68f + 0.28f * ty;
            for (int c = 0; c <= 6; ++c) {
                const float tx = static_cast<float>(c) / 6.0f;
                const float x = -w + tx * (2.0f * w);
                bkPts.push_back({x, y, rearBulkZ});
                bkCols.push_back(tintFromTile(kTileCarpet, ao));
            }
        }
        appendSmoothGrid(out.interiorShell, 6, 4, bkPts, bkCols, kTileCarpet, true);

        // Full Tubular Brushed-Titanium GT Roll-Cage (main hoop + harness bar + diagonal + halo rails)
        const float rbZ = rearBulkZ - 0.085f;
        const float rbHalfW = cabinHalfW - 0.11f;
        const float rbTopY = roofY - 0.042f;
        const Vec3 rbBL{-rbHalfW, floorY + 0.06f, rbZ};
        const Vec3 rbTL{-rbHalfW + 0.05f, rbTopY, rbZ};
        const Vec3 rbTR{rbHalfW - 0.05f, rbTopY, rbZ};
        const Vec3 rbBR{rbHalfW, floorY + 0.06f, rbZ};
        const Vec3 rbHarnessL{-rbHalfW + 0.02f, floorY + 0.44f, rbZ};
        const Vec3 rbHarnessR{rbHalfW - 0.02f, floorY + 0.44f, rbZ};
        appendTubeSegment(out.interiorShell, rbBL, rbTL, 0.022f, 0.022f, 12, kTileAluminum, 0.98f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, rbTL, rbTR, 0.022f, 0.022f, 12, kTileAluminum, 1.00f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, rbTR, rbBR, 0.022f, 0.022f, 12, kTileAluminum, 0.98f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, rbHarnessL, rbHarnessR, 0.018f, 0.018f, 10, kTileAluminum, 0.98f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, rbTL, rbHarnessR, 0.018f, 0.018f, 10, kTileAluminum, 0.96f, {255, 255, 255, 255}, true);
        // Overhead cage side halo bars along roof edges
        appendTubeSegment(out.interiorShell, rbTL, {-roofHalfW + 0.03f, rbTopY, roofFrontZ + 0.14f},
                          0.018f, 0.018f, 10, kTileAluminum, 0.96f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.interiorShell, rbTR, {roofHalfW - 0.03f, rbTopY, roofFrontZ + 0.14f},
                          0.018f, 0.018f, 10, kTileAluminum, 0.96f, {255, 255, 255, 255}, true);
    }

    // =========================================================================
    // 7. 3D RACING BUCKET SEATS + 4-POINT HARNESS
    // =========================================================================
    {
        const float seatY = floorY + 0.05f;
        const float seatZ = cfg.driverEyeLocal.z + 0.02f;
        const float passX = -cfg.driverEyeLocal.x;
        const float seatScaleW = std::clamp((cabinHalfW - 0.24f) / 0.50f, 0.85f, 1.0f);

        appendSeatBucket(out.interiorShell, {passX, seatY, seatZ}, 0.0f, true, seatScaleW);
        appendSeatBucket(out.interiorShell, {cfg.driverEyeLocal.x, seatY, seatZ}, 0.0f, false, seatScaleW);
    }

    // =========================================================================
    // 8. 48x14 CONTOURED GT STEERING WHEEL + BEVELED SPOKES + LIGHTENING
    //    CUTOUTS + 6 HEX BOLTS + TRICOLOR CREST + CARBON PADDLE SHIFTERS
    // =========================================================================
    {
        const Quat wheelTiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, cfg.steeringWheelTiltRad);
        auto xfWheel = [&](const Vec3& local) -> Vec3 {
            return cfg.steeringWheelHubLocal + wheelTiltQ.rotate(local);
        };

        const float R = cfg.steeringWheelRadius;
        const float baseTubeR = 0.017f;
        const int majorSegs = 48;
        const int minorSegs = 14;

        const uint32_t baseIdx = static_cast<uint32_t>(out.steeringWheel.vertices.size());
        for (int i = 0; i <= majorSegs; ++i) {
            const float u = static_cast<float>(i) / static_cast<float>(majorSegs);
            const float a = u * 2.0f * kPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            const float swellL = std::exp(-std::pow(a - 2.60f, 2.0f) * 28.0f);
            const float swellR = std::exp(-std::pow(a - 0.54f, 2.0f) * 28.0f);
            const float tubeR = baseTubeR * (1.0f + 0.18f * (swellL + swellR));

            const bool isTopStripe = (std::abs(sa - 1.0f) < 0.015f && ca > -0.20f);
            const AtlasTile& rimTile = isTopStripe ? kTileSeatRed : kTileLeather;

            for (int j = 0; j <= minorSegs; ++j) {
                const float v = static_cast<float>(j) / static_cast<float>(minorSegs);
                const float b = v * 2.0f * kPi;
                const float cb = std::cos(b);
                const float sb = std::sin(b);
                const float radial = R + tubeR * cb;
                const Vec3 pLocal{radial * ca, radial * sa, tubeR * sb};
                const Vec3 nLocal{cb * ca, cb * sa, sb};
                const Vec2 uv = mapTileUv(rimTile, std::fmod(u * 4.0f, 1.0f), v);
                out.steeringWheel.vertices.push_back(Vertex{
                    xfWheel(pLocal),
                    wheelTiltQ.rotate(nLocal).normalized(),
                    uv,
                    tintFromTile(rimTile, 1.0f),
                    rimTile.envWeight
                });
            }
        }
        const int stride = minorSegs + 1;
        for (int i = 0; i < majorSegs; ++i) {
            for (int j = 0; j < minorSegs; ++j) {
                const uint32_t i00 = baseIdx + static_cast<uint32_t>(i * stride + j);
                const uint32_t i10 = baseIdx + static_cast<uint32_t>((i + 1) * stride + j);
                const uint32_t i01 = i00 + 1;
                const uint32_t i11 = i10 + 1;
                out.steeringWheel.indices.push_back(i00);
                out.steeringWheel.indices.push_back(i10);
                out.steeringWheel.indices.push_back(i11);
                out.steeringWheel.indices.push_back(i00);
                out.steeringWheel.indices.push_back(i11);
                out.steeringWheel.indices.push_back(i01);
            }
        }

        // Circular Beveled Hub + 6 Silver Hex Bolts + GT Tricolor Horn Crest
        appendTubeSegment(out.steeringWheel,
                          xfWheel({0.0f, 0.0f, -0.026f}),
                          xfWheel({0.0f, 0.0f,  0.014f}),
                          0.042f, 0.039f, 20, kTileCarbon, 0.96f, {255, 255, 255, 255}, true);
        appendGaugeBarrelAndBezel(out.steeringWheel, xfWheel({0.0f, 0.0f, 0.010f}), wheelTiltQ,
                                  0.026f, 0.039f, 0.004f, 0.005f, 20, kTileAluminum, 1.02f);
        // Tricolor GT Horn Crest (Red / White-Aluminum / Blue)
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({-0.008f, 0.0f, 0.015f})},
                          {0.0045f, 0.010f, 0.003f}, kTileSeatRed, 1.0f);
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({ 0.000f, 0.0f, 0.015f})},
                          {0.0045f, 0.010f, 0.003f}, kTileAluminum, 1.05f);
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({ 0.008f, 0.0f, 0.015f})},
                          {0.0045f, 0.010f, 0.003f}, kTileCenterStack, 1.0f, {90, 175, 255, 255});

        for (int b = 0; b < 6; ++b) {
            const float ba = (static_cast<float>(b) / 6.0f) * 2.0f * kPi;
            const Vec3 bp{0.031f * std::cos(ba), 0.031f * std::sin(ba), 0.015f};
            appendTubeSegment(out.steeringWheel, xfWheel(bp), xfWheel(bp + Vec3{0.0f, 0.0f, 0.004f}),
                              0.0032f, 0.0028f, 6, kTileAluminum, 1.05f, {255, 255, 255, 255}, true);
        }

        // 3 Beveled Metallic Spokes with Lightening Cutout Rails
        for (int side = -1; side <= 1; side += 2) {
            const float sx = static_cast<float>(side);
            // Upper & lower metallic rails framing a hollow lightening slot
            appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({sx * 0.090f,  0.004f, -0.002f})},
                              {0.052f, 0.0055f, 0.0055f}, kTileAluminum, 1.02f);
            appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({sx * 0.090f, -0.016f, -0.002f})},
                              {0.052f, 0.0055f, 0.0055f}, kTileAluminum, 1.02f);
            appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({sx * 0.132f, -0.006f, -0.002f})},
                              {0.010f, 0.015f, 0.0055f}, kTileAluminum, 1.0f);
            appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({sx * 0.048f, -0.006f, -0.002f})},
                              {0.010f, 0.015f, 0.0055f}, kTileAluminum, 1.0f);
        }
        // Bottom spoke with dual metallic rails & lightening slot
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({-0.010f, -0.088f, -0.002f})},
                          {0.0055f, 0.050f, 0.0055f}, kTileAluminum, 1.02f);
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({ 0.010f, -0.088f, -0.002f})},
                          {0.0055f, 0.050f, 0.0055f}, kTileAluminum, 1.02f);
        appendOrientedBox(out.steeringWheel, Pose{wheelTiltQ, xfWheel({ 0.000f, -0.130f, -0.002f})},
                          {0.015f, 0.010f, 0.0055f}, kTileAluminum, 1.0f);

        // 3D Sculpted Carbon Paddle Shifters with Red +/- Tips
        for (int side = -1; side <= 1; side += 2) {
            const float sx = static_cast<float>(side);
            const Quat padQ = wheelTiltQ * Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, -sx * 0.14f);
            appendOrientedBox(out.steeringWheel,
                              Pose{padQ, xfWheel({sx * 0.094f, 0.022f, -0.025f})},
                              {0.015f, 0.046f, 0.004f}, kTileCarbon, 0.98f);
            appendOrientedBox(out.steeringWheel,
                              Pose{padQ, xfWheel({sx * 0.100f, 0.056f, -0.024f})},
                              {0.007f, 0.011f, 0.0045f}, kTileSeatRed, 1.05f);
            appendTubeSegment(out.steeringWheel,
                              xfWheel({sx * 0.036f, 0.004f, -0.022f}),
                              xfWheel({sx * 0.086f, 0.014f, -0.024f}),
                              0.005f, 0.005f, 6, kTileAluminum, 1.0f, {255, 255, 255, 255}, true);
        }
    }

    // =========================================================================
    // 9. COMPACT BEVELED REAR-VIEW MIRROR + SLEEK CARBON WING MIRROR PODS
    // =========================================================================
    {
        const float mw = cfg.mirrorSizeMeters.x * 0.5f;
        const float mh = cfg.mirrorSizeMeters.y * 0.5f;
        const Quat mirrorTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.10f);
        appendOrientedBox(out.mirrorHousing,
                          Pose{mirrorTilt, cfg.mirrorLocal + Vec3{0.0f, 0.0f, -0.013f}},
                          {mw + 0.009f, mh + 0.008f, 0.010f}, kTileCarbon, 0.96f);
        appendOrientedBox(out.mirrorHousing,
                          Pose{mirrorTilt, cfg.mirrorLocal + Vec3{0.0f, 0.0f, -0.022f}},
                          {mw - 0.008f, mh - 0.004f, 0.007f}, kTileLeather, 0.92f);

        const Vec3 mTop = cfg.mirrorLocal + Vec3{0.0f, mh + 0.005f, -0.013f};
        const Vec3 mMid = {cfg.mirrorLocal.x, 0.5f * (mTop.y + roofY - 0.015f), cfg.mirrorLocal.z - 0.025f};
        const Vec3 mRoof{cfg.mirrorLocal.x, roofY - 0.015f, roofFrontZ + 0.02f};
        appendTubeSegment(out.mirrorHousing, mTop, mMid, 0.007f, 0.008f, 8, kTileAluminum, 0.95f, {255, 255, 255, 255}, true);
        appendTubeSegment(out.mirrorHousing, mMid, mRoof, 0.008f, 0.011f, 8, kTileCarbon, 0.95f, {255, 255, 255, 255}, true);

        auto xfM = [&](const Vec3& p) -> Vec3 {
            return cfg.mirrorLocal + mirrorTilt.rotate(p);
        };
        const Vec3 mNorm = mirrorTilt.rotate({0.0f, 0.0f, 1.0f}).normalized();
        const ColorRgba8 mirrorTint{238, 244, 252, 255};
        const uint32_t mBase = static_cast<uint32_t>(out.mirrorGlass.vertices.size());
        out.mirrorGlass.vertices.push_back(Vertex{xfM({-mw, -mh, 0.001f}), mNorm, {0.0f, 0.0f}, mirrorTint, 0.9f});
        out.mirrorGlass.vertices.push_back(Vertex{xfM({ mw, -mh, 0.001f}), mNorm, {1.0f, 0.0f}, mirrorTint, 0.9f});
        out.mirrorGlass.vertices.push_back(Vertex{xfM({ mw,  mh, 0.001f}), mNorm, {1.0f, 1.0f}, mirrorTint, 0.9f});
        out.mirrorGlass.vertices.push_back(Vertex{xfM({-mw,  mh, 0.001f}), mNorm, {0.0f, 1.0f}, mirrorTint, 0.9f});
        out.mirrorGlass.indices = {mBase + 0, mBase + 1, mBase + 2, mBase + 0, mBase + 2, mBase + 3};

        // Sleek Compact Carbon Aerodynamic Side Mirror Pods anchored at A-pillar/door corner
        for (int side = -1; side <= 1; side += 2) {
            const float s = static_cast<float>(side);
            const Vec3 mount{s * (cabinHalfW - 0.015f), beltY + 0.014f, cowlFrontZ + 0.05f};
            const Vec3 podCenter{s * (cabinHalfW + 0.068f), beltY + 0.038f, cowlFrontZ + 0.072f};
            appendTubeSegment(out.interiorShell, mount, podCenter + Vec3{-s * 0.035f, -0.008f, -0.004f},
                              0.013f, 0.011f, 8, kTileCarbon, 0.94f, {255, 255, 255, 255}, true);
            const Quat podQ = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -s * 0.24f);
            appendOrientedBox(out.interiorShell, Pose{podQ, podCenter},
                              {0.052f, 0.028f, 0.026f}, kTileCarbon, 0.96f);
            appendTubeSegment(out.interiorShell,
                              podCenter + podQ.rotate({0.0f, 0.0f, 0.020f}),
                              podCenter + podQ.rotate({0.0f, 0.0f, -0.044f}),
                              0.030f, 0.015f, 10, kTileCarbon, 0.96f, {255, 255, 255, 255}, true);
            appendOrientedBox(out.interiorShell, Pose{podQ, podCenter + podQ.rotate({0.0f, 0.0f, 0.027f})},
                              {0.042f, 0.021f, 0.003f}, kTileAluminum, 0.75f);
        }
    }

    // =========================================================================
    // 10. GAUGE CLUSTER BASE & ANALOG NEEDLES
    // =========================================================================
    {
        const Quat gTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, glayout.gaugeTiltRad);
        const Vec3 clusterCenter = (glayout.tachCenterLocal + glayout.speedCenterLocal) * 0.5f;
        const Vec3 gNorm = gTilt.rotate({0.0f, 0.0f, 1.0f}).normalized();
        const float cw = 0.122f;
        const float ch = 0.058f;
        auto xfG = [&](const Vec3& p) -> Vec3 {
            return clusterCenter + gTilt.rotate(p);
        };
        const ColorRgba8 faceCol{245, 248, 255, 255};
        const uint32_t gBase = static_cast<uint32_t>(out.gaugeClusterBase.vertices.size());
        out.gaugeClusterBase.vertices.push_back(Vertex{xfG({-cw, -ch, 0.0f}), gNorm, {0.0f, 0.0f}, faceCol, 0.0f});
        out.gaugeClusterBase.vertices.push_back(Vertex{xfG({ cw, -ch, 0.0f}), gNorm, {1.0f, 0.0f}, faceCol, 0.0f});
        out.gaugeClusterBase.vertices.push_back(Vertex{xfG({ cw,  ch, 0.0f}), gNorm, {1.0f, 1.0f}, faceCol, 0.0f});
        out.gaugeClusterBase.vertices.push_back(Vertex{xfG({-cw,  ch, 0.0f}), gNorm, {0.0f, 1.0f}, faceCol, 0.0f});
        out.gaugeClusterBase.indices = {gBase + 0, gBase + 1, gBase + 2, gBase + 0, gBase + 2, gBase + 3};

        appendNeedleMesh(out.tachNeedle, glayout.tachCenterLocal, glayout.gaugeTiltRad, 0.031f);
        appendNeedleMesh(out.speedNeedle, glayout.speedCenterLocal, glayout.gaugeTiltRad, 0.031f);
    }

    return out;
}

float computeTachNeedleAngleRad(float rpm, float maxRpm) {
    const float safeMax = std::max(maxRpm, 1000.0f);
    const float t = std::clamp(rpm / safeMax, 0.0f, 1.0f);
    // Sweep [-2.2, +2.2] rad where 0 = 12 o'clock and positive = clockwise.
    return -2.2f + t * 4.4f;
}

float computeSpeedNeedleAngleRad(float speedValue, float maxScale) {
    const float safeMax = std::max(maxScale, 1.0f);
    const float t = std::clamp(speedValue / safeMax, 0.0f, 1.0f);
    return -2.2f + t * 4.4f;
}

namespace render_internal {

SubMesh buildDriverGloveMesh(float sideSign) {
    return buildDriverGloveMesh(sideSign, GloveStyle::ClassicRedBlack);
}

SubMesh buildDriverGloveMesh(float sideSign, GloveStyle style) {
    SubMesh mesh;
    const float s = (sideSign < 0.0f) ? -1.0f : 1.0f;

    ColorRgba8 backCol{240, 240, 245, 255};
    ColorRgba8 palmCol{230, 230, 235, 255};
    ColorRgba8 accentCol{255, 235, 235, 255};
    ColorRgba8 studCol{255, 255, 255, 255};
    AtlasTile backTile = kTileAlcantara;
    AtlasTile palmTile = kTileLeather;
    AtlasTile accentTile = kTileSeatRed;

    switch (style) {
        case GloveStyle::CarbonPro:
            backTile = kTileCarbon;
            backCol = {225, 232, 242, 255};
            palmCol = {205, 210, 220, 255};
            accentTile = kTileAluminum;
            accentCol = {140, 210, 255, 255};
            break;
        case GloveStyle::RetroTanLeather:
            backTile = kTileLeather;
            palmTile = kTileLeather;
            backCol = {215, 148, 86, 255};
            palmCol = {185, 118, 66, 255};
            accentTile = kTileLeather;
            accentCol = {240, 198, 132, 255};
            studCol = {235, 198, 108, 255};
            break;
        case GloveStyle::GtBlueWhite:
            backTile = kTileAlcantara;
            backCol = {62, 135, 235, 255};
            palmCol = {228, 234, 245, 255};
            accentTile = kTileAluminum;
            accentCol = {245, 248, 255, 255};
            break;
        case GloveStyle::NeonTrack:
            backTile = kTileCarbon;
            backCol = {46, 54, 68, 255};
            palmCol = {38, 42, 52, 255};
            accentTile = kTileAluminum;
            accentCol = {80, 255, 175, 255};
            studCol = {70, 255, 220, 255};
            break;
        case GloveStyle::StealthBlack:
            backTile = kTileAlcantara;
            palmTile = kTileLeather;
            backCol = {58, 60, 66, 255};
            palmCol = {48, 50, 56, 255};
            accentTile = kTileCarbon;
            accentCol = {82, 86, 94, 255};
            studCol = {115, 120, 128, 255};
            break;
        case GloveStyle::ClassicRedBlack:
        default:
            break;
    }

    // Palm & contoured backhand centered at grip origin, fingers curling forward (-Z)
    appendOrientedBox(mesh, Pose{Quat::identity(), {0.0f, 0.004f, 0.006f}},
                      {0.041f, 0.016f, 0.044f}, backTile, 0.94f, backCol);
    appendOrientedBox(mesh, Pose{Quat::identity(), {0.0f, -0.009f, 0.006f}},
                      {0.039f, 0.006f, 0.041f}, palmTile, 0.86f, palmCol);
    // Racing knuckle protector strip across top of hand
    appendOrientedBox(mesh, Pose{Quat::identity(), {0.0f, 0.019f, -0.020f}},
                      {0.038f, 0.004f, 0.010f}, accentTile, 0.98f, accentCol);
    // Gauntlet wrist cuff + snap stud
    const Quat cuffTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.08f);
    appendOrientedBox(mesh, Pose{cuffTilt, {0.0f, 0.002f, 0.068f}},
                      {0.037f, 0.019f, 0.026f}, palmTile, 0.90f, backCol);
    appendOrientedBox(mesh, Pose{cuffTilt, {s * 0.018f, 0.020f, 0.066f}},
                      {0.010f, 0.003f, 0.009f}, kTileAluminum, 0.98f, studCol);
    // Four curled fingers wrapping around rim (-Z -> -Y curl)
    const Quat fingerCurl1 = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -0.52f);
    const Quat fingerCurl2 = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -1.18f);
    for (int f = 0; f < 4; ++f) {
        const float fx = (static_cast<float>(f) - 1.5f) * 0.019f;
        appendOrientedBox(mesh, Pose{fingerCurl1, {fx, -0.003f, -0.046f}},
                          {0.0082f, 0.0085f, 0.016f}, palmTile, 0.92f, palmCol);
        appendOrientedBox(mesh, Pose{fingerCurl2, {fx, -0.018f, -0.058f}},
                          {0.0076f, 0.0078f, 0.014f}, backTile, 0.88f, backCol);
    }
    // Opposing thumb wrapping inward toward wheel spoke/bolster
    appendTubeSegment(mesh,
                      {-s * 0.036f, -0.004f, 0.012f},
                      {-s * 0.052f, -0.012f, -0.030f},
                      0.011f, 0.009f, 8, palmTile, 0.92f, palmCol, true);
    return mesh;
}

}  // namespace render_internal

}  // namespace turismo
