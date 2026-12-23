#include "physics_internal.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace turismo::phys_detail {

namespace {

bool pointInTriXZ(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c, float& outY) {
    const float v0x = c.x - a.x;
    const float v0z = c.z - a.z;
    const float v1x = b.x - a.x;
    const float v1z = b.z - a.z;
    const float v2x = p.x - a.x;
    const float v2z = p.z - a.z;

    const float dot00 = v0x * v0x + v0z * v0z;
    const float dot01 = v0x * v1x + v0z * v1z;
    const float dot02 = v0x * v2x + v0z * v2z;
    const float dot11 = v1x * v1x + v1z * v1z;
    const float dot12 = v1x * v2x + v1z * v2z;

    const float denom = dot00 * dot11 - dot01 * dot01;
    if (std::abs(denom) <= 1e-8f) return false;
    const float invDenom = 1.0f / denom;
    const float u = (dot11 * dot02 - dot01 * dot12) * invDenom;
    const float v = (dot00 * dot12 - dot01 * dot02) * invDenom;
    const float w = 1.0f - u - v;
    if (u < -1e-3f || v < -1e-3f || w < -1e-3f) return false;

    outY = w * a.y + v * b.y + u * c.y;
    return std::isfinite(outY);
}

bool segmentIntersect2D(const Vec2& p0, const Vec2& p1,
                        const Vec2& q0, const Vec2& q1,
                        float& outT) {
    const Vec2 r = p1 - p0;
    const Vec2 s = q1 - q0;
    const float rxs = r.x * s.y - r.y * s.x;
    if (std::abs(rxs) <= 1e-8f) return false;
    const Vec2 qp = q0 - p0;
    const float t = (qp.x * s.y - qp.y * s.x) / rxs;
    const float u = (qp.x * r.y - qp.y * r.x) / rxs;
    if (t >= 0.0f && t <= 1.0f && u >= -1e-3f && u <= 1.001f) {
        outT = clampf(t, 0.0f, 1.0f);
        return true;
    }
    return false;
}

}  // namespace

