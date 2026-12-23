#include "physics_internal.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace turismo {

using namespace phys_detail;

namespace {

float extractYawFromQuat(const Quat& q) {
    const Vec3 fwd = q.normalized().rotate({0.0f, 0.0f, -1.0f});
    if (fwd.x * fwd.x + fwd.z * fwd.z < 1e-6f) return 0.0f;
    return std::atan2(-fwd.x, -fwd.z);
}

void sanitizeCarState(CarDynamicsInternal& car) {
    auto fixVec = [](Vec3& v, const Vec3& fb) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
            v = fb;
        }
    };
    fixVec(car.pos, {0.0f, car.cgHeight, 0.0f});
    fixVec(car.vel, {0.0f, 0.0f, 0.0f});
    car.yawRad = wrapAngleRad(car.yawRad);
    car.pitchRad = clampf(car.pitchRad, -kMaxPitchRollRad, kMaxPitchRollRad);
    car.rollRad = clampf(car.rollRad, -kMaxPitchRollRad, kMaxPitchRollRad);
    car.yawVelRad = clampf(car.yawVelRad, -10.0f, 10.0f);
    car.pitchVelRad = clampf(car.pitchVelRad, -10.0f, 10.0f);
    car.rollVelRad = clampf(car.rollVelRad, -10.0f, 10.0f);
    car.fwdSpeedMps = safeFinite(car.fwdSpeedMps);
    car.sideSpeedMps = safeFinite(car.sideSpeedMps);
    car.engineRpm = clampf(car.engineRpm, 0.0f, car.engine.maxRpm + 500.0f);
    for (int i = 0; i < 2; ++i) {
        car.axleSpeedMps[i] = clampf(car.axleSpeedMps[i], -160.0f, 160.0f);
    }
}

}  // namespace

struct PhysicsWorld::Impl {
    CourseModel courseCollisionData;
    CourseSpatialIndex spatial;
    std::vector<CarDynamicsInternal> cars;
    uint8_t playerSlot = 0;
    bool playerAutopilot = false;
    double raceClockSec = 0.0;
};

PhysicsWorld::PhysicsWorld() : impl_(std::make_unique<Impl>()) {}
PhysicsWorld::~PhysicsWorld() = default;
PhysicsWorld::PhysicsWorld(PhysicsWorld&&) noexcept = default;
PhysicsWorld& PhysicsWorld::operator=(PhysicsWorld&&) noexcept = default;

void PhysicsWorld::setPlayerAutopilot(bool enabled) {
    impl_->playerAutopilot = enabled;
}

bool PhysicsWorld::isPlayerAutopilot() const {
    return impl_->playerAutopilot;
}

