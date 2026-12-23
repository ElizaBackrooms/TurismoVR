#include "turismo/course_loader.h"
#include "disc_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

namespace turismo {

namespace {

constexpr std::array<uint32_t, 8> kCourseBlockPolyStrides = {
    12, 12, 20, 24, 12, 12, 20, 24
};

constexpr std::array<uint32_t, 8> kSceneMeshPolyStrides = {
    12, 12, 20, 24, 24, 24, 32, 36
};

struct BlockMeshSlice {
    size_t vertsOff = 0;
    uint32_t vertCount = 0;
    std::array<size_t, 8> groupOffs{};
    std::array<uint16_t, 8> groupCounts{};
    size_t tailAOff = 0;
    uint16_t tailACount = 0;
    size_t tailBOff = 0;
    uint16_t tailBCount = 0;
    size_t endOff = 0;
};

bool parseBlockMeshSlice(std::span<const uint8_t> data, size_t pos, BlockMeshSlice& out) {
    if (pos + 68u > data.size()) {
        return false;
    }
    const int32_t fc = disc_internal::readS32Le(data.data() + pos + 44u);
    if (fc < 0) {
        return false;
    }
    out.vertCount = static_cast<uint32_t>(fc);
    for (int g = 0; g < 8; ++g) {
        out.groupCounts[static_cast<size_t>(g)] =
            disc_internal::readU16Le(data.data() + pos + 48u + static_cast<size_t>(g) * 2u);
    }
    out.tailACount = disc_internal::readU16Le(data.data() + pos + 64u);
    out.tailBCount = disc_internal::readU16Le(data.data() + pos + 66u);

    size_t q = pos + 68u;
    out.vertsOff = q;
    q += static_cast<size_t>(out.vertCount) * 8u;
    for (int g = 0; g < 8; ++g) {
        out.groupOffs[static_cast<size_t>(g)] = q;
        q += static_cast<size_t>(out.groupCounts[static_cast<size_t>(g)]) *
             kCourseBlockPolyStrides[static_cast<size_t>(g)];
    }
    out.tailAOff = q;
    q += static_cast<size_t>(out.tailACount) * 16u;
    out.tailBOff = q;
    q += static_cast<size_t>(out.tailBCount) * 20u;
    out.endOff = q;
    return q <= data.size();
}

ColorRgba8 decodeCourseRgb(uint32_t word, bool isTextured) {
    uint8_t r = static_cast<uint8_t>(word & 0xFFu);
    uint8_t g = static_cast<uint8_t>((word >> 8) & 0xFFu);
    uint8_t b = static_cast<uint8_t>((word >> 16) & 0xFFu);
    if (isTextured && !(r == 255 && g == 255 && b == 255)) {
        r = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(r) * 2));
        g = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(g) * 2));
        b = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(b) * 2));
    }
    return {r, g, b, 255};
}

class CourseTexCache {
public:
    CourseTexCache(const disc_internal::Ps1Vram& vram, std::vector<RgbaTexture>& outTextures)
        : vram_(vram), outTextures_(outTextures) {}

    int getOrDecode(uint16_t tpage, uint16_t clut) {
        const uint32_t key = (static_cast<uint32_t>(tpage) << 16) | clut;
        auto it = map_.find(key);
        if (it != map_.end()) {
            return it->second;
        }
        RgbaTexture tex;
        vram_.decodePageToRgba(tpage, clut, tex);
        const int idx = static_cast<int>(outTextures_.size());
        outTextures_.push_back(std::move(tex));
        map_.emplace(key, idx);
        return idx;
    }

private:
    const disc_internal::Ps1Vram& vram_;
    std::vector<RgbaTexture>& outTextures_;
    std::unordered_map<uint32_t, int> map_;
};

// Rotates a local vector by GT1 YXZ Euler angles (4096 = 2*pi).
Vec3 rotateGt1Yxz(const Vec3& v, int16_t rxRaw, int16_t ryRaw, int16_t rzRaw) {
    const float kScale = 2.0f * kPi / static_cast<float>(kGt1AngleTurn);
    const float rx = static_cast<float>(rxRaw) * kScale;
    const float ry = static_cast<float>(ryRaw) * kScale;
    const float rz = static_cast<float>(rzRaw) * kScale;

    // Z
    const float cz = std::cos(rz), sz = std::sin(rz);
    const float x1 = v.x * cz - v.y * sz;
    const float y1 = v.x * sz + v.y * cz;
    const float z1 = v.z;

    // X
    const float cx = std::cos(rx), sx = std::sin(rx);
    const float x2 = x1;
    const float y2 = y1 * cx - z1 * sx;
    const float z2 = y1 * sx + z1 * cx;

    // Y
    const float cy = std::cos(ry), sy = std::sin(ry);
    return {
        x2 * cy + z2 * sy,
        y2,
        -x2 * sy + z2 * cy
    };
}

void recomputeLineTangents(std::vector<RacingLineWaypoint>& wps, bool closedLoop) {
    const size_t n = wps.size();
    if (n == 0) {
        return;
    }
    if (n == 1) {
        wps[0].tangent = {0.0f, 0.0f, -1.0f};
        return;
    }
    for (size_t i = 0; i < n; ++i) {
        if (!closedLoop && i + 1 == n) {
            wps[i].tangent = wps[i - 1].tangent;
            break;
        }
        const size_t nextIdx = (i + 1) % n;
        const Vec3 d = wps[nextIdx].pos - wps[i].pos;
        const float segLen = d.length();
        wps[i].tangent = (segLen > 1e-4f) ? (d / segLen) : Vec3{0.0f, 0.0f, -1.0f};
    }
}

uint16_t refineCourseSector(const std::vector<CourseSector>& sectors,
                            uint16_t sector,
                            const Vec3& pos) {
    const size_t n = sectors.size();
    if (n == 0) {
        return 0;
    }
    if (sector >= n) {
        sector = 0;
    }
    for (size_t step = 0; step < n; ++step) {
        const auto& node = sectors[sector];
        if ((pos - node.origin).dot(node.normal) >= 0.0f) {
            break;
        }
        if (node.prevIndex >= n || node.prevIndex == sector) {
            break;
        }
        sector = node.prevIndex;
    }
    for (size_t step = 0; step < n; ++step) {
        const auto& node = sectors[sector];
        if (node.nextIndex >= n || node.nextIndex == sector) {
            break;
        }
        const auto& next = sectors[node.nextIndex];
        if ((pos - next.origin).dot(next.normal) < 0.0f) {
            break;
        }
        sector = node.nextIndex;
    }
    return sector;
}

uint16_t findClosestCourseSector(const std::vector<CourseSector>& sectors,
                                 const Vec3& pos,
                                 const Vec3& tangent) {
    const size_t n = sectors.size();
    if (n == 0) {
        return 0;
    }

    size_t bestIdx = 0;
    float bestScore = 1e30f;
    for (size_t i = 0; i < n; ++i) {
        const auto& sec = sectors[i];
        const float dx = sec.center.x - pos.x;
        const float dz = sec.center.z - pos.z;
        const float d2 = dx * dx + dz * dz;
        // Prefer sectors aligned with the waypoint direction when tracks cross over/under.
        const float dirDot = tangent.dot(sec.normal);
        const float penalty = (dirDot < 0.0f) ? 400.0f : 0.0f;
        const float score = d2 + penalty;
        if (score < bestScore) {
            bestScore = score;
            bestIdx = i;
        }
    }
    return refineCourseSector(sectors, static_cast<uint16_t>(bestIdx), pos);
}

void alignCourseLinesToSectors(const std::vector<CourseSector>& sectors,
                               float lapLengthMeters,
                               std::vector<std::vector<RacingLineWaypoint>>& lines) {
    if (sectors.empty()) {
        return;
    }
    const size_t nSec = sectors.size();
    for (size_t li = 0; li < lines.size(); ++li) {
        auto& wps = lines[li];
        if (wps.empty()) {
            continue;
        }
        const bool isClosedLoop = (li < 3);

        // 1. Check overall polyline direction against matched TrackNode normals.
        float dotSum = 0.0f;
        for (const auto& wp : wps) {
            size_t bestIdx = 0;
            float bestD2 = 1e30f;
            for (size_t si = 0; si < nSec; ++si) {
                const float dx = sectors[si].center.x - wp.pos.x;
                const float dz = sectors[si].center.z - wp.pos.z;
                const float d2 = dx * dx + dz * dz;
                if (d2 < bestD2) {
                    bestD2 = d2;
                    bestIdx = si;
                }
            }
            dotSum += wp.tangent.dot(sectors[bestIdx].normal);
        }
        if (dotSum < 0.0f) {
            std::reverse(wps.begin(), wps.end());
            for (auto& wp : wps) {
                wp.curvature = -wp.curvature;
            }
            recomputeLineTangents(wps, isClosedLoop);
        }

        // 2. Track the active CourseSector sequentially along the polyline to stay on the
        //    correct deck across overpasses/underpasses, and compute true distanceMeters.
        uint16_t curSec = findClosestCourseSector(sectors, wps[0].pos, wps[0].tangent);
        for (size_t wi = 0; wi < wps.size(); ++wi) {
            auto& wp = wps[wi];
            if (wi > 0) {
                const uint16_t walked = refineCourseSector(sectors, curSec, wp.pos);
                const float dx = sectors[walked].center.x - wp.pos.x;
                const float dz = sectors[walked].center.z - wp.pos.z;
                if (dx * dx + dz * dz <= 90.0f * 90.0f) {
                    curSec = walked;
                } else {
                    curSec = findClosestCourseSector(sectors, wp.pos, wp.tangent);
                }
            }

            const auto& node = sectors[curSec];
            const uint16_t nextIdx = (node.nextIndex < nSec) ? node.nextIndex : 0;
            const auto& next = sectors[nextIdx];

            const float from = (wp.pos - node.origin).dot(node.normal) * node.scaleHere;
            const float to = (next.origin - wp.pos).dot(next.normal) * node.scaleNext;
            const float total = from + to;
            const float frac = (std::abs(total) > 1e-5f) ? std::clamp(from / total, 0.0f, 1.0f) : 0.0f;

            float span = next.distanceMeters - node.distanceMeters;
            if (lapLengthMeters > 1.0f) {
                if (span > lapLengthMeters) {
                    span -= lapLengthMeters;
                } else if (span < 0.0f) {
                    span += lapLengthMeters;
                }
            }
            float dist = node.distanceMeters + span * frac;
            if (lapLengthMeters > 1.0f) {
                while (dist >= lapLengthMeters) {
                    dist -= lapLengthMeters;
                }
                while (dist < 0.0f) {
                    dist += lapLengthMeters;
                }
            }
            wp.distanceMeters = dist;
        }

        // 3. Rotate closed racing lines so wp[0] starts immediately at/after distanceMeters == 0.
        if (isClosedLoop && wps.size() >= 2) {
            auto minIt = std::min_element(
                wps.begin(), wps.end(),
                [](const RacingLineWaypoint& a, const RacingLineWaypoint& b) {
                    return a.distanceMeters < b.distanceMeters;
                });
            std::rotate(wps.begin(), minIt, wps.end());
        }
    }
}