void CourseSpatialIndex::build(const CourseModel& course) {
    triCells.clear();
    wallCells.clear();
    sectorTris.clear();
    sectorWalls.clear();
    triBounds.clear();
    built = false;

    const size_t numSectors = course.sectors.size();
    sectorTris.resize(numSectors);
    sectorWalls.resize(numSectors);

    float maxX = -1e9f, maxZ = -1e9f;
    minX = 1e9f;
    minZ = 1e9f;

    triBounds.resize(course.collisionTris.size());
    for (size_t i = 0; i < course.collisionTris.size(); ++i) {
        const auto& tri = course.collisionTris[i];
        Aabb b;
        b.expand(tri.v0);
        b.expand(tri.v1);
        b.expand(tri.v2);
        triBounds[i] = b;
        minX = std::min(minX, b.min.x);
        minZ = std::min(minZ, b.min.z);
        maxX = std::max(maxX, b.max.x);
        maxZ = std::max(maxZ, b.max.z);
        if (tri.sectorIndex < numSectors) {
            sectorTris[tri.sectorIndex].push_back(static_cast<uint32_t>(i));
        }
    }

    for (size_t i = 0; i < course.walls.size(); ++i) {
        const auto& w = course.walls[i];
        minX = std::min({minX, w.a.x, w.b.x});
        minZ = std::min({minZ, w.a.y, w.b.y});
        maxX = std::max({maxX, w.a.x, w.b.x});
        maxZ = std::max({maxZ, w.a.y, w.b.y});
        if (w.sectorIndex < numSectors) {
            sectorWalls[w.sectorIndex].push_back(static_cast<uint32_t>(i));
        }
    }

    if (minX > maxX || minZ > maxZ) {
        minX = -100.0f;
        minZ = -100.0f;
        maxX = 100.0f;
        maxZ = 100.0f;
    }

    const float spanX = std::max(16.0f, maxX - minX + 2.0f);
    const float spanZ = std::max(16.0f, maxZ - minZ + 2.0f);
    const float maxSpan = std::max(spanX, spanZ);
    cellSize = std::max(16.0f, maxSpan / 96.0f);
    gridW = std::clamp(static_cast<int>(std::ceil(spanX / cellSize)), 1, 128);
    gridH = std::clamp(static_cast<int>(std::ceil(spanZ / cellSize)), 1, 128);

    const int totalCells = gridW * gridH;
    triCells.resize(static_cast<size_t>(totalCells));
    wallCells.resize(static_cast<size_t>(totalCells));

    auto toCellX = [&](float x) {
        return std::clamp(static_cast<int>((x - minX) / cellSize), 0, gridW - 1);
    };
    auto toCellZ = [&](float z) {
        return std::clamp(static_cast<int>((z - minZ) / cellSize), 0, gridH - 1);
    };

    for (size_t i = 0; i < course.collisionTris.size(); ++i) {
        const Aabb& b = triBounds[i];
        const int x0 = toCellX(b.min.x);
        const int x1 = toCellX(b.max.x);
        const int z0 = toCellZ(b.min.z);
        const int z1 = toCellZ(b.max.z);
        for (int gz = z0; gz <= z1; ++gz) {
            for (int gx = x0; gx <= x1; ++gx) {
                triCells[static_cast<size_t>(gz * gridW + gx)].push_back(static_cast<uint32_t>(i));
            }
        }
    }

    for (size_t i = 0; i < course.walls.size(); ++i) {
        const auto& w = course.walls[i];
        const int x0 = toCellX(std::min(w.a.x, w.b.x));
        const int x1 = toCellX(std::max(w.a.x, w.b.x));
        const int z0 = toCellZ(std::min(w.a.y, w.b.y));
        const int z1 = toCellZ(std::max(w.a.y, w.b.y));
        for (int gz = z0; gz <= z1; ++gz) {
            for (int gx = x0; gx <= x1; ++gx) {
                wallCells[static_cast<size_t>(gz * gridW + gx)].push_back(static_cast<uint32_t>(i));
            }
        }
    }

    built = true;
}

SurfaceQueryResult CourseSpatialIndex::querySurface(const CourseModel& course,
                                                    const Vec3& worldPos,
                                                    uint16_t hintSector) const {
    SurfaceQueryResult best;
    if (course.collisionTris.empty()) return best;

    float bestScore = std::numeric_limits<float>::max();

    auto testTri = [&](uint32_t idx) {
        const auto& tri = course.collisionTris[idx];
        if (idx < triBounds.size()) {
            const Aabb& b = triBounds[idx];
            if (worldPos.x < b.min.x - 0.05f || worldPos.x > b.max.x + 0.05f ||
                worldPos.z < b.min.z - 0.05f || worldPos.z > b.max.z + 0.05f) {
                return;
            }
        }
        float y = 0.0f;
        if (!pointInTriXZ(worldPos, tri.v0, tri.v1, tri.v2, y)) return;

        // Prefer surfaces below or within 1.8m above the car
        const float dy = worldPos.y - y;
        const float score = (dy >= -1.8f) ? std::abs(dy) : (std::abs(dy) + 100.0f);
        if (score < bestScore) {
            bestScore = score;
            best.hit = true;
            best.groundHeightMeters = y;
            best.normal = tri.normal.lengthSq() > 0.01f ? tri.normal.normalized() : Vec3{0.0f, 1.0f, 0.0f};
            best.surface = tri.surface;
            best.surfaceDetail = tri.surfaceDetail;
            best.isPitLane = tri.isPitLane;
            best.sectorIndex = tri.sectorIndex;
        }
    };

    // 1) Check sector neighborhood first (GT1 probes sector, prev, next)
    if (built && hintSector < course.sectors.size()) {
        const auto& sec = course.sectors[hintSector];
        const std::array<uint16_t, 3> candidates = {hintSector, sec.prevIndex, sec.nextIndex};
        for (uint16_t s : candidates) {
            if (s < sectorTris.size()) {
                for (uint32_t triIdx : sectorTris[s]) {
                    testTri(triIdx);
                }
            }
        }
        if (best.hit) return best;
    }

    // 2) Spatial grid fallback (covers cross-sector & elevated bridges)
    if (built && !triCells.empty()) {
        const int gx = std::clamp(static_cast<int>((worldPos.x - minX) / cellSize), 0, gridW - 1);
        const int gz = std::clamp(static_cast<int>((worldPos.z - minZ) / cellSize), 0, gridH - 1);
        for (uint32_t triIdx : triCells[static_cast<size_t>(gz * gridW + gx)]) {
            testTri(triIdx);
        }
        if (best.hit) return best;
    }

    // 3) Linear fallback only if not built
    if (!built) {
        for (uint32_t i = 0; i < course.collisionTris.size(); ++i) {
            testTri(i);
        }
    }

    return best;
}

