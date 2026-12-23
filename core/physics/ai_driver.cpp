#include "physics_internal.hpp"

#include <algorithm>
#include <cmath>

namespace turismo::phys_detail {

namespace {

struct SampledTarget {
    Vec3 pos;
    Vec3 tangent{0.0f, 0.0f, -1.0f};
    float immediateTargetSpeedMps = 80.0f;
    float minUpcomingSpeedMps = 45.0f;
    float distToSlowestM = 100.0f;
    size_t nearestIdx = 0;
    bool valid = false;
};

SampledTarget sampleCourseLine(const CourseModel& course,
                               const CarDynamicsInternal& car,
                               const Vec3& carFwd,
                               uint8_t lineIdx,
                               float lookaheadMeters) {
    SampledTarget out;

    if (lineIdx < course.racingLines.size() && !course.racingLines[lineIdx].empty()) {
        const auto& line = course.racingLines[lineIdx];
        const size_t n = line.size();
        if (n == 1) {
            out.pos = line[0].pos;
            out.tangent = line[0].tangent;
            out.immediateTargetSpeedMps = line[0].targetSpeedMps;
            out.minUpcomingSpeedMps = line[0].targetSpeedMps;
            out.nearestIdx = 0;
            out.valid = true;
            return out;
        }

        // Find nearest waypoint by closest XZ Euclidean distance to car.pos,
        // preferring forward-aligned tangents so hairpin switchbacks don't alias.
        size_t startIdx = car.ai.waypointIdx % n;
        float bestForwardD2 = 1e18f;
        size_t bestForwardIdx = 0;
        bool foundForward = false;

        float bestAnyD2 = 1e18f;
        size_t bestAnyIdx = 0;

        for (size_t k = 0; k < n; ++k) {
            const float dx = line[k].pos.x - car.pos.x;
            const float dz = line[k].pos.z - car.pos.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 < bestAnyD2) {
                bestAnyD2 = d2;
                bestAnyIdx = k;
            }
            const Vec3 wpTan = line[k].tangent;
            const float fwdDot = wpTan.x * carFwd.x + wpTan.z * carFwd.z;
            if (fwdDot > -0.3f && d2 < bestForwardD2) {
                bestForwardD2 = d2;
                bestForwardIdx = k;
                foundForward = true;
            }
        }
        startIdx = foundForward ? bestForwardIdx : bestAnyIdx;
        out.nearestIdx = startIdx;

        // Walk forward along line by lookaheadMeters
        float accum = 0.0f;
        size_t idx = startIdx;
        out.pos = line[idx].pos;
        out.tangent = line[idx].tangent;

        for (size_t step = 0; step < n; ++step) {
            const size_t next = (idx + 1) % n;
            const Vec3 seg = line[next].pos - line[idx].pos;
            const float segLen = std::sqrt(seg.x * seg.x + seg.z * seg.z);
            if (accum + segLen >= lookaheadMeters && segLen > 1e-4f) {
                const float t = (lookaheadMeters - accum) / segLen;
                out.pos = line[idx].pos + seg * t;
                out.tangent = seg / std::max(1e-4f, seg.length());
                break;
            }
            accum += segLen;
            idx = next;
            out.pos = line[idx].pos;
            if (segLen > 1e-4f) out.tangent = seg / std::max(1e-4f, seg.length());
        }

        // Scan braking horizon ahead (up to 220m) and immediate corner speed (0..30m)
        const float maxGripAccel = 9.8f * 0.85f * (car.wheels[0].wearGrip + car.wheels[2].wearGrip) * 0.5f;
        float scanAccum = 0.0f;
        size_t scanIdx = startIdx;
        out.immediateTargetSpeedMps = car.topSpeedMps;
        out.minUpcomingSpeedMps = car.topSpeedMps;
        out.distToSlowestM = 220.0f;
        for (size_t step = 0; step < n && scanAccum < 220.0f; ++step) {
            const auto& wp = line[scanIdx];
            const size_t next = (scanIdx + 1) % n;
            const size_t prev = (scanIdx + n - 1) % n;

            float curvature = std::abs(wp.curvature);
            if (curvature < 1e-4f) {
                const Vec3 d0{wp.pos.x - line[prev].pos.x, 0.0f, wp.pos.z - line[prev].pos.z};
                const Vec3 d1{line[next].pos.x - wp.pos.x, 0.0f, line[next].pos.z - wp.pos.z};
                const float l0 = std::sqrt(d0.x * d0.x + d0.z * d0.z);
                const float l1 = std::sqrt(d1.x * d1.x + d1.z * d1.z);
                if (l0 > 0.5f && l1 > 0.5f) {
                    const float cosA = clampf((d0.x * d1.x + d0.z * d1.z) / (l0 * l1), -1.0f, 1.0f);
                    const float dAng = std::acos(cosA);
                    curvature = dAng / (0.5f * (l0 + l1));
                }
            }

            float cornerV = (wp.targetSpeedMps > 1.0f) ? wp.targetSpeedMps : car.topSpeedMps;
            if (curvature > 5e-4f) {
                const float r = 1.0f / curvature;
                const float bankTerm = std::max(0.55f, 1.0f - std::abs(std::sin(wp.bankingRad)));
                const float physCornerV = std::sqrt(std::max(1.0f, r * maxGripAccel / bankTerm));
                cornerV = std::min(cornerV, physCornerV);
            }
            cornerV = clampf(cornerV, 8.0f, car.topSpeedMps);
            if (scanAccum < 30.0f) {
                out.immediateTargetSpeedMps = std::min(out.immediateTargetSpeedMps, cornerV);
            }
            if (cornerV < out.minUpcomingSpeedMps) {
                out.minUpcomingSpeedMps = cornerV;
                out.distToSlowestM = scanAccum;
            }
            const Vec3 seg = line[next].pos - wp.pos;
            scanAccum += std::sqrt(seg.x * seg.x + seg.z * seg.z);
            scanIdx = next;
        }
        out.valid = true;
        return out;
    }