void sampleCourseLines(std::span<const uint8_t> data,
                       size_t tblOff,
                       float lapLengthMeters,
                       std::vector<std::vector<RacingLineWaypoint>>& outLines) {
    outLines.clear();
    if (tblOff + 40u > data.size()) {
        return;
    }

    // Lines 0..4 (0..2 racing, 3 pit-in/out, 4 pit-box)
    outLines.resize(5);
    for (size_t li = 0; li < 5; ++li) {
        const int32_t relOff = disc_internal::readS32Le(data.data() + tblOff + 8u + li * 4u);
        if (relOff <= 0) {
            continue;
        }
        const size_t lineOff = tblOff + static_cast<size_t>(relOff);
        if (lineOff + 4u > data.size()) {
            continue;
        }
        const int32_t segCount = disc_internal::readS32Le(data.data() + lineOff);
        if (segCount <= 1 || lineOff + 4u + static_cast<size_t>(segCount) * 40u > data.size()) {
            continue;
        }

        struct SegRaw {
            int32_t type;
            float x, z, y;
            float dist;
            float radius;
            int32_t angle;
        };
        std::vector<SegRaw> segs(static_cast<size_t>(segCount));
        for (int32_t si = 0; si < segCount; ++si) {
            const uint8_t* sp = data.data() + lineOff + 4u + static_cast<size_t>(si) * 40u;
            segs[static_cast<size_t>(si)] = SegRaw{
                disc_internal::readS32Le(sp + 0),
                static_cast<float>(disc_internal::readS32Le(sp + 4)) / kQ12Scale,
                static_cast<float>(disc_internal::readS32Le(sp + 8)) / kQ12Scale,
                static_cast<float>(disc_internal::readS32Le(sp + 12)) / kQ12Scale,
                static_cast<float>(disc_internal::readS32Le(sp + 20)) / kQ12Scale,
                static_cast<float>(disc_internal::readS32Le(sp + 24)) / kQ12Scale,
                disc_internal::readS32Le(sp + 36)
            };
        }

        auto& wps = outLines[li];
        const float kAngToRad = 2.0f * kPi / static_cast<float>(kGt1AngleTurn);
        for (int32_t si = 0; si < segCount; ++si) {
            const SegRaw& s0 = segs[static_cast<size_t>(si)];
            const SegRaw& s1 = segs[static_cast<size_t>((si + 1) % segCount)];
            if (si == segCount - 1 && li >= 3) {
                // Pit lines are open polylines.
                RacingLineWaypoint wp;
                wp.pos = {s0.x, s0.y, -s0.z};
                wp.distanceMeters = s0.dist;
                wps.push_back(wp);
                break;
            }

            if (s0.type == 0 || std::abs(s0.radius) < 0.5f) {
                const float dx = s1.x - s0.x;
                const float dz = s1.z - s0.z;
                const float len = std::sqrt(dx * dx + dz * dz);
                const int steps = std::clamp(static_cast<int>(len / 12.0f), 1, 24);
                for (int k = 0; k < steps; ++k) {
                    const float t = static_cast<float>(k) / static_cast<float>(steps);
                    RacingLineWaypoint wp;
                    wp.pos = {
                        s0.x + dx * t,
                        s0.y + (s1.y - s0.y) * t,
                        -(s0.z + dz * t)
                    };
                    wp.curvature = 0.0f;
                    wp.targetSpeedMps = 75.0f;
                    wps.push_back(wp);
                }
            } else {
                const float ang = static_cast<float>(s0.angle) * kAngToRad;
                const float cx = s0.x - std::cos(ang) * s0.radius;
                const float cz = s0.z - std::sin(ang) * s0.radius;
                float a0 = std::atan2(cx - s0.x, s0.z - cz);
                float a1 = std::atan2(cx - s1.x, s1.z - cz);
                float rAbs = std::abs(s0.radius);
                if (s0.radius > 0.0f) {
                    if (a1 < a0) a1 += 2.0f * kPi;
                } else {
                    if (a0 < a1) a0 += 2.0f * kPi;
                }
                float dAng = a1 - a0;
                if (std::abs(dAng) > kPi * 1.5f) {
                    dAng = (dAng > 0.0f) ? (dAng - 2.0f * kPi) : (dAng + 2.0f * kPi);
                }
                const float arcLen = std::abs(dAng) * rAbs;
                const int steps = std::clamp(static_cast<int>(arcLen / 10.0f), 2, 32);
                for (int k = 0; k < steps; ++k) {
                    const float t = static_cast<float>(k) / static_cast<float>(steps);
                    const float a = a0 + dAng * t;
                    const float px = cx - std::sin(a) * rAbs;
                    const float pz = cz + std::cos(a) * rAbs;
                    const float py = s0.y + (s1.y - s0.y) * t;
                    RacingLineWaypoint wp;
                    wp.pos = {px, py, -pz};
                    wp.curvature = (rAbs > 1.0f) ? (1.0f / s0.radius) : 0.0f;
                    const float vCorner = std::sqrt(std::max(100.0f, 1.25f * 9.81f * rAbs));
                    wp.targetSpeedMps = std::clamp(vCorner, 14.0f, 75.0f);
                    wps.push_back(wp);
                }
            }
        }

        // Compute smooth tangents and initial cumulative distance along sampled polyline.
        recomputeLineTangents(wps, li < 3);
        float accum = 0.0f;
        for (size_t i = 0; i < wps.size(); ++i) {
            wps[i].distanceMeters = accum;
            if (i + 1 < wps.size()) {
                accum += (wps[i + 1].pos - wps[i].pos).length();
            }
        }
        (void)lapLengthMeters;
    }
}