WallHitResult CourseSpatialIndex::probeWallSweep(const CourseModel& course,
                                                 const Vec2& prevPosXZ,
                                                 const Vec2& curPosXZ,
                                                 uint16_t hintSector) const {
    WallHitResult best;
    if (course.walls.empty()) return best;

    const Vec2 move = curPosXZ - prevPosXZ;
    if (move.dot(move) <= 1e-10f) return best;

    auto testWall = [&](uint32_t idx) {
        const auto& wall = course.walls[idx];
        Vec2 normal = wall.normal;
        if (normal.dot(normal) <= 0.01f) {
            const Vec2 edge = wall.b - wall.a;
            normal = Vec2{-edge.y, edge.x}.length() > 1e-6f
                         ? Vec2{-edge.y / edge.length(), edge.x / edge.length()}
                         : Vec2{0.0f, 1.0f};
            if ((prevPosXZ - wall.a).dot(normal) < 0.0f) {
                normal = normal * -1.0f;
            }
        } else {
            normal = normal * (1.0f / normal.length());
        }

        // Only block motion entering the barrier from the track side
        if (move.dot(normal) >= 0.0f) return;

        float t = 1.0f;
        if (segmentIntersect2D(prevPosXZ, curPosXZ, wall.a, wall.b, t)) {
            if (!best.hit || t < best.hitFraction) {
                best.hit = true;
                best.hitFraction = t;
                best.hitNormal = normal;
            }
        }
    };

    if (built && hintSector < course.sectors.size()) {
        const auto& sec = course.sectors[hintSector];
        const std::array<uint16_t, 3> candidates = {hintSector, sec.prevIndex, sec.nextIndex};
        for (uint16_t s : candidates) {
            if (s < sectorWalls.size()) {
                for (uint32_t wIdx : sectorWalls[s]) {
                    testWall(wIdx);
                }
            }
        }
    }

    if (built && !wallCells.empty()) {
        const int x0 = std::clamp(static_cast<int>((std::min(prevPosXZ.x, curPosXZ.x) - minX) / cellSize), 0, gridW - 1);
        const int x1 = std::clamp(static_cast<int>((std::max(prevPosXZ.x, curPosXZ.x) - minX) / cellSize), 0, gridW - 1);
        const int z0 = std::clamp(static_cast<int>((std::min(prevPosXZ.y, curPosXZ.y) - minZ) / cellSize), 0, gridH - 1);
        const int z1 = std::clamp(static_cast<int>((std::max(prevPosXZ.y, curPosXZ.y) - minZ) / cellSize), 0, gridH - 1);
        for (int gz = z0; gz <= z1; ++gz) {
            for (int gx = x0; gx <= x1; ++gx) {
                for (uint32_t wIdx : wallCells[static_cast<size_t>(gz * gridW + gx)]) {
                    testWall(wIdx);
                }
            }
        }
    } else if (!built) {
        for (uint32_t i = 0; i < course.walls.size(); ++i) {
            testWall(i);
        }
    }

    return best;
}