    // Fallback: derive racing line from CourseSector centers
    if (!course.sectors.empty()) {
        const size_t n = course.sectors.size();
        uint16_t sec = (car.currentSector < n) ? car.currentSector : 0;
        float accum = 0.0f;
        for (size_t step = 0; step < n && accum < lookaheadMeters; ++step) {
            const uint16_t next = (course.sectors[sec].nextIndex < n) ? course.sectors[sec].nextIndex : 0;
            accum += (course.sectors[next].center - course.sectors[sec].center).length();
            sec = next;
        }
        out.pos = course.sectors[sec].center;
        out.tangent = course.sectors[sec].normal;
        out.immediateTargetSpeedMps = car.topSpeedMps * 0.85f;
        out.minUpcomingSpeedMps = car.topSpeedMps * 0.85f;
        out.distToSlowestM = 80.0f;
        out.nearestIdx = sec;
        out.valid = true;
    }
    return out;
}

}  // namespace

void initAiDriver(CarDynamicsInternal& car, const CourseModel& course) {
    car.ai = AiDriverInternal{};
    const size_t usableRaceLines = std::min<size_t>(course.racingLines.size(), 3);
    // Spread starting grid slots across available racing lines so AI cars don't funnel into each other off the line
    if (usableRaceLines >= 3 && !course.racingLines[1].empty() && !course.racingLines[2].empty()) {
        car.ai.activeLine = static_cast<uint8_t>((car.exportedState.slotIndex % 2 == 0) ? 2 : 1);
    } else {
        car.ai.activeLine = 0;
    }
    car.ai.graceTimerSec = 1.5f;  // smooth start grace (1.5s)
    if (car.ai.activeLine < course.racingLines.size() && !course.racingLines[car.ai.activeLine].empty()) {
        const auto& line = course.racingLines[car.ai.activeLine];
        float bestD2 = 1e18f;
        for (size_t i = 0; i < line.size(); ++i) {
            const float dx = line[i].pos.x - car.pos.x;
            const float dz = line[i].pos.z - car.pos.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 < bestD2) {
                bestD2 = d2;
                car.ai.waypointIdx = static_cast<uint16_t>(i);
            }
        }
    }
}