void loadCourseSkybox(const DiscReader& disc, uint8_t skyIndex, SkyboxData& outSky) {
    outSky = SkyboxData{};
    GtArcHeader bgArc;
    uint32_t bgBaseLba = 0;
    if (!disc.openArchive("BG.DAT", bgArc, bgBaseLba)) {
        return;
    }
    const uint32_t texEntry = static_cast<uint32_t>(skyIndex) * 2u;
    const uint32_t modEntry = texEntry + 1u;
    if (modEntry >= bgArc.count) {
        return;
    }

    std::vector<uint8_t> texBuf;
    std::vector<uint8_t> modBuf;
    if (!disc.readArchiveEntry(bgBaseLba, bgArc, modEntry, modBuf)) {
        return;
    }

    disc_internal::Ps1Vram vram;
    std::vector<std::string> texNames;
    if (disc.readArchiveEntry(bgBaseLba, bgArc, texEntry, texBuf) && texBuf.size() >= 4u) {
        const uint32_t tCount = disc_internal::readU32Le(texBuf.data());
        if (4u + static_cast<size_t>(tCount) * 20u <= texBuf.size()) {
            texNames.resize(tCount);
            for (uint32_t i = 0; i < tCount; ++i) {
                const uint8_t* ep = texBuf.data() + 4u + static_cast<size_t>(i) * 20u;
                texNames[i] = disc_internal::readFixedAscii(ep, 16);
                const uint32_t toff = disc_internal::readU32Le(ep + 16);
                if (toff < texBuf.size()) {
                    vram.uploadTim(std::span<const uint8_t>(texBuf).subspan(toff));
                }
            }
        }
    }

    if (modBuf.size() < 56u || std::memcmp(modBuf.data(), "@(#)GT-SKY\0\0", 12) != 0) {
        return;
    }
    const uint32_t fill0 = disc_internal::readU32Le(modBuf.data() + 16);
    const uint32_t fill1 = disc_internal::readU32Le(modBuf.data() + 20);
    outSky.skyColor = {
        static_cast<uint8_t>(fill0 & 0xFFu),
        static_cast<uint8_t>((fill0 >> 8) & 0xFFu),
        static_cast<uint8_t>((fill0 >> 16) & 0xFFu),
        255
    };
    outSky.groundColor = {
        static_cast<uint8_t>(fill1 & 0xFFu),
        static_cast<uint8_t>((fill1 >> 8) & 0xFFu),
        static_cast<uint8_t>((fill1 >> 16) & 0xFFu),
        255
    };

    const uint32_t numVerts = disc_internal::readU32Le(modBuf.data() + 36);
    std::array<uint16_t, 8> counts{};
    for (int i = 0; i < 8; ++i) {
        counts[static_cast<size_t>(i)] =
            disc_internal::readU16Le(modBuf.data() + 40 + static_cast<size_t>(i) * 2u);
    }

    const size_t vertsOff = 56u;
    const size_t list0Off = vertsOff + static_cast<size_t>(numVerts) * 8u;
    if (list0Off > modBuf.size()) {
        return;
    }

    // Scale sky dome vertices (~4096 unit radius -> 1200m dome).
    constexpr float kSkyDomeScale = 1200.0f / 4096.0f;
    std::vector<Vec3> verts(numVerts);
    for (uint32_t vi = 0; vi < numVerts; ++vi) {
        const uint8_t* vp = modBuf.data() + vertsOff + static_cast<size_t>(vi) * 8u;
        const float vx = static_cast<float>(disc_internal::readS16Le(vp + 0)) * kSkyDomeScale;
        const float vy = static_cast<float>(disc_internal::readS16Le(vp + 2)) * kSkyDomeScale;
        const float vz = static_cast<float>(disc_internal::readS16Le(vp + 4)) * kSkyDomeScale;
        verts[vi] = {vx, vy, -vz};
    }

    static constexpr std::array<uint32_t, 8> kSkyStrides = {
        28, 32, 36, 44, 40, 48, 48, 60
    };
    size_t listSize = 0;
    for (int g = 0; g < 8; ++g) {
        listSize += static_cast<size_t>(counts[static_cast<size_t>(g)]) * kSkyStrides[static_cast<size_t>(g)];
    }

    // Locate texture name list after lists[0] and lists[1].
    const size_t skyTexListOff = list0Off + listSize * 2u;
    std::vector<int> skyTexSlots;
    if (skyTexListOff + 4u <= modBuf.size()) {
        const uint32_t cnt = disc_internal::readU32Le(modBuf.data() + skyTexListOff);
        size_t np = skyTexListOff + 4u;
        for (uint32_t i = 0; i < cnt && np + 16u <= modBuf.size(); ++i) {
            const std::string tname = disc_internal::readFixedAscii(modBuf.data() + np, 16);
            np += 16u;
            int foundIdx = -1;
            for (size_t ti = 0; ti < texNames.size(); ++ti) {
                if (texNames[ti] == tname) {
                    foundIdx = static_cast<int>(ti);
                    break;
                }
            }
            skyTexSlots.push_back(foundIdx);
        }
    }

    // Build sky textures from the referenced TIMs in texBuf.
    std::unordered_map<int, int> timToOutTex;
    auto getSkyTexIdx = [&](int slotIdx) -> int {
        if (slotIdx < 0 || static_cast<size_t>(slotIdx) >= skyTexSlots.size()) {
            return -1;
        }
        const int timIdx = skyTexSlots[static_cast<size_t>(slotIdx)];
        if (timIdx < 0) {
            return -1;
        }
        auto it = timToOutTex.find(timIdx);
        if (it != timToOutTex.end()) {
            return it->second;
        }
        const uint32_t toff = disc_internal::readU32Le(texBuf.data() + 4u + static_cast<size_t>(timIdx) * 20u + 16u);
        RgbaTexture tex;
        if (toff < texBuf.size() && decodeTimToRgba(std::span<const uint8_t>(texBuf).subspan(toff), tex, 0)) {
            const int outIdx = static_cast<int>(outSky.textures.size());
            outSky.textures.push_back(std::move(tex));
            timToOutTex.emplace(timIdx, outIdx);
            return outIdx;
        }
        return -1;
    };

    std::unordered_map<int, SubMesh> skyBuckets;
    auto getSkyBucket = [&](int texIdx) -> SubMesh& {
        auto it = skyBuckets.find(texIdx);
        if (it == skyBuckets.end()) {
            SubMesh sm;
            sm.textureIndex = texIdx;
            it = skyBuckets.emplace(texIdx, std::move(sm)).first;
        }
        return it->second;
    };

    size_t p = list0Off;
    for (int g = 0; g < 8; ++g) {
        const uint16_t cnt = counts[static_cast<size_t>(g)];
        const uint32_t stride = kSkyStrides[static_cast<size_t>(g)];
        if (p + static_cast<size_t>(cnt) * stride > modBuf.size()) {
            break;
        }
        const bool isQuad = (g & 1) != 0;
        const bool isGouraud = (g == 2 || g == 3 || g == 6 || g == 7);
        const bool isTex = (g >= 4);
        for (uint16_t i = 0; i < cnt; ++i) {
            const uint8_t* rec = modBuf.data() + p + static_cast<size_t>(i) * stride;
            const uint32_t w0 = disc_internal::readU32Le(rec + 0);
            const uint32_t w1 = disc_internal::readU32Le(rec + 4);
            const uint32_t v0 = w0 & 0xFFFu;
            const uint32_t v1 = (w0 >> 12) & 0xFFFu;
            const uint32_t v2 = w1 & 0xFFFu;
            const uint32_t v3 = (w1 >> 12) & 0xFFFu;
            if (v0 >= verts.size() || v1 >= verts.size() || v2 >= verts.size() ||
                (isQuad && v3 >= verts.size())) {
                continue;
            }
            const ColorRgba8 c0 = decodeCourseRgb(disc_internal::readU32Le(rec + 12), isTex);
            ColorRgba8 c1 = c0;
            ColorRgba8 c2 = c0;
            ColorRgba8 c3 = c0;
            if (isGouraud) {
                if (!isTex) {
                    c1 = decodeCourseRgb(disc_internal::readU32Le(rec + 20), false);
                    c2 = decodeCourseRgb(disc_internal::readU32Le(rec + 28), false);
                    if (isQuad) {
                        c3 = decodeCourseRgb(disc_internal::readU32Le(rec + 36), false);
                    }
                } else {
                    c1 = decodeCourseRgb(disc_internal::readU32Le(rec + 24), true);
                    c2 = decodeCourseRgb(disc_internal::readU32Le(rec + 36), true);
                    if (isQuad) {
                        c3 = decodeCourseRgb(disc_internal::readU32Le(rec + 48), true);
                    }
                }
            }

            int texIdx = -1;
            Vec2 uv0{}, uv1{}, uv2{}, uv3{};
            if (isTex) {
                // SkyFT/SkyGT packet starts at +8: rgb0(+12), xy0(+16), u0/v0/slot(+20..23).
                const uint16_t slot = disc_internal::readU16Le(rec + 22);
                texIdx = getSkyTexIdx(slot);
                const float invW = (texIdx >= 0) ? (1.0f / static_cast<float>(outSky.textures[static_cast<size_t>(texIdx)].width)) : (1.0f / 256.0f);
                const float invH = (texIdx >= 0) ? (1.0f / static_cast<float>(outSky.textures[static_cast<size_t>(texIdx)].height)) : (1.0f / 256.0f);
                uv0 = {(rec[20] + 0.5f) * invW, (rec[21] + 0.5f) * invH};
                if (g <= 5) {
                    uv1 = {(rec[28] + 0.5f) * invW, (rec[29] + 0.5f) * invH};
                    uv2 = {(rec[36] + 0.5f) * invW, (rec[37] + 0.5f) * invH};
                    if (isQuad) {
                        uv3 = {(rec[44] + 0.5f) * invW, (rec[45] + 0.5f) * invH};
                    }
                } else {
                    uv1 = {(rec[32] + 0.5f) * invW, (rec[33] + 0.5f) * invH};
                    uv2 = {(rec[44] + 0.5f) * invW, (rec[45] + 0.5f) * invH};
                    if (isQuad) {
                        uv3 = {(rec[56] + 0.5f) * invW, (rec[57] + 0.5f) * invH};
                    }
                }
            }

            SubMesh& sm = getSkyBucket(texIdx);
            const Vec3 p0 = verts[v0], p1 = verts[v1], p2 = verts[v2];
            Vec3 n = (p1 - p0).cross(p2 - p0).normalized();
            if (n.lengthSq() < 1e-6f) {
                n = {0.0f, 1.0f, 0.0f};
            }
            const uint32_t base = static_cast<uint32_t>(sm.vertices.size());
            sm.vertices.push_back(Vertex{p0, n, uv0, c0, 0.0f});
            sm.vertices.push_back(Vertex{p1, n, uv1, c1, 0.0f});
            sm.vertices.push_back(Vertex{p2, n, uv2, c2, 0.0f});
            sm.indices.push_back(base + 0);
            sm.indices.push_back(base + 1);
            sm.indices.push_back(base + 2);
            sm.indices.push_back(base + 0);
            sm.indices.push_back(base + 2);
            sm.indices.push_back(base + 1);
            if (isQuad) {
                // PS1 GP0 sky quads (v0, v1, v2, v3) are (TL, TR, BL, BR):
                // emit second triangle (v1, v3, v2) to avoid bowtie diagonals.
                const Vec3 p3 = verts[v3];
                Vec3 n3 = (p3 - p1).cross(p2 - p1).normalized();
                if (n3.lengthSq() < 1e-6f) {
                    n3 = n;
                }
                const uint32_t b3 = static_cast<uint32_t>(sm.vertices.size());
                sm.vertices.push_back(Vertex{p3, n3, uv3, c3, 0.0f});
                sm.indices.push_back(base + 1);
                sm.indices.push_back(b3);
                sm.indices.push_back(base + 2);
                sm.indices.push_back(base + 1);
                sm.indices.push_back(base + 2);
                sm.indices.push_back(b3);
            }
        }
        p += static_cast<size_t>(cnt) * stride;
    }

    // Emit untextured sky gradient dome (texIdx < 0) before textured horizon/cloud strips.
    std::vector<int> bucketKeys;
    bucketKeys.reserve(skyBuckets.size());
    for (const auto& [tid, sm] : skyBuckets) {
        if (!sm.indices.empty()) {
            bucketKeys.push_back(tid);
        }
    }
    std::sort(bucketKeys.begin(), bucketKeys.end());
    for (int tid : bucketKeys) {
        outSky.domeSubmeshes.push_back(std::move(skyBuckets[tid]));
    }
}

}  // namespace