uint16_t updateCourseSector(const CourseModel& course, uint16_t sector, const Vec3& pos) {
    if (course.sectors.empty()) return 0;
    const size_t n = course.sectors.size();
    if (sector >= n) sector = 0;

    // Walk backwards if behind current sector plane (course_sector.c:15-26)
    for (size_t step = 0; step < n; ++step) {
        const auto& node = course.sectors[sector];
        const Vec3 delta = pos - node.origin;
        if (delta.dot(node.normal) >= 0.0f) break;
        if (node.prevIndex >= n || node.prevIndex == sector) return sector;
        sector = node.prevIndex;
    }

    // Walk forwards while past next sector plane (course_sector.c:27-39)
    for (size_t step = 0; step < n; ++step) {
        const auto& node = course.sectors[sector];
        if (node.nextIndex >= n || node.nextIndex == sector) return sector;
        const auto& next = course.sectors[node.nextIndex];
        const Vec3 delta = pos - next.origin;
        if (delta.dot(next.normal) < 0.0f) return sector;
        sector = node.nextIndex;
    }

    return sector;
}

float computeCourseDistance(const CourseModel& course, uint16_t& inOutSector, const Vec3& pos) {
    if (course.sectors.empty()) return 0.0f;
    inOutSector = updateCourseSector(course, inOutSector, pos);
    const auto& node = course.sectors[inOutSector];
    const uint16_t nextIdx = (node.nextIndex < course.sectors.size()) ? node.nextIndex : 0;
    const auto& next = course.sectors[nextIdx];

    const float from = (pos - node.origin).dot(node.normal) * node.scaleHere;
    const float to = (next.origin - pos).dot(next.normal) * node.scaleNext;
    const float total = from + to;
    const float frac = (std::abs(total) > 1e-5f) ? clampf(from / total, 0.0f, 1.0f) : 0.0f;

    const float len = (course.lapLengthMeters > 1.0f) ? course.lapLengthMeters : course.summary.lengthMeters;
    float span = next.distanceMeters - node.distanceMeters;
    if (len > 1.0f) {
        if (span > len) span -= len;
        else if (span < 0.0f) span += len;
    }
    float dist = node.distanceMeters + span * frac;
    if (len > 1.0f) {
        while (dist >= len) dist -= len;
        while (dist < 0.0f) dist += len;
    }
    return safeFinite(dist);
}

void updateCarCornersXZ(CarDynamicsInternal& car) {
    car.prevCornersXZ = car.curCornersXZ;
    Vec3 fwd, right, up;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwd, right, up);
    const Vec2 p{car.pos.x, car.pos.z};
    const Vec2 f{fwd.x, fwd.z};
    const Vec2 r{right.x, right.z};

    // 0: FL, 1: FR, 2: RL, 3: RR
    car.curCornersXZ[0] = p + f * car.frontLen - r * car.halfWidth;
    car.curCornersXZ[1] = p + f * car.frontLen + r * car.halfWidth;
    car.curCornersXZ[2] = p - f * car.rearLen - r * car.halfWidth;
    car.curCornersXZ[3] = p - f * car.rearLen + r * car.halfWidth;
}