void PhysicsWorld::reset(const CourseModel& course,
                         const std::vector<CarSpecInfo>& cars,
                         uint8_t playerSlot) {
    impl_->cars.clear();
    impl_->playerSlot = playerSlot;
    impl_->raceClockSec = 0.0;

    // Copy only physics/collision/spline fields (skip heavy render meshes/textures)
    CourseModel& c = impl_->courseCollisionData;
    c = CourseModel{};
    c.summary = course.summary;
    c.sectors = course.sectors;
    c.collisionTris = course.collisionTris;
    c.walls = course.walls;
    c.racingLines = course.racingLines;
    c.gridPoses = course.gridPoses;
    c.gridCount = course.gridCount;
    c.gapDistancesMeters = course.gapDistancesMeters;
    c.lapLengthMeters = (course.lapLengthMeters > 1.0f) ? course.lapLengthMeters : course.summary.lengthMeters;

    impl_->spatial.build(c);

    // Detect if grid poses are all uninitialized at origin (common in unit tests)
    bool hasDistinctGrid = false;
    for (size_t i = 1; i < cars.size() && i < 16; ++i) {
        if ((c.gridPoses[i].position - c.gridPoses[0].position).lengthSq() > 0.25f) {
            hasDistinctGrid = true;
            break;
        }
    }
    const bool zeroOriginGrid = !hasDistinctGrid && c.gridPoses[0].position.lengthSq() < 0.01f;

    impl_->cars.resize(cars.size());
    for (size_t i = 0; i < cars.size(); ++i) {
        CarDynamicsInternal& car = impl_->cars[i];
        initCarDynamics(car, cars[i], static_cast<uint8_t>(i), i == playerSlot);

        Pose spawnPose;
        if (i < 16 && (!zeroOriginGrid || i == 0)) {
            spawnPose = c.gridPoses[i];
        }
        if (zeroOriginGrid && i > 0) {
            const float row = static_cast<float>(i / 2);
            const float col = (i % 2 == 0) ? -1.8f : 1.8f;
            spawnPose.position = {col, 0.0f, row * 6.5f};
            spawnPose.orientation = Quat::identity();
        }

        car.yawRad = extractYawFromQuat(spawnPose.orientation);
        car.pos = {spawnPose.position.x, spawnPose.position.y + car.cgHeight, spawnPose.position.z};
        car.prevPosXZ = {car.pos.x, car.pos.z};

        if (!c.collisionTris.empty()) {
            const SurfaceQueryResult surf = impl_->spatial.querySurface(c, car.pos + Vec3{0.0f, 1.0f, 0.0f}, 0);
            if (surf.hit) {
                car.pos.y = surf.groundHeightMeters + car.cgHeight;
                car.currentSector = surf.sectorIndex;
                for (int w = 0; w < 4; ++w) {
                    car.wheels[w].groundHeight = surf.groundHeightMeters;
                }
            }
        }
        updateWheelContacts(car, c, impl_->spatial);
        car.currentSector = updateCourseSector(c, car.currentSector, car.pos);
        car.lapDistanceMeters = computeCourseDistance(c, car.currentSector, car.pos);
        car.prevLapDistanceMeters = car.lapDistanceMeters;
        updateCarCornersXZ(car);
        car.prevCornersXZ = car.curCornersXZ;

        initAiDriver(car, c);
        updateCarBodyPoseAndTelemetry(car, kPhysicsDt);
        car.exportedState.prevBodyPose = car.exportedState.bodyPose;
        for (int w = 0; w < 4; ++w) {
            car.exportedState.prevWheelPoses[w] = car.exportedState.wheels[w].worldPose;
        }
    }
}