bool CourseLoader::enumerateCourses(const DiscReader& disc,
                                    std::vector<CourseSummary>& outCourses) const {
    outCourses.clear();
    if (!disc.isOpen()) {
        return false;
    }

    disc_internal::SystemDat sys;
    const bool hasSys = disc_internal::loadSystemDat(disc, sys);

    GtArcHeader arc;
    uint32_t baseLba = 0;
    if (!disc.openArchive("COURSE.DAT", arc, baseLba)) {
        return false;
    }

    const size_t courseCount = hasSys ? sys.courses.size() : (arc.count / 2u);
    outCourses.resize(courseCount);

    for (size_t i = 0; i < courseCount; ++i) {
        auto& sum = outCourses[i];
        sum.id = static_cast<uint16_t>(i);
        sum.name = (i < sys.courses.size()) ? sys.courses[i].name : ("Course " + std::to_string(i));

        const uint32_t dataIdx = static_cast<uint32_t>(i) * 2u + 1u;
        if (dataIdx < arc.count && arc.entries[dataIdx].size > 0) {
            const auto& e = arc.entries[dataIdx];
            // Decompress only the header prefix to read TrackNodes length and counts quickly.
            std::vector<uint8_t> comp;
            std::vector<uint8_t> prefix;
            const uint32_t peekBytes = std::min<uint32_t>(e.size, 16384u);
            if (arc.isCompressed()) {
                const uint32_t readLen = (e.compSize > 0) ? std::min<uint32_t>(e.compSize, 16384u) : peekBytes;
                if (disc.readBytesAtLba(baseLba, e.offset, readLen, comp)) {
                    decompressLz77Stream(comp, peekBytes, prefix);
                }
            } else {
                disc.readBytesAtLba(baseLba + e.offset / kUserSectorBytes,
                                    e.offset % kUserSectorBytes, peekBytes, prefix);
            }

            if (prefix.size() >= 404u) {
                size_t p = 404u;
                bool ok = true;
                for (int listIdx = 0; listIdx < 33; ++listIdx) {
                    if (p + 4u > prefix.size()) {
                        ok = false;
                        break;
                    }
                    const int32_t cnt = disc_internal::readS32Le(prefix.data() + p);
                    if (cnt < 0) {
                        ok = false;
                        break;
                    }
                    p += 4u + static_cast<size_t>(cnt) * 28u;
                }
                if (!ok && e.size > peekBytes) {
                    disc.readArchiveEntry(baseLba, arc, dataIdx, prefix);
                    p = 404u;
                    ok = (prefix.size() >= 404u);
                    for (int listIdx = 0; listIdx < 33 && ok; ++listIdx) {
                        if (p + 4u > prefix.size()) { ok = false; break; }
                        const int32_t cnt = disc_internal::readS32Le(prefix.data() + p);
                        if (cnt < 0) { ok = false; break; }
                        p += 4u + static_cast<size_t>(cnt) * 28u;
                    }
                }
                if (ok && p + 12u <= prefix.size()) {
                    const int32_t lenQ16 = disc_internal::readS32Le(prefix.data() + p);
                    const uint16_t cnt = disc_internal::readU16Le(prefix.data() + p + 4u);
                    sum.lengthMeters = static_cast<float>(std::max(0, lenQ16)) / kQ16Scale;
                    sum.sectorCount = cnt;
                    sum.blockCount = cnt;
                }
            }
        }
    }
    return !outCourses.empty();
}