static void resolveWallCollision(CarDynamicsInternal& car,
                                 const CourseModel& course,
                                 const CourseSpatialIndex& spatial) {
    updateCarCornersXZ(car);
    if (course.walls.empty()) return;

    float minT = 1.0f;
    Vec2 hitNormal{0.0f, 0.0f};
    uint8_t mask = 0;
    int hitCorner = 0;

    for (int c = 0; c < 4; ++c) {
        const WallHitResult hit = spatial.probeWallSweep(course, car.prevCornersXZ[c], car.curCornersXZ[c], car.currentSector);
        if (hit.hit) {
            mask |= static_cast<uint8_t>(1u << c);
            if (hit.hitFraction <= minT) {
                minT = hit.hitFraction;
                hitNormal = hit.hitNormal;
                hitCorner = c;
            }
        }
    }

    if (mask == 0) return;

    // Roll back penetration using hitting corner's sweep + nudge inward along wall normal
    const Vec2 sweep = car.curCornersXZ[hitCorner] - car.prevCornersXZ[hitCorner];
    const float rollback = 1.0f - minT;
    car.pos.x -= sweep.x * rollback;
    car.pos.z -= sweep.y * rollback;
    car.pos.x += hitNormal.x * 0.08f;
    car.pos.z += hitNormal.y * 0.08f;

    // Smooth non-sticky wall slide: project velocity onto wall tangent and steer yaw away from wall
    const Vec2 velXZ{car.vel.x, car.vel.z};
    const float normalSpeed = velXZ.dot(hitNormal);
    const Vec2 tangent{hitNormal.y, -hitNormal.x};
    const float tangentSpeed = velXZ.dot(tangent);
    if (normalSpeed < 0.0f) {
        const float bounce = clampf(-normalSpeed * 0.18f, 0.25f, 1.4f);
        const Vec2 newVelXZ = tangent * (tangentSpeed * 0.96f) + hitNormal * bounce;
        const float lostSpeed = (velXZ - newVelXZ).length();
        car.vel.x = newVelXZ.x;
        car.vel.z = newVelXZ.y;

        const float imp = clampf(lostSpeed / 25.0f, 0.05f, 1.0f);
        if (imp > car.impactRaw) {
            car.impactRaw = imp;
            car.impactTimer = 1.0f;
        }
    }

    // Prevent nose-first wall snagging by aligning yaw slightly away from wall normal
    Vec3 fwdAxis, rightAxis, upAxis;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);
    const Vec2 fwdXZ{fwdAxis.x, fwdAxis.z};
    const float fwdIntoWall = fwdXZ.dot(hitNormal);
    if (fwdIntoWall < -0.05f && (mask & 0x03)) {
        // Determine tangent direction aligned with car's forward motion
        const Vec2 alignedTan = (fwdXZ.dot(tangent) >= 0.0f) ? tangent : (tangent * -1.0f);
        const float tanYaw = std::atan2(-alignedTan.x, -alignedTan.y);
        const float yawDelta = wrapAngleRad(tanYaw - car.yawRad);
        car.yawRad = wrapAngleRad(car.yawRad + yawDelta * 0.35f);
        // Zero out angular velocity turning further into the wall
        if ((yawDelta > 0.0f && car.yawVelRad < 0.0f) || (yawDelta < 0.0f && car.yawVelRad > 0.0f)) {
            car.yawVelRad = 0.0f;
        } else {
            car.yawVelRad *= 0.35f;
        }
    } else {
        car.yawVelRad *= 0.45f;
    }

    // Keep forward & axle speeds consistent with post-slide velocity
    const float newFwdSpeed = car.vel.x * fwdAxis.x + car.vel.z * fwdAxis.z;
    car.fwdSpeedMps = newFwdSpeed;
    car.axleSpeedMps[0] = newFwdSpeed;
    car.axleSpeedMps[1] = newFwdSpeed;

    updateCarCornersXZ(car);
}