CarControlInput computeAiControl(CarDynamicsInternal& car,
                                 const CourseModel& course,
                                 const CourseSpatialIndex& spatial,
                                 float dt) {
    CarControlInput cmd;
    cmd.autoTransmission = true;
    cmd.absEnabled = true;
    cmd.tcsEnabled = true;

    if (car.ai.graceTimerSec > 0.0f) {
        car.ai.graceTimerSec = std::max(0.0f, car.ai.graceTimerSec - dt);
    }

    Vec3 fwdAxis, rightAxis, upAxis;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);

    const float absSpeed = std::abs(car.fwdSpeedMps);
    const float lookahead = clampf(12.0f + absSpeed * 0.48f, 12.0f, 44.0f);

    // Overtaking / obstacle avoidance line selection (ai_drive_race.c:535-583)
    const size_t usableRaceLines = std::min<size_t>(course.racingLines.size(), 3);
    auto nearestLateralOffset = [&](uint8_t lIdx) -> float {
        const auto& l = course.racingLines[lIdx];
        float bestD2 = 1e18f;
        size_t bestI = 0;
        for (size_t k = 0; k < l.size(); ++k) {
            const float dx = l[k].pos.x - car.pos.x;
            const float dz = l[k].pos.z - car.pos.z;
            const float d2 = dx * dx + dz * dz;
            if (d2 < bestD2) {
                bestD2 = d2;
                bestI = k;
            }
        }
        const Vec3 delta = l[bestI].pos - car.pos;
        return delta.x * rightAxis.x + delta.z * rightAxis.z;
    };

    const bool sideBlockedL = (car.ai.zones[3] != 0 || car.ai.zones[5] != 0);
    const bool sideBlockedR = (car.ai.zones[4] != 0 || car.ai.zones[6] != 0);
    const bool frontBlocked = (car.ai.threat > 0.15f || car.ai.zones[0] != 0);

    if (frontBlocked) {
        if (usableRaceLines >= 3 && !course.racingLines[1].empty() && !course.racingLines[2].empty()) {
            const float lat1 = nearestLateralOffset(1);
            const float lat2 = nearestLateralOffset(2);
            const uint8_t leftLine = (lat1 <= lat2) ? 1 : 2;
            const uint8_t rightLine = (leftLine == 1) ? 2 : 1;
            const bool canGoLeft = (car.ai.zones[1] == 0 && car.ai.zones[3] == 0 && car.ai.zones[5] == 0);
            const bool canGoRight = (car.ai.zones[2] == 0 && car.ai.zones[4] == 0 && car.ai.zones[6] == 0);
            if (canGoLeft && car.ai.activeLine != leftLine &&
                (!canGoRight || car.ai.activeLine == rightLine ||
                 std::abs(nearestLateralOffset(leftLine)) <= std::abs(nearestLateralOffset(rightLine)))) {
                car.ai.activeLine = leftLine;
            } else if (canGoRight && car.ai.activeLine != rightLine) {
                car.ai.activeLine = rightLine;
            } else if (car.ai.activeLine != 0 && !sideBlockedL && !sideBlockedR) {
                car.ai.activeLine = 0;
            } else if (car.ai.zones[1] == 0 && car.ai.zones[3] == 0 && car.ai.activeLine != leftLine) {
                car.ai.activeLine = leftLine;
            } else if (car.ai.zones[2] == 0 && car.ai.zones[4] == 0 && car.ai.activeLine != rightLine) {
                car.ai.activeLine = rightLine;
            }
        } else {
            const float targetOffset = (car.ai.zones[1] == 0 && !sideBlockedL) ? -2.2f : 2.2f;
            car.ai.laneOffsetMeters += clampf(targetOffset - car.ai.laneOffsetMeters, -2.2f * dt, 2.2f * dt);
        }
    } else if (sideBlockedL && !sideBlockedR) {
        car.ai.laneOffsetMeters += clampf(1.5f - car.ai.laneOffsetMeters, -2.0f * dt, 2.0f * dt);
    } else if (sideBlockedR && !sideBlockedL) {
        car.ai.laneOffsetMeters += clampf(-1.5f - car.ai.laneOffsetMeters, -2.0f * dt, 2.0f * dt);
    } else if (car.ai.graceTimerSec <= 0.0f &&
               car.totalRaceTimeSec > 1.8 + 0.45 * static_cast<double>(car.exportedState.slotIndex) &&
               car.ai.zones[0] == 0 && car.ai.zones[1] == 0 && car.ai.zones[2] == 0 &&
               car.ai.zones[7] == 0 && !sideBlockedL && !sideBlockedR) {
        car.ai.activeLine = 0;
        car.ai.laneOffsetMeters += clampf(-car.ai.laneOffsetMeters, -1.4f * dt, 1.4f * dt);
    }

    SampledTarget target = sampleCourseLine(course, car, fwdAxis, car.ai.activeLine, lookahead);
    if (!target.valid) {
        cmd.throttle = 0.8f;
        cmd.steer = 0.0f;
        return cmd;
    }
    const float catchupScale = clampf(car.ai.catchupSpeedScale, 0.88f, 1.12f);
    target.immediateTargetSpeedMps = clampf(target.immediateTargetSpeedMps * catchupScale, 8.0f, car.topSpeedMps * 1.08f);
    target.minUpcomingSpeedMps = clampf(target.minUpcomingSpeedMps * catchupScale, 8.0f, car.topSpeedMps * 1.08f);
    car.ai.waypointIdx = static_cast<uint16_t>(target.nearestIdx);

    // Wall-sweep safety whiskers (~11-24m ahead angled + 2.5m lateral clearance)
    float wallAvoidSteer = 0.0f;
    float wallThrottleCap = 1.0f;
    if (!course.walls.empty()) {
        const Vec2 posXZ{car.pos.x, car.pos.z};
        const Vec2 fwdXZ{fwdAxis.x, fwdAxis.z};
        const Vec2 rightXZ{rightAxis.x, rightAxis.z};
        const float probeDist = clampf(10.0f + absSpeed * 0.35f, 11.0f, 24.0f);

        const Vec2 dirLeft = (fwdXZ * 0.96f - rightXZ * 0.28f);
        const Vec2 dirRight = (fwdXZ * 0.96f + rightXZ * 0.28f);
        const Vec2 dirWideL = (fwdXZ * 0.88f - rightXZ * 0.47f);
        const Vec2 dirWideR = (fwdXZ * 0.88f + rightXZ * 0.47f);
        const WallHitResult hitFL = spatial.probeWallSweep(course, posXZ, posXZ + dirLeft * probeDist, car.currentSector);
        const WallHitResult hitFR = spatial.probeWallSweep(course, posXZ, posXZ + dirRight * probeDist, car.currentSector);
        const WallHitResult hitWL = spatial.probeWallSweep(course, posXZ, posXZ + dirWideL * (probeDist * 0.65f), car.currentSector);
        const WallHitResult hitWR = spatial.probeWallSweep(course, posXZ, posXZ + dirWideR * (probeDist * 0.65f), car.currentSector);
        const WallHitResult hitSideL = spatial.probeWallSweep(course, posXZ, posXZ - rightXZ * 2.5f, car.currentSector);
        const WallHitResult hitSideR = spatial.probeWallSweep(course, posXZ, posXZ + rightXZ * 2.5f, car.currentSector);

        if (hitFL.hit) {
            const float urgency = 1.0f - hitFL.hitFraction;
            wallAvoidSteer += urgency * 0.85f;
            if (hitFL.hitFraction < 0.45f) wallThrottleCap = std::min(wallThrottleCap, 0.55f);
        }
        if (hitFR.hit) {
            const float urgency = 1.0f - hitFR.hitFraction;
            wallAvoidSteer -= urgency * 0.85f;
            if (hitFR.hitFraction < 0.45f) wallThrottleCap = std::min(wallThrottleCap, 0.55f);
        }
        if (hitWL.hit) {
            wallAvoidSteer += (1.0f - hitWL.hitFraction) * 0.60f;
            if (hitWL.hitFraction < 0.35f) wallThrottleCap = std::min(wallThrottleCap, 0.60f);
        }
        if (hitWR.hit) {
            wallAvoidSteer -= (1.0f - hitWR.hitFraction) * 0.60f;
            if (hitWR.hitFraction < 0.35f) wallThrottleCap = std::min(wallThrottleCap, 0.60f);
        }
        if (hitSideL.hit) {
            wallAvoidSteer += (1.0f - hitSideL.hitFraction) * 0.70f;
        }
        if (hitSideR.hit) {
            wallAvoidSteer -= (1.0f - hitSideR.hitFraction) * 0.70f;
        }
    }

    // Offset target point laterally if avoiding traffic on single-line track
    const Vec3 tangNorm = target.tangent.lengthSq() > 1e-4f ? target.tangent.normalized() : fwdAxis;
    const Vec3 lineRight{-tangNorm.z, 0.0f, tangNorm.x};
    const Vec3 aimPoint = target.pos + lineRight * car.ai.laneOffsetMeters;

    const Vec3 toAim{aimPoint.x - car.pos.x, 0.0f, aimPoint.z - car.pos.z};
    const float localRight = toAim.x * rightAxis.x + toAim.z * rightAxis.z;
    const float localFwd = toAim.x * fwdAxis.x + toAim.z * fwdAxis.z;
    const float angleErr = std::atan2(localRight, localFwd);  // + = target is to the right
    const float absAngle = std::abs(angleErr);

    // 3-state spin/wall recovery FSM (only when genuinely spun/blocked at low speed)
    constexpr float k75Deg = kPi * 75.0f / 180.0f;
    constexpr float k35Deg = kPi * 35.0f / 180.0f;
    switch (car.ai.recoveryState) {
        case 0:
            if (absAngle >= k75Deg && absSpeed < 12.0f) car.ai.recoveryState = 1;
            break;
        case 1:
            if (absAngle < k35Deg) {
                car.ai.recoveryState = (car.fwdSpeedMps < 1.0f) ? 2 : 0;
            } else if (absSpeed < 0.6f) {
                car.ai.recoveryState = 2;
            }
            break;
        case 2:
            if (absAngle < k35Deg) {
                car.ai.recoveryState = 0;
            } else if (absAngle >= k75Deg && car.fwdSpeedMps < -4.0f) {
                car.ai.recoveryState = 1;
            }
            break;
    }

    // Smooth start grace (1.5s): steer gently parallel to road tangent without swerving,
    // while still dodging/braking if a car ahead is stationary on the grid.
    if (car.ai.graceTimerSec > 0.0f) {
        const float tangRight = tangNorm.x * rightAxis.x + tangNorm.z * rightAxis.z;
        const float tangFwd = tangNorm.x * fwdAxis.x + tangNorm.z * fwdAxis.z;
        const float tangErr = std::atan2(tangRight, tangFwd);
        const bool dodging = (car.ai.zones[0] != 0 && car.ai.threat >= 0.30f);
        const float steerLim = dodging ? 0.85f : 0.35f;
        cmd.steer = clampf((dodging ? angleErr * 0.90f : tangErr * 0.60f + angleErr * 0.25f) + wallAvoidSteer * 0.5f,
                           -steerLim, steerLim);
        if (car.ai.zones[0] != 0 && car.ai.threat >= 0.90f && absSpeed > 6.0f) {
            cmd.throttle = 0.0f;
            cmd.brake = 0.50f;
        } else {
            cmd.throttle = (car.ai.zones[0] != 0 && car.ai.threat >= 0.50f && absSpeed > 4.0f) ? 0.60f : 1.0f;
            cmd.brake = 0.0f;
        }
        return cmd;
    }

    if (car.ai.recoveryState == 1 && car.fwdSpeedMps >= 0.6f) {
        cmd.steer = clampf(angleErr / 0.5f, -1.0f, 1.0f);
        cmd.throttle = 0.0f;
        cmd.brake = 1.0f;
        return cmd;
    }
    if (car.ai.recoveryState == 2 && absAngle >= k35Deg) {
        cmd.steer = clampf(-angleErr / 0.5f, -1.0f, 1.0f);
        if (car.gear == 0) {
            // Actually apply throttle in Reverse so the car backs out!
            cmd.throttle = 0.70f;
            cmd.brake = 0.0f;
        } else {
            // Brief brake at standstill to engage Reverse gear
            cmd.throttle = 0.0f;
            cmd.brake = 1.0f;
        }
        return cmd;
    }

    // Pure-pursuit yaw-rate steering + slip-angle feedforward + wall avoidance
    const float distSq = std::max(4.0f, toAim.x * toAim.x + toAim.z * toAim.z);
    const float speed2D = std::sqrt(car.vel.x * car.vel.x + car.vel.z * car.vel.z);
    Vec2 velDir{fwdAxis.x, fwdAxis.z};
    if (speed2D > 1.39f) {
        velDir = {car.vel.x / speed2D, car.vel.z / speed2D};
    }
    const float crossRight = velDir.x * toAim.z - velDir.y * toAim.x;
    const float yawRateRightReq = (crossRight * speed2D) / distSq;
    const float curYawRateRight = -car.yawVelRad;
    const float yawErr = yawRateRightReq - curYawRateRight;

    float steerNorm = clampf(yawErr * 0.90f + angleErr * 0.85f + wallAvoidSteer, -1.0f, 1.0f);
    steerNorm = clampf(steerNorm + (car.slipAngleRad[1] * 0.20f), -1.0f, 1.0f);
    cmd.steer = steerNorm;

    // Corner speed & braking calculation:
    // - Use minUpcomingSpeedMps (up to 220m ahead) ONLY for braking when within reqDist!
    // - Use immediateTargetSpeedMps (0..30m) for throttle control so straights stay full throttle!
    const float decelMps2 = 7.0f;
    const float v = std::max(0.0f, car.fwdSpeedMps);
    float targetBrake = 0.0f;
    if (v > target.minUpcomingSpeedMps) {
        const float reqDist = (v * v - target.minUpcomingSpeedMps * target.minUpcomingSpeedMps) / (2.0f * decelMps2);
        if (target.distToSlowestM <= reqDist + 10.0f) {
            targetBrake = clampf((v - target.minUpcomingSpeedMps) / 5.5f, 0.25f, 1.0f);
        }
    }
    if (car.ai.zones[0] != 0 && car.ai.threat >= 0.65f && absSpeed > 6.0f) {
        targetBrake = std::max(targetBrake, 0.60f);
    }

    if (targetBrake > 0.0f) {
        cmd.throttle = 0.0f;
        cmd.brake = targetBrake;
    } else {
        const float speedDiff = target.immediateTargetSpeedMps - v;
        float throttle = clampf(0.85f + speedDiff * 0.25f, 0.0f, wallThrottleCap);
        // Gentle pack traffic pacing: ease off when boxed behind a slower car
        if (car.ai.zones[0] != 0 && car.ai.threat >= 0.20f) {
            throttle = std::min(throttle, (car.ai.threat > 0.45f) ? 0.20f : 0.45f);
        }
        // Modulate throttle smoothly if car is already sliding in a corner
        const float maxSlip = std::max(std::abs(car.slipAngleRad[0]), std::abs(car.slipAngleRad[1]));
        if (maxSlip > 0.18f && absSpeed > 10.0f) {
            throttle *= clampf(1.0f - (maxSlip - 0.18f) * 1.8f, 0.25f, 1.0f);
        }
        // Lift throttle when counter-steering hard on RWD
        if ((steerNorm > 0.1f && car.yawVelRad > 0.35f) ||
            (steerNorm < -0.1f && car.yawVelRad < -0.35f)) {
            throttle *= (1.0f - 0.45f * std::abs(steerNorm));
        }
        cmd.throttle = throttle;
        cmd.brake = 0.0f;
    }

    return cmd;
}

}  // namespace turismo::phys_detail