bool CourseLoader::loadCourse(const DiscReader& disc,
                              uint16_t courseId,
                              CourseModel& outCourse) const {
    outCourse = CourseModel{};
    if (!disc.isOpen()) {
        return false;
    }

    disc_internal::SystemDat sys;
    const bool hasSys = disc_internal::loadSystemDat(disc, sys);

    GtArcHeader arc;
    uint32_t baseLba = 0;
    if (!disc.openArchive("COURSE.DAT", arc, baseLba)) {
        return false;
    }

    const uint32_t texEntryIdx = static_cast<uint32_t>(courseId) * 2u;
    const uint32_t dataEntryIdx = texEntryIdx + 1u;
    if (dataEntryIdx >= arc.count) {
        return false;
    }

    std::vector<uint8_t> texPack;
    std::vector<uint8_t> courseData;
    if (!disc.readArchiveEntry(baseLba, arc, texEntryIdx, texPack) ||
        !disc.readArchiveEntry(baseLba, arc, dataEntryIdx, courseData)) {
        return false;
    }
    if (courseData.size() < 404u) {
        return false;
    }

    // 1. Upload all course TIMs into virtual 1024x512 PS1 VRAM.
    disc_internal::Ps1Vram vram;
    if (texPack.size() >= 4u) {
        const uint32_t timCount = disc_internal::readU32Le(texPack.data());
        if (4u + static_cast<size_t>(timCount) * 20u <= texPack.size()) {
            for (uint32_t i = 0; i < timCount; ++i) {
                const uint32_t off = disc_internal::readU32Le(
                    texPack.data() + 4u + static_cast<size_t>(i) * 20u + 16u);
                if (off < texPack.size()) {
                    vram.uploadTim(std::span<const uint8_t>(texPack).subspan(off));
                }
            }
        }
    }
    CourseTexCache texCache(vram, outCourse.textures);

    // 2. Parse CourseData header: gap points, starting grid, and 33 SceneObject lists.
    const int32_t gapCount = std::clamp(disc_internal::readS32Le(courseData.data() + 0x1C), 0, 8);
    for (int i = 0; i < gapCount; ++i) {
        const int32_t gp = disc_internal::readS32Le(courseData.data() + 0x20 + static_cast<size_t>(i) * 4u);
        outCourse.gapDistancesMeters.push_back(static_cast<float>(gp) / kQ16Scale);
    }

    const int16_t gridAngle = disc_internal::readS16Le(courseData.data() + 0x4C);
    const float gridYawOpenXr =
        -static_cast<float>(gridAngle) * (2.0f * kPi / static_cast<float>(kGt1AngleTurn));
    const Quat gridOrient = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, gridYawOpenXr);

    uint8_t validGridCount = 0;
    for (size_t slot = 0; slot < 16; ++slot) {
        const uint8_t* gp = courseData.data() + 0x50 + slot * 12u;
        const int32_t gx = disc_internal::readS32Le(gp + 0);
        const int32_t gy = disc_internal::readS32Le(gp + 4);
        const int32_t gz = disc_internal::readS32Le(gp + 8);
        outCourse.gridPoses[slot] = Pose{
            gridOrient,
            gt1RenderQ16ToOpenXR(gx, gy, gz)
        };
        if (gx != 0 || gy != 0 || gz != 0) {
            validGridCount = static_cast<uint8_t>(slot + 1);
        }
    }
    outCourse.gridCount = std::max<uint8_t>(6, validGridCount);

    struct SceneObjRaw {
        int16_t rx, ry, rz;
        int16_t model;
        std::array<int16_t, 3> scale;
        int16_t size;
        int32_t x, y, z;
    };
    std::vector<SceneObjRaw> sceneObjects;
    size_t p = 404u;
    for (int listIdx = 0; listIdx < 33; ++listIdx) {
        if (p + 4u > courseData.size()) {
            return false;
        }
        const int32_t cnt = disc_internal::readS32Le(courseData.data() + p);
        p += 4u;
        if (cnt < 0 || p + static_cast<size_t>(cnt) * 28u > courseData.size()) {
            return false;
        }
        for (int32_t j = 0; j < cnt; ++j) {
            const uint8_t* op = courseData.data() + p + static_cast<size_t>(j) * 28u;
            SceneObjRaw o{};
            o.rx = disc_internal::readS16Le(op + 0);
            o.ry = disc_internal::readS16Le(op + 2);
            o.rz = disc_internal::readS16Le(op + 4);
            o.model = disc_internal::readS16Le(op + 6);
            o.scale[0] = disc_internal::readS16Le(op + 8);
            o.scale[1] = disc_internal::readS16Le(op + 10);
            o.scale[2] = disc_internal::readS16Le(op + 12);
            o.size = disc_internal::readS16Le(op + 14);
            o.x = disc_internal::readS32Le(op + 16);
            o.y = disc_internal::readS32Le(op + 20);
            o.z = disc_internal::readS32Le(op + 24);
            sceneObjects.push_back(o);
        }
        p += static_cast<size_t>(cnt) * 28u;
    }

    // 3. Parse TrackNodes & CourseBlocks.
    if (p + 12u > courseData.size()) {
        return false;
    }
    const int32_t trackLenQ16 = disc_internal::readS32Le(courseData.data() + p + 0);
    const uint16_t blockCount = disc_internal::readU16Le(courseData.data() + p + 4);
    const uint16_t texEntryCount = disc_internal::readU16Le(courseData.data() + p + 6);
    outCourse.lapLengthMeters = static_cast<float>(std::max(0, trackLenQ16)) / kQ16Scale;

    size_t bp = p + 12u + static_cast<size_t>(blockCount) * 4u;
    if (bp > courseData.size()) {
        return false;
    }

    struct RawBlockRecord {
        int32_t bx0, by0, bz0;
        BlockMeshSlice mesh0;
        BlockMeshSlice mesh1;
        size_t wallEdgesOff = 0;
        uint32_t wallEdgeCount = 0;
        std::vector<uint32_t> surfaceGridEntries;
        std::vector<uint16_t> visIndices;
    };
    std::vector<RawBlockRecord> rawBlocks(blockCount);
    outCourse.sectors.resize(blockCount);
    outCourse.blocks.resize(blockCount);

    for (uint16_t bi = 0; bi < blockCount; ++bi) {
        if (bp + 164u > courseData.size()) {
            return false;
        }
        const uint8_t* np = courseData.data() + bp;
        auto& sec = outCourse.sectors[bi];
        sec.index = bi;
        sec.prevIndex = disc_internal::readU16Le(np + 0);
        sec.nextIndex = disc_internal::readU16Le(np + 2);
        const int32_t flags = disc_internal::readS32Le(np + 12);
        const int32_t distQ16 = disc_internal::readS32Le(np + 16);
        const int16_t scaleNext = disc_internal::readS16Le(np + 20);
        const int16_t scaleHere = disc_internal::readS16Le(np + 22);
        const int32_t ox = disc_internal::readS32Le(np + 24);
        const int32_t oy = disc_internal::readS32Le(np + 28);
        const int32_t oz = disc_internal::readS32Le(np + 32);
        const int16_t nx = disc_internal::readS16Le(np + 36);
        const int16_t ny = disc_internal::readS16Le(np + 38);
        const int16_t nz = disc_internal::readS16Le(np + 40);
        const int32_t cx = disc_internal::readS32Le(np + 48);
        const int32_t cy = disc_internal::readS32Le(np + 52);
        const int32_t cz = disc_internal::readS32Le(np + 56);

        sec.origin = gt1RenderQ16ToOpenXR(ox, oy, oz);
        sec.normal = Vec3{
            static_cast<float>(nx),
            static_cast<float>(ny),
            -static_cast<float>(nz)
        }.normalized();
        sec.center = gt1RenderQ16ToOpenXR(cx, cy, cz);
        sec.distanceMeters = static_cast<float>(distQ16) / kQ16Scale;
        sec.scaleHere = static_cast<float>(scaleHere) / kQ12Scale;
        sec.scaleNext = static_cast<float>(scaleNext) / kQ12Scale;
        sec.isPitCorridor = (flags & 0x04) != 0;

        auto& rb = rawBlocks[bi];
        rb.bx0 = cx & ~0xFFFFF;
        rb.by0 = cy & ~0xFFFFF;
        rb.bz0 = cz & ~0xFFFFF;

        if (!parseBlockMeshSlice(courseData, bp + 164u, rb.mesh0) ||
            !parseBlockMeshSlice(courseData, rb.mesh0.endOff, rb.mesh1)) {
            return false;
        }

        size_t q = rb.mesh1.endOff;
        if (q + 4u > courseData.size()) {
            return false;
        }
        const int32_t weCount = disc_internal::readS32Le(courseData.data() + q);
        if (weCount < 0 || q + 4u + static_cast<size_t>(weCount) * 8u > courseData.size()) {
            return false;
        }
        rb.wallEdgesOff = q + 4u;
        rb.wallEdgeCount = static_cast<uint32_t>(weCount);
        q += 4u + static_cast<size_t>(weCount) * 8u;

        // surface_grid: 8-byte header + 16*u16 counts + 64-byte ptrs + sum(counts)*4
        if (q + 104u > courseData.size()) {
            return false;
        }
        uint32_t sgTotal = 0;
        for (int cell = 0; cell < 16; ++cell) {
            sgTotal += disc_internal::readU16Le(courseData.data() + q + 8u + static_cast<size_t>(cell) * 2u);
        }
        const size_t sgDataOff = q + 104u;
        if (sgDataOff + static_cast<size_t>(sgTotal) * 4u > courseData.size()) {
            return false;
        }
        rb.surfaceGridEntries.resize(sgTotal);
        for (uint32_t si = 0; si < sgTotal; ++si) {
            rb.surfaceGridEntries[si] = disc_internal::readU32Le(
                courseData.data() + sgDataOff + static_cast<size_t>(si) * 4u);
        }
        q = sgDataOff + static_cast<size_t>(sgTotal) * 4u;

        // vis_list
        if (q + 2u > courseData.size()) {
            return false;
        }
        const uint16_t visCount = disc_internal::readU16Le(courseData.data() + q);
        const size_t visBytes = ((static_cast<size_t>(visCount) | 1u) << 1u) + 2u;
        if (q + visBytes > courseData.size()) {
            return false;
        }
        rb.visIndices.reserve(visCount);
        for (uint16_t vi = 0; vi < visCount; ++vi) {
            const uint16_t entry = disc_internal::readU16Le(
                courseData.data() + q + 2u + static_cast<size_t>(vi) * 2u);
            const uint16_t targetIdx = entry & 0x3FFFu;
            if (targetIdx < blockCount) {
                rb.visIndices.push_back(targetIdx);
            }
        }
        bp = q + visBytes;
    }

    // 4. Parse TexEntry table (texEntryCount * 32 bytes) following blocks.
    const size_t texTableOff = bp;
    if (texTableOff + static_cast<size_t>(texEntryCount) * 32u > courseData.size()) {
        return false;
    }
    struct CourseTexEntry {
        int textureIndex = -1;
        std::array<Vec2, 4> uvs{};
    };
    std::vector<CourseTexEntry> texEntries(texEntryCount);
    for (uint16_t ti = 0; ti < texEntryCount; ++ti) {
        const uint8_t* ep = courseData.data() + texTableOff + static_cast<size_t>(ti) * 32u;
        const uint32_t hi0 = disc_internal::readU32Le(ep + 4);
        const uint32_t hi1 = disc_internal::readU32Le(ep + 8);
        const uint32_t hi2 = disc_internal::readU32Le(ep + 12);
        const uint16_t clut = static_cast<uint16_t>(hi0 >> 16);
        const uint16_t tpage = static_cast<uint16_t>(hi1 >> 16);

        auto& te = texEntries[ti];
        te.textureIndex = texCache.getOrDecode(tpage, clut);
        te.uvs[0] = {(static_cast<float>(hi0 & 0xFFu) + 0.5f) / 256.0f,
                     (static_cast<float>((hi0 >> 8) & 0xFFu) + 0.5f) / 256.0f};
        te.uvs[1] = {(static_cast<float>(hi1 & 0xFFu) + 0.5f) / 256.0f,
                     (static_cast<float>((hi1 >> 8) & 0xFFu) + 0.5f) / 256.0f};
        te.uvs[2] = {(static_cast<float>(hi2 & 0xFFu) + 0.5f) / 256.0f,
                     (static_cast<float>((hi2 >> 8) & 0xFFu) + 0.5f) / 256.0f};
        te.uvs[3] = {(static_cast<float>((hi2 >> 16) & 0xFFu) + 0.5f) / 256.0f,
                     (static_cast<float>((hi2 >> 24) & 0xFFu) + 0.5f) / 256.0f};
    }

    bp = texTableOff + static_cast<size_t>(texEntryCount) * 32u;
    if (bp + 4u > courseData.size()) {
        return false;
    }
    const int32_t tailK = disc_internal::readS32Le(courseData.data() + bp);
    if (tailK < 0 || bp + 4u + static_cast<size_t>(tailK) * 16u > courseData.size()) {
        return false;
    }
    bp += 4u + static_cast<size_t>(tailK) * 16u;

    // 5. Decode each block's geometry, surface collision tris, walls, and light flares.
    for (uint16_t bi = 0; bi < blockCount; ++bi) {
        const auto& rb = rawBlocks[bi];
        auto& blk = outCourse.blocks[bi];
        blk.visibleBlockIndices = rb.visIndices;

        std::vector<Vec3> verts(rb.mesh0.vertCount);
        for (uint32_t vi = 0; vi < rb.mesh0.vertCount; ++vi) {
            const uint8_t* vp = courseData.data() + rb.mesh0.vertsOff + static_cast<size_t>(vi) * 8u;
            const int32_t gx = rb.bx0 + (static_cast<int32_t>(disc_internal::readS16Le(vp + 0)) << 8);
            const int32_t gz = rb.bz0 + (static_cast<int32_t>(disc_internal::readS16Le(vp + 2)) << 8);
            const int32_t gy = rb.by0 + (static_cast<int32_t>(disc_internal::readS16Le(vp + 4)) << 8);
            const Vec3 op = gt1RenderQ16ToOpenXR(gx, gy, gz);
            verts[vi] = op;
            blk.bounds.expand(op);
        }

        // Wall collision segments from mesh0 vertices + wall_edges.
        for (uint32_t wi = 0; wi < rb.wallEdgeCount; ++wi) {
            const uint8_t* wp = courseData.data() + rb.wallEdgesOff + static_cast<size_t>(wi) * 8u;
            const uint32_t vWord = disc_internal::readU32Le(wp + 0);
            const uint16_t i0 = static_cast<uint16_t>(vWord & 0xFFFFu);
            const uint16_t i1 = static_cast<uint16_t>(vWord >> 16);
            if (i0 < verts.size() && i1 < verts.size()) {
                const int16_t dx = disc_internal::readS16Le(wp + 4);
                const int16_t dz = disc_internal::readS16Le(wp + 6);
                const Vec2 nrm = Vec2{static_cast<float>(dx), -static_cast<float>(dz)};
                const float nLen = nrm.length();
                CourseWallSegment seg;
                seg.a = {verts[i0].x, verts[i0].z};
                seg.b = {verts[i1].x, verts[i1].z};
                seg.normal = (nLen > 1e-4f) ? (nrm * (1.0f / nLen)) : Vec2{0.0f, 1.0f};
                seg.sectorIndex = bi;
                seg.isPitWall = outCourse.sectors[bi].isPitCorridor;
                outCourse.walls.push_back(seg);
            }
        }

        // Surface collision triangles referenced by surface_grid (deduplicated per block).
        std::unordered_set<uint32_t> seenSurfacePolys;
        for (uint32_t entry : rb.surfaceGridEntries) {
            if (!seenSurfacePolys.insert(entry).second) {
                continue;
            }
            const uint32_t grp = (entry >> 16) & 7u;
            const uint32_t polyIdx = entry & 0xFFFFu;
            if (polyIdx >= rb.mesh0.groupCounts[grp]) {
                continue;
            }
            const uint8_t* rp = courseData.data() + rb.mesh0.groupOffs[grp] +
                                static_cast<size_t>(polyIdx) * kCourseBlockPolyStrides[grp];
            const uint32_t w0 = disc_internal::readU32Le(rp + 0);
            const uint32_t w1 = disc_internal::readU32Le(rp + 4);
            const bool isQuad = (grp & 1u) != 0u;
            const uint32_t i0 = w0 & 0x1FFu;
            const uint32_t i1 = (w0 >> 9) & 0x1FFu;
            const uint32_t i2 = (w0 >> 18) & 0x1FFu;
            const uint32_t i3 = w1 & 0x1FFu;
            if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size() ||
                (isQuad && i3 >= verts.size())) {
                continue;
            }

            const uint8_t surfRaw = static_cast<uint8_t>((w1 >> 28) & 0x07u);
            const uint8_t detailRaw = static_cast<uint8_t>((w1 >> 23) & 0x03u);
            const bool isPit = (((w1 >> 25) & 0x03u) & 0x02u) != 0u;

            auto emitColTri = [&](const Vec3& a, const Vec3& b, const Vec3& c) {
                const Vec3 n = (b - a).cross(c - a).normalized();
                if (n.lengthSq() < 1e-6f) {
                    return;
                }
                CourseSurfaceTri tri;
                tri.v0 = a;
                tri.v1 = b;
                tri.v2 = c;
                tri.normal = n;
                tri.surface = static_cast<SurfaceType>(surfRaw);
                tri.surfaceDetail = detailRaw;
                tri.isPitLane = isPit;
                tri.sectorIndex = bi;
                outCourse.collisionTris.push_back(tri);
            };
            emitColTri(verts[i0], verts[i1], verts[i2]);
            if (isQuad) {
                emitColTri(verts[i0], verts[i2], verts[i3]);
            }
        }

        // Visual render submeshes for block bi (bucketed by textureIndex & semiTransparent).
        struct BlockKey {
            int texIdx;
            bool semiTrans;
            bool operator==(const BlockKey& o) const = default;
        };
        struct BlockKeyHash {
            size_t operator()(const BlockKey& k) const {
                return (static_cast<size_t>(k.texIdx + 1) << 1) | static_cast<size_t>(k.semiTrans);
            }
        };
        std::unordered_map<BlockKey, SubMesh, BlockKeyHash> buckets;
        auto getBucket = [&](int texIdx, bool semiTrans) -> SubMesh& {
            BlockKey k{texIdx, semiTrans};
            auto it = buckets.find(k);
            if (it == buckets.end()) {
                SubMesh sm;
                sm.textureIndex = texIdx;
                sm.semiTransparent = semiTrans;
                it = buckets.emplace(k, std::move(sm)).first;
            }
            return it->second;
        };

        for (int g = 0; g < 8; ++g) {
            const uint16_t cnt = rb.mesh0.groupCounts[static_cast<size_t>(g)];
            const uint32_t stride = kCourseBlockPolyStrides[static_cast<size_t>(g)];
            const bool isQuad = (g & 1) != 0;
            const bool isGouraud = (g == 2 || g == 3 || g == 6 || g == 7);
            const bool isTextured = (g >= 4);

            for (uint16_t pi = 0; pi < cnt; ++pi) {
                const uint8_t* rp = courseData.data() + rb.mesh0.groupOffs[static_cast<size_t>(g)] +
                                    static_cast<size_t>(pi) * stride;
                const uint32_t w0 = disc_internal::readU32Le(rp + 0);
                const uint32_t w1 = disc_internal::readU32Le(rp + 4);
                const uint32_t rgb0 = disc_internal::readU32Le(rp + 8);

                const uint32_t i0 = w0 & 0x1FFu;
                const uint32_t i1 = (w0 >> 9) & 0x1FFu;
                const uint32_t i2 = (w0 >> 18) & 0x1FFu;
                const uint32_t i3 = w1 & 0x1FFu;
                if (i0 >= verts.size() || i1 >= verts.size() || i2 >= verts.size() ||
                    (isQuad && i3 >= verts.size())) {
                    continue;
                }

                const bool twoSided = (w0 & 0x80000000u) == 0u;
                const bool semiTrans = (rgb0 & 0x02000000u) != 0u;

                int texIdx = -1;
                std::array<Vec2, 4> uvs{};
                if (isTextured) {
                    const uint32_t teIdx = (w1 >> 9) & 0x3FFFu;
                    if (teIdx < texEntries.size()) {
                        texIdx = texEntries[teIdx].textureIndex;
                        uvs = texEntries[teIdx].uvs;
                    }
                }

                ColorRgba8 c0 = decodeCourseRgb(rgb0, isTextured);
                ColorRgba8 c1 = c0, c2 = c0, c3 = c0;
                if (isGouraud) {
                    c1 = decodeCourseRgb(disc_internal::readU32Le(rp + 12), isTextured);
                    c2 = decodeCourseRgb(disc_internal::readU32Le(rp + 16), isTextured);
                    if (isQuad) {
                        c3 = decodeCourseRgb(disc_internal::readU32Le(rp + 20), isTextured);
                    }
                }

                SubMesh& sm = getBucket(texIdx, semiTrans);
                const Vec3& p0 = verts[i0];
                const Vec3& p1 = verts[i1];
                const Vec3& p2 = verts[i2];
                Vec3 n = (p1 - p0).cross(p2 - p0).normalized();
                if (n.lengthSq() < 1e-6f) {
                    n = {0.0f, 1.0f, 0.0f};
                }

                const uint32_t base = static_cast<uint32_t>(sm.vertices.size());
                sm.vertices.push_back(Vertex{p0, n, uvs[0], c0, 0.0f});
                sm.vertices.push_back(Vertex{p1, n, uvs[1], c1, 0.0f});
                sm.vertices.push_back(Vertex{p2, n, uvs[2], c2, 0.0f});
                sm.indices.push_back(base + 0);
                sm.indices.push_back(base + 1);
                sm.indices.push_back(base + 2);
                if (twoSided) {
                    sm.indices.push_back(base + 0);
                    sm.indices.push_back(base + 2);
                    sm.indices.push_back(base + 1);
                }

                if (isQuad) {
                    const Vec3& p3 = verts[i3];
                    const uint32_t b3 = static_cast<uint32_t>(sm.vertices.size());
                    sm.vertices.push_back(Vertex{p3, n, uvs[3], c3, 0.0f});
                    sm.indices.push_back(base + 0);
                    sm.indices.push_back(base + 2);
                    sm.indices.push_back(b3);
                    if (twoSided) {
                        sm.indices.push_back(base + 0);
                        sm.indices.push_back(b3);
                        sm.indices.push_back(base + 2);
                    }
                }
            }
        }

        for (auto& [k, sm] : buckets) {
            if (!k.semiTrans && !sm.indices.empty()) {
                blk.submeshes.push_back(std::move(sm));
            }
        }
        for (auto& [k, sm] : buckets) {
            if (k.semiTrans && !sm.indices.empty()) {
                blk.submeshes.push_back(std::move(sm));
            }
        }

        // Light flares from tailB (20 bytes each).
        for (uint16_t fi = 0; fi < rb.mesh0.tailBCount; ++fi) {
            const uint8_t* fp = courseData.data() + rb.mesh0.tailBOff + static_cast<size_t>(fi) * 20u;
            const int32_t gx = rb.bx0 + (static_cast<int32_t>(disc_internal::readS16Le(fp + 0)) << 8);
            const int32_t gz = rb.bz0 + (static_cast<int32_t>(disc_internal::readS16Le(fp + 2)) << 8);
            const int32_t gy = rb.by0 + (static_cast<int32_t>(disc_internal::readS16Le(fp + 4)) << 8);
            const uint32_t rgb = disc_internal::readU32Le(fp + 12);
            CourseLightFlare flare;
            flare.pos = gt1RenderQ16ToOpenXR(gx, gy, gz);
            flare.color = {
                static_cast<uint8_t>(rgb & 0xFFu),
                static_cast<uint8_t>((rgb >> 8) & 0xFFu),
                static_cast<uint8_t>((rgb >> 16) & 0xFFu),
                255
            };
            flare.radiusMeters = 1.25f;
            outCourse.flares.push_back(flare);
        }
    }

    // 6. Parse ModelTable, SceneMeshes, CameraEvents, and CourseLineTbl.
    if (bp + 4u <= courseData.size()) {
        const uint32_t modelCount = disc_internal::readU32Le(courseData.data() + bp);
        size_t mp = bp + 4u + static_cast<size_t>(modelCount) * 4u;
        std::vector<int32_t> modelLod0MeshIdx(modelCount, -1);
        for (uint32_t mi = 0; mi < modelCount && mp + 4u <= courseData.size(); ++mi) {
            const uint16_t lcnt = disc_internal::readU16Le(courseData.data() + mp);
            mp += 4u;
            if (lcnt > 0 && mp + 8u <= courseData.size()) {
                modelLod0MeshIdx[mi] = disc_internal::readS32Le(courseData.data() + mp + 4u);
            }
            mp += static_cast<size_t>(lcnt) * 8u;
        }

        if (mp + 4u <= courseData.size()) {
            const uint32_t meshCount = disc_internal::readU32Le(courseData.data() + mp);
            size_t sp = mp + 4u + static_cast<size_t>(meshCount) * 4u;

            struct SceneMeshSlice {
                size_t baseOff = 0;
                uint16_t vertCount = 0;
                std::array<uint16_t, 8> counts{};
                int16_t shift = 22;
            };
            std::vector<SceneMeshSlice> sceneMeshes(meshCount);
            bool meshesOk = true;
            for (uint32_t si = 0; si < meshCount; ++si) {
                if (sp + 88u > courseData.size()) {
                    meshesOk = false;
                    break;
                }
                auto& sm = sceneMeshes[si];
                sm.baseOff = sp;
                sm.vertCount = disc_internal::readU16Le(courseData.data() + sp + 44u);
                for (int g = 0; g < 8; ++g) {
                    sm.counts[static_cast<size_t>(g)] =
                        disc_internal::readU16Le(courseData.data() + sp + 48u + static_cast<size_t>(g) * 2u);
                }
                const uint16_t na = disc_internal::readU16Le(courseData.data() + sp + 64u);
                const uint16_t nb = disc_internal::readU16Le(courseData.data() + sp + 66u);
                sm.shift = disc_internal::readS16Le(courseData.data() + sp + 84u);

                sp += 88u + static_cast<size_t>(sm.vertCount) * 8u;
                for (int g = 0; g < 8; ++g) {
                    sp += static_cast<size_t>(sm.counts[static_cast<size_t>(g)]) *
                          kSceneMeshPolyStrides[static_cast<size_t>(g)];
                }
                sp += static_cast<size_t>(na) * 28u + static_cast<size_t>(nb) * 20u;
                if (sp + 4u > courseData.size()) {
                    meshesOk = false;
                    break;
                }
                const int32_t ec = disc_internal::readS32Le(courseData.data() + sp);
                if (ec < 0 || sp + 4u + static_cast<size_t>(ec) * 16u > courseData.size()) {
                    meshesOk = false;
                    break;
                }
                sp += 4u + static_cast<size_t>(ec) * 16u;
            }

            if (meshesOk) {
                // Instantiate SceneObjects into outCourse.objects grouped by texture.
                std::unordered_map<int, SubMesh> objBuckets;
                for (const auto& obj : sceneObjects) {
                    if (obj.model < 0 || static_cast<size_t>(obj.model) >= modelLod0MeshIdx.size()) {
                        continue;
                    }
                    const int32_t mIdx = modelLod0MeshIdx[static_cast<size_t>(obj.model)];
                    if (mIdx < 0 || static_cast<size_t>(mIdx) >= sceneMeshes.size()) {
                        continue;
                    }
                    const auto& sm = sceneMeshes[static_cast<size_t>(mIdx)];
                    const float sizeScale = static_cast<float>(obj.size) / kQ12Scale;
                    const float vScale = std::ldexp(1.0f, static_cast<int>(sm.shift) - 28) * sizeScale;
                    const Vec3 objScale{
                        static_cast<float>(obj.scale[0]) / kQ12Scale,
                        static_cast<float>(obj.scale[1]) / kQ12Scale,
                        static_cast<float>(obj.scale[2]) / kQ12Scale
                    };
                    const Vec3 worldPos{
                        static_cast<float>(obj.x) / kQ16Scale,
                        static_cast<float>(obj.y) / kQ16Scale,
                        static_cast<float>(obj.z) / kQ16Scale
                    };

                    std::vector<Vec3> oVerts(sm.vertCount);
                    const size_t vOff = sm.baseOff + 88u;
                    for (uint16_t vi = 0; vi < sm.vertCount; ++vi) {
                        const uint8_t* vp = courseData.data() + vOff + static_cast<size_t>(vi) * 8u;
                        Vec3 lv{
                            static_cast<float>(disc_internal::readS16Le(vp + 0)) * vScale * objScale.x,
                            static_cast<float>(disc_internal::readS16Le(vp + 2)) * vScale * objScale.y,
                            static_cast<float>(disc_internal::readS16Le(vp + 4)) * vScale * objScale.z
                        };
                        Vec3 rv = rotateGt1Yxz(lv, obj.rx, obj.ry, obj.rz);
                        Vec3 wp = worldPos + rv;
                        oVerts[vi] = {wp.x, wp.y, -wp.z};
                    }

                    size_t pp = vOff + static_cast<size_t>(sm.vertCount) * 8u;
                    for (int g = 0; g < 8; ++g) {
                        const uint16_t cnt = sm.counts[static_cast<size_t>(g)];
                        const uint32_t stride = kSceneMeshPolyStrides[static_cast<size_t>(g)];
                        const bool isQuad = (g & 1) != 0;
                        const bool isGouraud = (g == 2 || g == 3 || g == 6 || g == 7);
                        const bool isTex = (g >= 4);

                        for (uint16_t pi = 0; pi < cnt; ++pi) {
                            const uint8_t* rp = courseData.data() + pp + static_cast<size_t>(pi) * stride;
                            const uint32_t w0 = disc_internal::readU32Le(rp + 0);
                            const uint32_t w1 = disc_internal::readU32Le(rp + 4);
                            const uint32_t rgb0 = disc_internal::readU32Le(rp + 8);

                            const uint32_t i0 = w0 & 0x3FFu;
                            const uint32_t i1 = (w0 >> 10) & 0x3FFu;
                            const uint32_t i2 = (w0 >> 20) & 0x3FFu;
                            const uint32_t i3 = w1 & 0x3FFu;
                            if (i0 >= oVerts.size() || i1 >= oVerts.size() || i2 >= oVerts.size() ||
                                (isQuad && i3 >= oVerts.size())) {
                                continue;
                            }

                            int texIdx = -1;
                            Vec2 uv0{}, uv1{}, uv2{}, uv3{};
                            if (isTex) {
                                const uint32_t uw0 = disc_internal::readU32Le(rp + 12);
                                const uint32_t uw1 = disc_internal::readU32Le(rp + 16);
                                const uint32_t uw23 = disc_internal::readU32Le(rp + 20);
                                const uint16_t clut = static_cast<uint16_t>(uw0 >> 16);
                                const uint16_t tpage = static_cast<uint16_t>(uw1 >> 16);
                                texIdx = texCache.getOrDecode(tpage, clut);
                                uv0 = {(static_cast<float>(uw0 & 0xFFu) + 0.5f) / 256.0f,
                                       (static_cast<float>((uw0 >> 8) & 0xFFu) + 0.5f) / 256.0f};
                                uv1 = {(static_cast<float>(uw1 & 0xFFu) + 0.5f) / 256.0f,
                                       (static_cast<float>((uw1 >> 8) & 0xFFu) + 0.5f) / 256.0f};
                                uv2 = {(static_cast<float>(uw23 & 0xFFu) + 0.5f) / 256.0f,
                                       (static_cast<float>((uw23 >> 8) & 0xFFu) + 0.5f) / 256.0f};
                                if (isQuad) {
                                    uv3 = {(static_cast<float>((uw23 >> 16) & 0xFFu) + 0.5f) / 256.0f,
                                           (static_cast<float>((uw23 >> 24) & 0xFFu) + 0.5f) / 256.0f};
                                }
                            }

                            ColorRgba8 c0 = decodeCourseRgb(rgb0, isTex);
                            ColorRgba8 c1 = c0, c2 = c0, c3 = c0;
                            if (isGouraud && !isTex) {
                                c1 = decodeCourseRgb(disc_internal::readU32Le(rp + 12), false);
                                c2 = decodeCourseRgb(disc_internal::readU32Le(rp + 16), false);
                                if (isQuad) c3 = decodeCourseRgb(disc_internal::readU32Le(rp + 20), false);
                            } else if (isGouraud && isTex) {
                                c1 = decodeCourseRgb(disc_internal::readU32Le(rp + 24), true);
                                c2 = decodeCourseRgb(disc_internal::readU32Le(rp + 28), true);
                                if (isQuad) c3 = decodeCourseRgb(disc_internal::readU32Le(rp + 32), true);
                            }

                            auto it = objBuckets.find(texIdx);
                            if (it == objBuckets.end()) {
                                SubMesh bsm;
                                bsm.textureIndex = texIdx;
                                bsm.semiTransparent = (rgb0 & 0x02000000u) != 0u;
                                it = objBuckets.emplace(texIdx, std::move(bsm)).first;
                            }
                            SubMesh& dst = it->second;
                            const Vec3& p0 = oVerts[i0];
                            const Vec3& p1 = oVerts[i1];
                            const Vec3& p2 = oVerts[i2];
                            Vec3 n = (p1 - p0).cross(p2 - p0).normalized();
                            if (n.lengthSq() < 1e-6f) n = {0.0f, 1.0f, 0.0f};
                            const bool twoSided = (w0 & 0x80000000u) == 0u;

                            const uint32_t base = static_cast<uint32_t>(dst.vertices.size());
                            dst.vertices.push_back(Vertex{p0, n, uv0, c0, 0.0f});
                            dst.vertices.push_back(Vertex{p1, n, uv1, c1, 0.0f});
                            dst.vertices.push_back(Vertex{p2, n, uv2, c2, 0.0f});
                            dst.indices.push_back(base + 0);
                            dst.indices.push_back(base + 1);
                            dst.indices.push_back(base + 2);
                            if (twoSided) {
                                dst.indices.push_back(base + 0);
                                dst.indices.push_back(base + 2);
                                dst.indices.push_back(base + 1);
                            }
                            if (isQuad) {
                                const Vec3& p3 = oVerts[i3];
                                const uint32_t b3 = static_cast<uint32_t>(dst.vertices.size());
                                dst.vertices.push_back(Vertex{p3, n, uv3, c3, 0.0f});
                                dst.indices.push_back(base + 0);
                                dst.indices.push_back(base + 2);
                                dst.indices.push_back(b3);
                                if (twoSided) {
                                    dst.indices.push_back(base + 0);
                                    dst.indices.push_back(b3);
                                    dst.indices.push_back(base + 2);
                                }
                            }
                        }
                        pp += static_cast<size_t>(cnt) * stride;
                    }
                }
                for (auto& [tid, sm] : objBuckets) {
                    (void)tid;
                    if (!sm.indices.empty()) {
                        outCourse.objects.push_back(std::move(sm));
                    }
                }

                // Skip CameraEventList to reach CourseLineTbl.
                if (sp + 4u <= courseData.size()) {
                    const uint16_t camCnt = disc_internal::readU16Le(courseData.data() + sp);
                    size_t cp = sp + 4u + static_cast<size_t>(camCnt) * 4u;
                    bool camOk = true;
                    auto skipCamPath = [&](size_t pos) -> size_t {
                        if (pos + 4u > courseData.size()) {
                            camOk = false;
                            return courseData.size();
                        }
                        const uint16_t pt = disc_internal::readU16Le(courseData.data() + pos);
                        const uint16_t pn = disc_internal::readU16Le(courseData.data() + pos + 2u);
                        return pos + 4u + static_cast<size_t>(pn) * (pt == 0 ? 16u : 56u);
                    };
                    for (uint16_t ci = 0; ci < camCnt && cp + 2u <= courseData.size(); ++ci) {
                        const uint16_t ct = disc_internal::readU16Le(courseData.data() + cp);
                        switch (ct) {
                            case 0: cp = skipCamPath(cp + 24u); break;
                            case 1: cp += 40u; break;
                            case 2: cp += 20u; break;
                            case 3: cp = skipCamPath(cp + 28u); break;
                            default: camOk = false; break;
                        }
                        if (!camOk) break;
                    }
                    if (camOk && cp + 40u <= courseData.size()) {
                        sampleCourseLines(courseData, cp, outCourse.lapLengthMeters, outCourse.racingLines);
                        alignCourseLinesToSectors(outCourse.sectors, outCourse.lapLengthMeters, outCourse.racingLines);
                    }
                }
            }
        }
    }

    // 7. Load skybox from BG.DAT using SYSTEM.DAT's skyIndex.
    const uint8_t skyIdx = (hasSys && courseId < sys.courses.size())
        ? sys.courses[courseId].skyIndex
        : 0;
    loadCourseSkybox(disc, skyIdx, outCourse.skybox);

    // 8. Summary metadata
    outCourse.summary.id = courseId;
    outCourse.summary.name = (hasSys && courseId < sys.courses.size())
        ? sys.courses[courseId].name
        : ("Course " + std::to_string(courseId));
    outCourse.summary.lengthMeters = outCourse.lapLengthMeters;
    outCourse.summary.sectorCount = blockCount;
    outCourse.summary.blockCount = blockCount;
    outCourse.summary.gridSlots = outCourse.gridCount;

    return !outCourse.blocks.empty() && !outCourse.sectors.empty();
}