void PhysicsWorld::step(float dtSec, const CarControlInput& playerInput) {
    if (impl_->cars.empty()) return;

    const float dt = clampf(dtSec, 1e-4f, 0.05f);
    const bool gridHold = playerInput.gridHold;
    if (!gridHold) {
        impl_->raceClockSec += static_cast<double>(dt);
    }

    const CourseModel& course = impl_->courseCollisionData;
    const size_t n = impl_->cars.size();

    // Save previous poses for 90/120Hz VR render interpolation
    std::vector<Vec3> gridPos(n);
    std::vector<float> gridYaw(n);
    for (size_t i = 0; i < n; ++i) {
        CarDynamicsInternal& car = impl_->cars[i];
        gridPos[i] = car.pos;
        gridYaw[i] = car.yawRad;
        car.exportedState.prevBodyPose = car.exportedState.bodyPose;
        for (int w = 0; w < 4; ++w) {
            car.exportedState.prevWheelPoses[w] = car.exportedState.wheels[w].worldPose;
        }
    }

    // Pass 1: Aerodynamics, wheel loads & slip angles, controls, engine & dynamics
    for (size_t i = 0; i < n; ++i) {
        CarDynamicsInternal& car = impl_->cars[i];
        updateCarAerodynamics(car, dt);
        updateWheelLoadsAndSlipAngles(car);

        CarControlInput effectiveInput = playerInput;
        bool isAuto = playerInput.autoTransmission;
        if (i != impl_->playerSlot || impl_->playerAutopilot) {
            if (gridHold) {
                effectiveInput = CarControlInput{};
                effectiveInput.throttle = (i == impl_->playerSlot && impl_->playerAutopilot) ? 0.55f : 0.0f;
                effectiveInput.brake = 1.0f;
                effectiveInput.gridHold = true;
                car.ai.graceTimerSec = 1.5f;
            } else {
                effectiveInput = computeAiControl(car, course, impl_->spatial, dt);
            }
            effectiveInput.stabilityControlEnabled = (i == impl_->playerSlot && impl_->playerAutopilot);
            isAuto = true;
        }
        applyPlayerControlsAndAssists(car, effectiveInput, dt);

        if (gridHold) {
            // Keep clutch disengaged on grid so player can rev engine freely while car stays locked
            car.clutchState = 0;
        }

        float fDriveN = 0.0f, rDriveN = 0.0f, fBrakeN = 0.0f, rBrakeN = 0.0f;
        evalCarEngineAndClutch(car, dt, fDriveN, rDriveN, fBrakeN, rBrakeN);
        stepDrivetrainHalfSteps(car, dt, fDriveN, rDriveN, fBrakeN, rBrakeN);
        updateGearboxAndClutch(car, effectiveInput, isAuto, dt);
        updateTireWear(car, dt);

        if (gridHold) {
            car.vel.x = 0.0f;
            car.vel.z = 0.0f;
            car.fwdSpeedMps = 0.0f;
            car.sideSpeedMps = 0.0f;
            car.fwdAccelMps2 = 0.0f;
            car.latAccelMps2 = 0.0f;
            car.yawVelRad = 0.0f;
            car.axleSpeedMps = {0.0f, 0.0f};
        }
    }

    // Pass 2: Wall & car-to-car collisions, proximity & slipstream
    if (!gridHold) {
        stepCarCollisions(impl_->cars, course, impl_->spatial, dt);
    }

    // Pass 3: 4-wheel surface queries
    for (auto& car : impl_->cars) {
        updateWheelContacts(car, course, impl_->spatial);
    }

    // Pass 4: Suspension, dampers, ARBs, pitch/roll/heave & position integration
    updateCarSuspensions(impl_->cars, dt);

    // Pass 5: Body pose, telemetry, lap progress, standings & NaN guard
    const float lapLen = course.lapLengthMeters;
    for (size_t i = 0; i < n; ++i) {
        CarDynamicsInternal& car = impl_->cars[i];
        if (gridHold) {
            car.pos.x = gridPos[i].x;
            car.pos.z = gridPos[i].z;
            car.yawRad = gridYaw[i];
            car.vel.x = 0.0f;
            car.vel.z = 0.0f;
            car.yawVelRad = 0.0f;
        }
        sanitizeCarState(car);
        updateCarBodyPoseAndTelemetry(car, dt);

        car.totalRaceTimeSec = impl_->raceClockSec;
        if (!gridHold) {
            car.currentLapTimeSec += static_cast<double>(dt);
        }

        if (lapLen > 10.0f && !course.sectors.empty()) {
            car.prevLapDistanceMeters = car.lapDistanceMeters;
            car.lapDistanceMeters = computeCourseDistance(course, car.currentSector, car.pos);
            const float deltaDist = car.lapDistanceMeters - car.prevLapDistanceMeters;
            // Forward start/finish line crossing
            if (deltaDist < -lapLen * 0.5f) {
                if (car.reverseLapFlag) {
                    car.reverseLapFlag = false;
                } else {
                    if (car.currentLap >= 1 && car.currentLapTimeSec > 5.0) {
                        if (car.bestLapTimeSec <= 0.0 || car.currentLapTimeSec < car.bestLapTimeSec) {
                            car.bestLapTimeSec = car.currentLapTimeSec;
                        }
                    }
                    car.currentLap++;
                    car.effectiveLap++;
                    car.currentLapTimeSec = 0.0;
                }
            } else if (deltaDist > lapLen * 0.5f) {
                // Backward start/finish crossing (anti-reverse lap guard)
                car.reverseLapFlag = true;
                car.effectiveLap--;
            }
        }
        car.exportedState.currentSector = car.currentSector;
        car.exportedState.lapDistanceMeters = car.lapDistanceMeters;
        car.exportedState.currentLap = car.currentLap;
        car.exportedState.currentLapTimeSec = car.currentLapTimeSec;
        car.exportedState.bestLapTimeSec = car.bestLapTimeSec;
        car.exportedState.totalRaceTimeSec = car.totalRaceTimeSec;
    }

    // Standings sort (race_standings_update)
    std::vector<size_t> order(n);
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const auto& ca = impl_->cars[a];
        const auto& cb = impl_->cars[b];
        if (ca.effectiveLap != cb.effectiveLap) return ca.effectiveLap > cb.effectiveLap;
        return ca.lapDistanceMeters > cb.lapDistanceMeters;
    });
    for (size_t r = 0; r < n; ++r) {
        impl_->cars[order[r]].rank = static_cast<int32_t>(r + 1);
        impl_->cars[order[r]].exportedState.rank = static_cast<int32_t>(r + 1);
    }

    // GT1 single-player AI catch-up (step_race_physics.c:57-62, car_update_time_step.c:30-82,
    // AI_RUBBERBAND_SPEED_SCALE mode): compare each AI car against its adjacent car toward player.
    size_t playerRankIdx = 0;
    bool hasPlayer = false;
    for (size_t r = 0; r < n; ++r) {
        if (order[r] == impl_->playerSlot) {
            playerRankIdx = r;
            hasPlayer = true;
            break;
        }
    }
    if (gridHold || n <= 1 || lapLen <= 10.0f || !hasPlayer) {
        for (size_t i = 0; i < impl_->cars.size(); ++i) {
            impl_->cars[i].ai.catchupSpeedScale =
                (i == impl_->playerSlot && impl_->playerAutopilot) ? 1.08f : 1.0f;
        }
    } else {
        const float slew = std::min(1.0f, dt * 1.5f);
        for (size_t r = 0; r < n; ++r) {
            if (r == playerRankIdx) {
                impl_->cars[order[r]].ai.catchupSpeedScale = impl_->playerAutopilot ? 1.08f : 1.0f;
                continue;
            }
            auto& car = impl_->cars[order[r]];
            if (car.finished) {
                car.ai.catchupSpeedScale = 1.0f;
                continue;
            }
            const size_t neighbourIdx = (r < playerRankIdx) ? order[r + 1] : order[r - 1];
            const auto& neighbour = impl_->cars[neighbourIdx];
            const float gapMeters =
                static_cast<float>(neighbour.effectiveLap - car.effectiveLap) * lapLen +
                (neighbour.lapDistanceMeters - car.lapDistanceMeters);
            float targetScale = 1.0f;
            if (gapMeters > 50.0f) {
                targetScale = 1.0f + 0.10f * clampf((gapMeters - 50.0f) / 50.0f, 0.0f, 1.0f);
            } else if (gapMeters < -10.0f) {
                targetScale = 1.0f - 0.10f * clampf((-gapMeters - 10.0f) / 40.0f, 0.0f, 1.0f);
            }
            car.ai.catchupSpeedScale += (targetScale - car.ai.catchupSpeedScale) * slew;
        }
    }
}