void stepCarCollisions(std::vector<CarDynamicsInternal>& cars,
                       const CourseModel& course,
                       const CourseSpatialIndex& spatial,
                       float dt) {
    (void)dt;
    // 1. Clear per-step proximity radar & slipstream input
    for (auto& c : cars) {
        c.ai.threat = 0.0f;
        c.ai.zones.fill(0);
        c.slipstreamIn = 0.0f;
    }

    // 2. Wall collisions
    for (auto& c : cars) {
        resolveWallCollision(c, course, spatial);
    }

    // 3. Car-to-car impulse + separation + proximity + slipstream
    const size_t n = cars.size();
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            CarDynamicsInternal& a = cars[i];
            CarDynamicsInternal& b = cars[j];
            if (a.inPitCorridor != b.inPitCorridor) continue;

            const Vec3 delta = b.pos - a.pos;
            if (std::abs(delta.y) > std::max(a.height, b.height) + 1.5f) continue;

            const float distXZ = std::sqrt(delta.x * delta.x + delta.z * delta.z);
            if (distXZ > 100.0f) continue;

            // Project b into a's local frame (forward = -Z local, right = +X local)
            Vec3 aFwd, aRight, aUp;
            Vec3 bFwd, bRight, bUp;
            computeBasisFromEuler(a.pitchRad, a.rollRad, a.yawRad, aFwd, aRight, aUp);
            computeBasisFromEuler(b.pitchRad, b.rollRad, b.yawRad, bFwd, bRight, bUp);

            const float ax = delta.dot(aFwd);
            const float ay = delta.dot(aRight);
            const float bx = (-delta).dot(bFwd);
            const float by = (-delta).dot(bRight);

            // Proximity radar zones & threat within 20m (car_proximity.c:121-244)
            if (distXZ <= 20.0f) {
                const Vec3 dv = b.vel - a.vel;
                auto markZones = [](CarDynamicsInternal& self, float lx, float ly,
                                    float sFront, float sRear, float sHw,
                                    float oFront, float oRear, float oHw, const Vec3& sFwd, const Vec3& relV) {
                    if (lx > oRear + sFront) {
                        if (ly < -(sHw + oHw) * 0.5f) self.ai.zones[1] = 2;
                        else if (ly > (sHw + oHw) * 0.5f) self.ai.zones[2] = 2;
                        else {
                            self.ai.zones[0] = 2;
                            self.ai.zones[(ly > 0.0f) ? 2 : 1] = 1;
                        }
                    } else if (lx < -(oFront + sRear)) {
                        if (ly < -(sHw + oHw) * 0.5f) self.ai.zones[5] = 2;
                        else if (ly > (sHw + oHw) * 0.5f) self.ai.zones[6] = 2;
                        else {
                            self.ai.zones[7] = 2;
                            self.ai.zones[(ly > 0.0f) ? 6 : 5] = 1;
                        }
                    } else if (ly < 0.0f) {
                        self.ai.zones[3] = 2;
                        self.ai.zones[(lx > 0.0f) ? 1 : 5] = 1;
                    } else {
                        self.ai.zones[4] = 2;
                        self.ai.zones[(lx > 0.0f) ? 2 : 6] = 1;
                    }

                    const float gap = lx - oRear - sFront;
                    if (lx > (oRear + sFront) * 0.5f && std::abs(ly) < (sHw + oHw)) {
                        if (gap <= 0.0f) {
                            self.ai.zones[0] = 2;
                            self.ai.threat = std::max(self.ai.threat, 1.0f);
                        } else {
                            const float rvx = relV.dot(sFwd);
                            if (rvx < -10.0f) {
                                self.ai.threat = std::max(self.ai.threat, 1.0f);
                            } else if (rvx < -0.28f && (gap / (-rvx)) < 3.0f) {
                                self.ai.threat = std::max(self.ai.threat, 0.5f);
                            } else if (gap < 1.5f) {
                                self.ai.threat = std::max(self.ai.threat, 0.35f);
                            }
                        }
                    }
                };

                markZones(a, ax, ay, a.frontLen, a.rearLen, a.halfWidth,
                          b.frontLen, b.rearLen, b.halfWidth, aFwd, dv);
                markZones(b, bx, by, b.frontLen, b.rearLen, b.halfWidth,
                          a.frontLen, a.rearLen, a.halfWidth, bFwd, -dv);
            }

            // Slipstream wake geometry (car_proximity.c:246-264)
            if (b.fwdSpeedMps > kSlipstreamTriggerMps && bx < 0.0f && bx > -b.fwdSpeedMps &&
                std::abs(by) < b.halfWidth) {
                a.slipstreamIn = clampf(a.slipstreamIn + (bx + b.fwdSpeedMps) / b.fwdSpeedMps, 0.0f, 1.0f);
            }
            if (a.fwdSpeedMps > kSlipstreamTriggerMps && ax < 0.0f && ax > -a.fwdSpeedMps &&
                std::abs(ay) < a.halfWidth) {
                b.slipstreamIn = clampf(b.slipstreamIn + (ax + a.fwdSpeedMps) / a.fwdSpeedMps, 0.0f, 1.0f);
            }

            // OBB corner-in-box check for car-to-car collision & separation
            if (distXZ > (a.frontLen + a.rearLen + b.frontLen + b.rearLen)) continue;

            auto checkCornersInOther = [](const CarDynamicsInternal& target, const CarDynamicsInternal& other,
                                          const Vec3& tFwd, const Vec3& tRight, Vec2& outNormal, float& outPen) -> bool {
                const float front = target.frontLen * (15.0f / 16.0f);
                const float rear = target.rearLen * (15.0f / 16.0f);
                const float hw = target.halfWidth * (15.0f / 16.0f);
                bool hit = false;
                float bestPen = 0.0f;
                Vec2 bestN{0.0f, 0.0f};
                for (int c = 0; c < 4; ++c) {
                    const Vec2 rel = other.curCornersXZ[c] - Vec2{target.pos.x, target.pos.z};
                    const float lx = rel.x * tRight.x + rel.y * tRight.z;
                    const float lz = rel.x * tFwd.x + rel.y * tFwd.z;
                    if (lx > -hw && lx < hw && lz > -rear && lz < front) {
                        hit = true;
                        const float dxPen = std::min(hw - lx, hw + lx);
                        const float dzPen = std::min(front - lz, rear + lz);
                        if (dxPen < dzPen) {
                            if (dxPen > bestPen) {
                                bestPen = dxPen;
                                const float s = (lx >= 0.0f) ? 1.0f : -1.0f;
                                bestN = {tRight.x * s, tRight.z * s};
                            }
                        } else {
                            if (dzPen > bestPen) {
                                bestPen = dzPen;
                                const float s = (lz >= 0.0f) ? 1.0f : -1.0f;
                                bestN = {tFwd.x * s, tFwd.z * s};
                            }
                        }
                    }
                }
                if (hit) {
                    outNormal = bestN;
                    outPen = bestPen;
                }
                return hit;
            };

            Vec2 norm{0.0f, 0.0f};
            float pen = 0.0f;
            bool collided = checkCornersInOther(a, b, aFwd, aRight, norm, pen);
            if (!collided) {
                Vec2 normB{0.0f, 0.0f};
                if (checkCornersInOther(b, a, bFwd, bRight, normB, pen)) {
                    norm = normB * -1.0f;
                    collided = true;
                }
            }

            if (collided && norm.dot(norm) > 0.1f) {
                norm = norm * (1.0f / norm.length());
                // Mass-weighted normal momentum exchange + 5 km/h minimum rebound (car_collision_resolve.c)
                const float vAn = a.vel.x * norm.x + a.vel.z * norm.y;
                const float vBn = b.vel.x * norm.x + b.vel.z * norm.y;
                const float relNormal = vAn - vBn;
                if (relNormal > 0.0f) {
                    const float totalM = a.massKg + b.massKg;
                    const float wA = b.massKg / totalM;
                    const float wB = a.massKg / totalM;
                    const float bounce = std::min(0.60f, kMinCollisionBounceMps * 0.45f);
                    const float impulseSpeed = relNormal * 1.05f + bounce;
                    a.vel.x -= norm.x * (impulseSpeed * wA);
                    a.vel.z -= norm.y * (impulseSpeed * wA);
                    b.vel.x += norm.x * (impulseSpeed * wB);
                    b.vel.z += norm.y * (impulseSpeed * wB);

                    const float impNorm = clampf(relNormal / 25.0f, 0.05f, 1.0f);
                    if (impNorm > a.impactRaw) { a.impactRaw = impNorm; a.impactTimer = 0.2f; }
                    if (impNorm > b.impactRaw) { b.impactRaw = impNorm; b.impactTimer = 0.2f; }
                }

                // Clean positional penetration push-out without explosive impulse spikes
                const float sepDist = clampf(pen * 0.5f, 0.01f, 0.30f);
                a.pos.x -= norm.x * sepDist;
                a.pos.z -= norm.y * sepDist;
                b.pos.x += norm.x * sepDist;
                b.pos.z += norm.y * sepDist;
            }
        }
    }
}

}  // namespace turismo::phys_detail