bool CourseLoader::exportObj(const CourseModel& course,
                             const std::string& objPath,
                             const std::string& ppmTexPath) {
    if (course.blocks.empty() || objPath.empty()) {
        return false;
    }

    std::ofstream obj(objPath);
    if (!obj.is_open()) {
        return false;
    }

    // Pack course textures into a tile atlas PPM (128x128 per tile to keep QA file lean).
    bool wroteTex = false;
    int gridCols = 1;
    int gridRows = 1;
    constexpr int kTile = 128;
    if (!ppmTexPath.empty() && !course.textures.empty()) {
        const int numTex = static_cast<int>(course.textures.size());
        gridCols = std::max(1, static_cast<int>(std::ceil(std::sqrt(static_cast<double>(numTex)))));
        gridRows = std::max(1, (numTex + gridCols - 1) / gridCols);

        RgbaTexture atlas;
        atlas.width = gridCols * kTile;
        atlas.height = gridRows * kTile;
        atlas.rgba.assign(static_cast<size_t>(atlas.width) * static_cast<size_t>(atlas.height) * 4u, 255);

        for (int ti = 0; ti < numTex; ++ti) {
            const auto& src = course.textures[static_cast<size_t>(ti)];
            if (!src.valid()) continue;
            const int gx = ti % gridCols;
            const int gy = ti / gridCols;
            for (int y = 0; y < kTile; ++y) {
                const int sy = std::min(src.height - 1, (y * src.height) / kTile);
                for (int x = 0; x < kTile; ++x) {
                    const int sx = std::min(src.width - 1, (x * src.width) / kTile);
                    const size_t sIdx = (static_cast<size_t>(sy) * static_cast<size_t>(src.width) +
                                         static_cast<size_t>(sx)) * 4u;
                    const size_t dIdx = (static_cast<size_t>(gy * kTile + y) * static_cast<size_t>(atlas.width) +
                                         static_cast<size_t>(gx * kTile + x)) * 4u;
                    atlas.rgba[dIdx + 0] = src.rgba[sIdx + 0];
                    atlas.rgba[dIdx + 1] = src.rgba[sIdx + 1];
                    atlas.rgba[dIdx + 2] = src.rgba[sIdx + 2];
                    atlas.rgba[dIdx + 3] = src.rgba[sIdx + 3];
                }
            }
        }

        if (disc_internal::writeRgbaAsPpm(atlas, ppmTexPath)) {
            wroteTex = true;
            const std::filesystem::path ppmFs(ppmTexPath);
            const std::filesystem::path mtlFs = std::filesystem::path(objPath).replace_extension(".mtl");
            std::ofstream mtl(mtlFs);
            if (mtl.is_open()) {
                mtl << "newmtl course_mat\n"
                    << "Ka 0.3 0.3 0.3\n"
                    << "Kd 1.0 1.0 1.0\n"
                    << "map_Kd " << ppmFs.filename().string() << "\n";
            }
            obj << "mtllib " << mtlFs.filename().string() << "\n";
        }
    }

    obj << "# TurismoVR COURSE.DAT export: id=" << course.summary.id
        << " (" << course.summary.name << ")\n";
    uint32_t vOffset = 1;

    auto writeSubMesh = [&](const SubMesh& sm) {
        if (sm.vertices.empty() || sm.indices.empty()) {
            return;
        }
        if (wroteTex && sm.textureIndex >= 0 &&
            static_cast<size_t>(sm.textureIndex) < course.textures.size()) {
            obj << "usemtl course_mat\n";
        }
        const int gx = (sm.textureIndex >= 0) ? (sm.textureIndex % gridCols) : 0;
        const int gy = (sm.textureIndex >= 0) ? (sm.textureIndex / gridCols) : 0;
        for (const auto& v : sm.vertices) {
            float u = v.uv.x;
            float vt = v.uv.y;
            if (wroteTex && sm.textureIndex >= 0) {
                u = (static_cast<float>(gx) + std::clamp(u, 0.0f, 1.0f)) / static_cast<float>(gridCols);
                vt = (static_cast<float>(gy) + std::clamp(vt, 0.0f, 1.0f)) / static_cast<float>(gridRows);
            }
            obj << "v " << v.pos.x << " " << v.pos.y << " " << v.pos.z << "\n";
            obj << "vt " << u << " " << (1.0f - vt) << "\n";
            obj << "vn " << v.normal.x << " " << v.normal.y << " " << v.normal.z << "\n";
        }
        for (size_t i = 0; i + 2 < sm.indices.size(); i += 3) {
            const uint32_t a = vOffset + sm.indices[i + 0];
            const uint32_t b = vOffset + sm.indices[i + 1];
            const uint32_t c = vOffset + sm.indices[i + 2];
            obj << "f " << a << "/" << a << "/" << a << " "
                << b << "/" << b << "/" << b << " "
                << c << "/" << c << "/" << c << "\n";
        }
        vOffset += static_cast<uint32_t>(sm.vertices.size());
    };

    for (size_t bi = 0; bi < course.blocks.size(); ++bi) {
        obj << "g block_" << bi << "\n";
        for (const auto& sm : course.blocks[bi].submeshes) {
            writeSubMesh(sm);
        }
    }
    for (size_t oi = 0; oi < course.objects.size(); ++oi) {
        obj << "g object_" << oi << "\n";
        writeSubMesh(course.objects[oi]);
    }

    return obj.good();
}

}  // namespace turismo