SurfaceQueryResult PhysicsWorld::querySurface(const Vec3& worldPos, uint16_t hintSector) const {
    return impl_->spatial.querySurface(impl_->courseCollisionData, worldPos, hintSector);
}

WallHitResult PhysicsWorld::probeWallSweep(const Vec2& prevPosXZ,
                                           const Vec2& curPosXZ,
                                           uint16_t hintSector) const {
    return impl_->spatial.probeWallSweep(impl_->courseCollisionData, prevPosXZ, curPosXZ, hintSector);
}

uint32_t PhysicsWorld::carCount() const {
    return static_cast<uint32_t>(impl_->cars.size());
}

const CarPhysicsState& PhysicsWorld::car(uint32_t index) const {
    return impl_->cars.at(index).exportedState;
}

CarPhysicsState& PhysicsWorld::carMutable(uint32_t index) {
    return impl_->cars.at(index).exportedState;
}

Pose PhysicsWorld::interpolatedBodyPose(uint32_t index, float alpha) const {
    const CarPhysicsState& s = impl_->cars.at(index).exportedState;
    return Pose::lerp(s.prevBodyPose, s.bodyPose, clampf(alpha, 0.0f, 1.0f));
}

Pose PhysicsWorld::interpolatedWheelPose(uint32_t index, uint32_t wheelIdx, float alpha) const {
    const CarPhysicsState& s = impl_->cars.at(index).exportedState;
    const uint32_t w = std::min<uint32_t>(wheelIdx, 3);
    return Pose::lerp(s.prevWheelPoses[w], s.wheels[w].worldPose, clampf(alpha, 0.0f, 1.0f));
}

}  // namespace turismo
