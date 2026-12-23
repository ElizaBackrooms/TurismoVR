#include "physics_internal.hpp"

#include <algorithm>
#include <cmath>

namespace turismo::phys_detail {

namespace {

constexpr std::array<float, 8> kSurfaceGripScale = {
    1.00f,  // 0: Asphalt
    0.90f,  // 1: Curb
    0.80f,  // 2: OffTrackDirt
    0.80f,  // 3: DeepGrass
    0.80f,  // 4: Sand
    0.80f,  // 5: OffTrackGravel
    0.80f,  // 6: OffTrackFlat
    1.00f   // 7: Apron
};

constexpr std::array<float, 8> kSurfaceRippleScale = {
    0.00f,  // 0: Asphalt
    0.00f,  // 1: Curb
    0.50f,  // 2: OffTrackDirt
    0.50f,  // 3: DeepGrass
    1.00f,  // 4: Sand
    1.00f,  // 5: OffTrackGravel
    0.00f,  // 6: OffTrackFlat
    0.00f   // 7: Apron
};

float solveWheelSuspension(WheelInternal& w, float comp, const SuspSpecModel& spec,
                           float dt, int& airCount) {
    if (comp > spec.maxComp) {
        w.comp = spec.maxComp;
        w.grounded = false;
        airCount++;
        w.totalLoadN = 0.0f;
        w.damperForce = 0.0f;
        w.springForce = -spec.preload;
        return -spec.preload;
    }

    w.grounded = true;
    const float clamped = std::max(comp, spec.minComp);
    const float vel = (clamped - w.comp) / std::max(1e-4f, dt);
    w.compVel = vel;

    // Linear spring + quadratic bump-stop when compressed past 0 (solve_wheel_suspension.c:39-43)
    float spring = -clamped * spec.kSpring;
    if (clamped < 0.0f) {
        spring += (clamped * clamped) * spec.kBump;
    }

    // 6-regime asymmetric piecewise-linear damper (solve_wheel_suspension.c:44-72)
    float damper = 0.0f;
    if (vel >= spec.dPosSpeed2) {
        damper = -spec.dPosForce2;
    } else if (vel > spec.dPosSpeed1) {
        damper = -spec.dPosForce1 - (vel - spec.dPosSpeed1) * spec.dPosSlope2;
    } else if (vel > 0.0f) {
        damper = -(vel * spec.dPosSlope1);
    } else if (vel <= -spec.dNegSpeed2) {
        damper = spec.dNegForce2;
    } else if (vel < -spec.dNegSpeed1) {
        damper = spec.dNegForce1 - (vel + spec.dNegSpeed1) * spec.dNegSlope2;
    } else if (vel < 0.0f) {
        damper = -(vel * spec.dNegSlope1);
    }

    w.springForce = spring;
    w.comp = clamped;
    w.damperForce = damper;
    const float sum = spring + damper;
    w.totalLoadN = std::max(0.0f, sum + spec.preload);
    return sum;
}

void calcAxleSlipAngle(float fwdSpd, float sideSpd, float& outWeight, float& outAngleRad) {
    // Fades from 0 at <= 1 km/h (0.278 m/s) to 1.0 at >= 10 km/h (2.778 m/s) (calc_slip_angle.c)
    constexpr float kLo = 0.2778f;
    constexpr float kHi = 2.7778f;
    const float speed = std::sqrt(fwdSpd * fwdSpd + sideSpd * sideSpd);
    if (speed >= kHi) {
        outWeight = 1.0f;
    } else if (speed <= kLo) {
        outWeight = 0.0f;
    } else {
        outWeight = (speed - kLo) / (kHi - kLo);
    }
    // Slip angle in OpenXR: atan2(sideSpd, fwdSpd)
    outAngleRad = (outWeight > 0.0f) ? std::atan2(sideSpd, fwdSpd) : 0.0f;
}

}  // namespace

void updateWheelLoadsAndSlipAngles(CarDynamicsInternal& car) {
    for (int i = 0; i < 4; ++i) {
        WheelInternal& w = car.wheels[i];
        const bool isFront = (i < 2);
        const bool isLeft = (i == 0 || i == 2);
        const float staticCamber = isFront ? car.tires.staticCamberF : car.tires.staticCamberR;
        const float effCamber = std::abs(staticCamber + (isLeft ? -car.rollRad : car.rollRad));
        const float camberScale = isFront ? car.tires.camberCurveF.eval(effCamber)
                                          : car.tires.camberCurveR.eval(effCamber);

        float baseLoad = w.totalLoadN;
        if (!car.inPitCorridor) {
            baseLoad *= w.wearGrip;
        }
        const float loadSens = isFront ? car.tires.loadGripCurveF.eval(baseLoad)
                                       : car.tires.loadGripCurveR.eval(baseLoad);
        const uint8_t sIdx = static_cast<uint8_t>(w.surface) & 7;
        w.effectiveGripN = std::max(0.0f, loadSens * camberScale * kSurfaceGripScale[sIdx]);
    }

    // Per-axle side speeds: positive yawVelRad turns nose LEFT (-X),
    // so front axle moves LEFT (-side) and rear axle moves RIGHT (+side)
    car.axleSideSpeedMps[0] = car.sideSpeedMps - car.yawVelRad * car.frontArm;
    car.axleSideSpeedMps[1] = car.sideSpeedMps + car.yawVelRad * car.rearArm;

    calcAxleSlipAngle(car.axleSpeedMps[0], car.axleSideSpeedMps[0], car.slipWeight[0], car.slipAngleRad[0]);
    calcAxleSlipAngle(car.axleSpeedMps[1], car.axleSideSpeedMps[1], car.slipWeight[1], car.slipAngleRad[1]);
}

void updateCarSuspensions(std::vector<CarDynamicsInternal>& cars, float dt) {
    const float invSprung = 1.0f;  // used per-car
    (void)invSprung;

    for (auto& car : cars) {
        Vec3 fwdAxis, rightAxis, upAxis;
        computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);

        const std::array<Vec3, 4> wheelLocalOffsets = {{
            {-car.halfTrack, 0.0f, -car.frontArm},  // 0: FL
            { car.halfTrack, 0.0f, -car.frontArm},  // 1: FR
            {-car.halfTrack, 0.0f,  car.rearArm},   // 2: RL
            { car.halfTrack, 0.0f,  car.rearArm}    // 3: RR
        }};

        std::array<float, 4> suspLen{};
        int airCount = 0;

        for (int k = 0; k < 4; ++k) {
            const SuspSpecModel& spec = (k < 2) ? car.suspF : car.suspR;
            const float tireR = (k < 2) ? car.trans.tireRadius[0] : car.trans.tireRadius[1];
            const Vec3 worldWheelAttach = car.pos
                                        + rightAxis * wheelLocalOffsets[k].x
                                        + fwdAxis * (-wheelLocalOffsets[k].z);
            const float targetGroundY = car.wheels[k].groundHeight + car.wheels[k].rippleHeight;
            // Distance from wheel hub (pos.y + tireR? Note: pos.y is chassis CG/ride height above ground)
            // Keep car.pos.y as chassis center height (ride height ~ cgHeight)
            const float wheelHubY = worldWheelAttach.y - (car.cgHeight - tireR);
            const float clearance = (wheelHubY - tireR) - targetGroundY;
            suspLen[k] = clearance + spec.rideOffset;
        }

        // Solve per-wheel spring & 6-regime damper
        for (int k = 0; k < 4; ++k) {
            const SuspSpecModel& spec = (k < 2) ? car.suspF : car.suspR;
            solveWheelSuspension(car.wheels[k], suspLen[k], spec, dt, airCount);
        }

        // Quadratic anti-roll bars (update_car_suspensions.c:103-126)
        const float diffF = car.wheels[0].comp - car.wheels[1].comp;
        const float arbF = ((diffF >= 0.0f) ? (diffF * diffF) : -(diffF * diffF)) * car.suspF.arbK;
        const float diffR = car.wheels[2].comp - car.wheels[3].comp;
        const float arbR = ((diffR >= 0.0f) ? (diffR * diffR) : -(diffR * diffR)) * car.suspR.arbK;

        // Weight transfer & downforce distribution
        const float lonTransfer = (car.sprungMassKg * car.fwdAccelMps2 * car.cgHeight) / (2.0f * car.wheelbase);
        const float latTransfer = (car.sprungMassKg * (-car.latAccelMps2) * car.cgHeight) / (4.0f * car.halfTrack);

        std::array<float, 4> springF = {
            car.wheels[0].springForce - arbF - 0.5f * car.downforceFN + lonTransfer + latTransfer,
            car.wheels[1].springForce + arbF - 0.5f * car.downforceFN + lonTransfer - latTransfer,
            car.wheels[2].springForce - arbR - 0.5f * car.downforceRN - lonTransfer + latTransfer,
            car.wheels[3].springForce + arbR - 0.5f * car.downforceRN - lonTransfer - latTransfer
        };
        std::array<float, 4> damperF = {
            car.wheels[0].damperForce,
            car.wheels[1].damperForce,
            car.wheels[2].damperForce,
            car.wheels[3].damperForce
        };

        // Pitch integration (positive pitchRad = nose up -> front spring push up increases pitch)
        const float pitchSpringTorque = (springF[0] + springF[1]) * car.frontArm
                                      - (springF[2] + springF[3]) * car.rearArm;
        const float pitchDamperTorque = (damperF[0] + damperF[1]) * car.frontArm
                                      - (damperF[2] + damperF[3]) * car.rearArm;
        car.pitchVelRad += (pitchSpringTorque / car.pitchInertia) * dt;
        const float nextPitchVel = car.pitchVelRad + (pitchDamperTorque / car.pitchInertia) * dt;
        // Damper sign-flip zeroing (update_car_suspensions.c:187-191)
        if ((car.pitchVelRad > 0.0f && nextPitchVel < 0.0f) ||
            (car.pitchVelRad < 0.0f && nextPitchVel > 0.0f)) {
            car.pitchVelRad = 0.0f;
        } else {
            car.pitchVelRad = nextPitchVel;
        }
        car.pitchRad += car.pitchVelRad * dt;
        car.pitchRad = clampf(car.pitchRad, -kMaxPitchRollRad, kMaxPitchRollRad);

        // Roll integration (positive rollRad = roll right -> left spring push up increases roll)
        const float rollSpringTorque = ((springF[0] - springF[1]) + (springF[2] - springF[3])) * car.halfTrack;
        const float rollDamperTorque = ((damperF[0] - damperF[1]) + (damperF[2] - damperF[3])) * car.halfTrack;
        car.rollVelRad += (rollSpringTorque / car.rollInertia) * dt;
        const float nextRollVel = car.rollVelRad + (rollDamperTorque / car.rollInertia) * dt;
        if ((car.rollVelRad > 0.0f && nextRollVel < 0.0f) ||
            (car.rollVelRad < 0.0f && nextRollVel > 0.0f)) {
            car.rollVelRad = 0.0f;
        } else {
            car.rollVelRad = nextRollVel;
        }
        car.rollRad += car.rollVelRad * dt;
        car.rollRad = clampf(car.rollRad, -kMaxPitchRollRad, kMaxPitchRollRad);

        car.airborne = (airCount == 4);

        // Heave / vertical impulse + gravity (update_car_suspensions.c:238-254)
        // Note: sumSpring already equals +sprungMassKg * g at staticComp.
        const float sumSpring = springF[0] + springF[1] + springF[2] + springF[3];
        const float sumDamper = damperF[0] + damperF[1] + damperF[2] + damperF[3];
        const float dvSpring = (sumSpring / car.sprungMassKg) * dt;
        car.vel += upAxis * dvSpring;
        const float oldVy = (car.vel.y -= kGravityMps2 * dt);
        const float dvDamper = (sumDamper / car.sprungMassKg) * dt;
        car.vel += upAxis * dvDamper;
        if ((car.vel.y > 0.0f && oldVy < 0.0f) || (car.vel.y < 0.0f && oldVy > 0.0f)) {
            car.vel.y = 0.0f;
        }

        // Advance world position by 1 step
        car.pos += car.vel * dt;
        car.yawRad = wrapAngleRad(car.yawRad + car.yawVelRad * dt);

        // Bottom-out geometry clamp so car never clips beneath the road plane
        float avgGroundY = 0.0f;
        for (int k = 0; k < 4; ++k) {
            avgGroundY += car.wheels[k].groundHeight;
        }
        avgGroundY *= 0.25f;
        const float minChassisY = avgGroundY + car.cgHeight - 0.12f;
        if (car.pos.y < minChassisY) {
            car.pos.y = minChassisY;
            if (car.vel.y < 0.0f) car.vel.y = 0.0f;
        }
        const float maxChassisY = avgGroundY + car.cgHeight + 4.0f;
        if (car.pos.y > maxChassisY && airCount < 4) {
            car.pos.y = maxChassisY;
        }
    }
}

void updateTireWear(CarDynamicsInternal& car, float dt) {
    if (car.inPitCorridor) return;

    constexpr float kTempMax = 180000.0f;
    constexpr float kTempWarn = 150000.0f;
    constexpr float kTempColdMin = -30000.0f;
    constexpr float kHotGripLoss = 0.25f;
    constexpr float kWarnGripLoss = 0.15f;
    constexpr float kColdGripLoss = 0.10f;

    for (int i = 0; i < 4; ++i) {
        WheelInternal& w = car.wheels[i];
        if (w.surface == SurfaceType::Asphalt && w.totalLoadN > 10.0f) {
            // Longitudinal slip heats 4.375x faster than lateral (0.35 vs 0.08) (car_update_tire_wear.c)
            const float loadScale = (w.totalLoadN + car.massKg * kGravityMps2 * 0.25f) / 12000.0f;
            const float slipHeat = std::abs(w.slipRatio) * 0.35f + (w.latForceCombined / std::max(500.0f, w.totalLoadN)) * 0.08f;
            w.tireTemp += slipHeat * loadScale * 180.0f * dt;
        }

        if (w.tireTemp >= kTempMax) {
            w.tireTemp = kTempMax;
            w.wearGrip = 1.0f - kHotGripLoss;
        } else if (w.tireTemp >= kTempWarn) {
            const float r = (w.tireTemp - kTempWarn) / (kTempMax - kTempWarn);
            w.wearGrip = 1.0f - kWarnGripLoss - r * (kHotGripLoss - kWarnGripLoss);
        } else if (w.tireTemp >= 0.0f) {
            const float r = w.tireTemp / kTempWarn;
            w.wearGrip = 1.0f - r * kWarnGripLoss;
        } else if (w.tireTemp >= kTempColdMin) {
            const float r = (-w.tireTemp) / (-kTempColdMin);
            w.wearGrip = 1.0f - r * kColdGripLoss;
        } else {
            w.wearGrip = 1.0f;
        }
    }
}

void updateWheelContacts(CarDynamicsInternal& car, const CourseModel& course, const CourseSpatialIndex& spatial) {
    Vec3 fwdAxis, rightAxis, upAxis;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);

    const std::array<Vec2, 4> offsetsXZ = {{
        {-car.halfTrack, -car.frontArm},  // FL
        { car.halfTrack, -car.frontArm},  // FR
        {-car.halfTrack,  car.rearArm},   // RL
        { car.halfTrack,  car.rearArm}    // RR
    }};

    bool anyPit = false;
    for (int i = 0; i < 4; ++i) {
        const Vec3 queryPos = car.pos + rightAxis * offsetsXZ[i].x + fwdAxis * (-offsetsXZ[i].y);
        if (course.collisionTris.empty()) {
            car.wheels[i].groundHeight = 0.0f;
            car.wheels[i].rippleHeight = 0.0f;
            car.wheels[i].surface = SurfaceType::Asphalt;
            car.wheels[i].surfaceDetail = 0;
            car.wheels[i].isPitLane = false;
            continue;
        }

        const SurfaceQueryResult res = spatial.querySurface(course, queryPos, car.currentSector);
        if (res.hit) {
            if (i == 0) {
                car.currentSector = res.sectorIndex;
            }
            const float dh = std::abs(res.groundHeightMeters - car.wheels[i].groundHeight);
            if (dh > 0.75f) {
                car.wheels[i].groundHeight = res.groundHeightMeters;
            } else {
                car.wheels[i].groundHeight = 0.25f * car.wheels[i].groundHeight + 0.75f * res.groundHeightMeters;
            }
            car.wheels[i].surface = res.surface;
            car.wheels[i].surfaceDetail = res.surfaceDetail;
            car.wheels[i].isPitLane = res.isPitLane;
            if (res.isPitLane) anyPit = true;

            const uint8_t sIdx = static_cast<uint8_t>(res.surface) & 7;
            const float rippleScale = kSurfaceRippleScale[sIdx];
            if (rippleScale > 0.0f) {
                const float wave = (std::sin(queryPos.x * 3.1f) + std::cos(queryPos.z * 3.1f)) * 0.012f;
                car.wheels[i].rippleHeight = wave * rippleScale;
            } else {
                car.wheels[i].rippleHeight = 0.0f;
            }
        } else {
            car.wheels[i].rippleHeight = 0.0f;
        }
    }
    car.inPitCorridor = anyPit;
}

void updateCarBodyPoseAndTelemetry(CarDynamicsInternal& car, float dt) {
    Vec3 fwdAxis, rightAxis, upAxis;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);

    car.fwdSpeedMps = car.vel.dot(fwdAxis);
    car.sideSpeedMps = car.vel.dot(rightAxis);

    if (car.axleFlags[0] == 0) car.axleSpeedMps[0] = car.fwdSpeedMps;
    if (car.axleFlags[1] == 0) car.axleSpeedMps[1] = car.fwdSpeedMps;

    // Spin wheels around local +X (negative spinAngle = top moving forward toward -Z)
    car.wheels[0].spinAngle = wrapAngleRad(car.wheels[0].spinAngle + (car.axleSpeedMps[0] / car.trans.tireRadius[0]) * dt);
    car.wheels[1].spinAngle = car.wheels[0].spinAngle;
    car.wheels[2].spinAngle = wrapAngleRad(car.wheels[2].spinAngle + (car.axleSpeedMps[1] / car.trans.tireRadius[1]) * dt);
    car.wheels[3].spinAngle = car.wheels[2].spinAngle;

    // Feedback / rumble / skid
    float damperVib = 0.0f;
    float curbVib = 0.0f;
    for (int i = 0; i < 4; ++i) {
        WheelInternal& w = car.wheels[i];
        if (w.damperForce > 0.0f) {
            damperVib += clampf(w.damperForce / 6000.0f, 0.0f, 0.4f);
        }
        if (i < 2 && w.surface == SurfaceType::Curb) {
            curbVib += clampf(std::abs(car.fwdSpeedMps) / 45.0f, 0.0f, 0.5f);
        }
        const float skid = clampf(std::abs(w.slipRatio) * 1.4f + (w.latForceCombined / std::max(1000.0f, w.totalLoadN)) * 0.4f - 0.15f, 0.0f, 1.0f);
        w.skidVolume = w.grounded ? skid : 0.0f;
        w.smoke = (w.grounded && skid > 0.45f) ? 1 : 0;
    }

    car.rumbleIntensity = clampf(std::max({damperVib + curbVib, car.impactRaw}), 0.0f, 1.0f);
    // Export transient hit spike, then decay smoothly (~0.2s max) for next frame
    const float currentImpact = clampf(car.impactRaw, 0.0f, 1.0f);
    car.impactRaw = std::max(0.0f, car.impactRaw - dt * 5.0f);
    car.impactTimer = std::max(0.0f, car.impactTimer - dt);

    // Export public CarPhysicsState
    CarPhysicsState& out = car.exportedState;
    const Quat chassisOrient = quatFromBasis(rightAxis, upAxis, fwdAxis);
    out.chassisPose = {chassisOrient, car.pos};
    // CAR.DAT meshes have bottom origin at local Y=0, so bodyPose sits at road contact height (CG - cgHeight)
    out.bodyPose = {chassisOrient, car.pos - upAxis * car.cgHeight};

    out.velocityWorld = car.vel;
    out.forwardSpeedMps = safeFinite(car.fwdSpeedMps);
    out.lateralSpeedMps = safeFinite(car.sideSpeedMps);
    out.speedometerKmh = std::abs(out.forwardSpeedMps) * 3.6f;
    out.speedometerMph = std::abs(out.forwardSpeedMps) * 2.23694f;

    out.engineRpm = safeFinite(car.engineRpm, car.engine.idleRpm);
    out.turboBoostBar = safeFinite(car.turboBoostBar);
    out.turboSpool = {safeFinite(car.turboSpoolRpm[0]), safeFinite(car.turboSpoolRpm[1])};
    out.blowoffTriggered = car.blowoffTriggered;
    out.revLimiterActive = car.revCut;

    out.gear = car.gear;
    out.clutchState = car.clutchState;
    out.steerAngleRad = safeFinite(car.steerAngleRad);
    out.pitchRad = safeFinite(car.pitchRad);
    out.rollRad = safeFinite(car.rollRad);

    out.slipstreamFactor = safeFinite(car.slipstream);
    out.impactImpulse = currentImpact;
    out.rumbleIntensity = clampf(car.rumbleIntensity, 0.0f, 1.0f);

    const std::array<Vec3, 4> wheelLocal = {{
        {-car.halfTrack, -(car.cgHeight - car.trans.tireRadius[0]), -car.frontArm},
        { car.halfTrack, -(car.cgHeight - car.trans.tireRadius[0]), -car.frontArm},
        {-car.halfTrack, -(car.cgHeight - car.trans.tireRadius[1]),  car.rearArm},
        { car.halfTrack, -(car.cgHeight - car.trans.tireRadius[1]),  car.rearArm}
    }};

    for (int i = 0; i < 4; ++i) {
        const WheelInternal& wi = car.wheels[i];
        WheelState& wo = out.wheels[i];
        const float steer = (i < 2) ? car.steerAngleRad : 0.0f;
        const float suspOffset = wi.comp - ((i < 2) ? car.suspF.staticComp : car.suspR.staticComp);
        wo.localOffset = {wheelLocal[i].x, wheelLocal[i].y - suspOffset, wheelLocal[i].z};
        // Steer around local +Y (positive steerAngle = turn right = negative Y rotation),
        // then spin forward around wheel +X (negative X rotation)
        const Quat qSteer = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, -steer);
        const Quat qSpin = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, -wi.spinAngle);
        wo.worldPose = {
            (chassisOrient * qSteer * qSpin).normalized(),
            car.pos + chassisOrient.rotate(wo.localOffset)
        };
        wo.compressionMeters = wi.comp;
        wo.spinAngleRad = wi.spinAngle;
        wo.steerAngleRad = steer;
        wo.slipRatio = wi.slipRatio;
        wo.slipAngleRad = (i < 2) ? car.slipAngleRad[0] : car.slipAngleRad[1];
        wo.tireLoadN = wi.totalLoadN;
        wo.tireTemp = wi.tireTemp;
        wo.tireGripFactor = wi.wearGrip;
        wo.surface = wi.surface;
        wo.grounded = wi.grounded;
        wo.smokeActive = (wi.smoke != 0);
        wo.skidVolume = wi.skidVolume;
    }

    out.currentSector = car.currentSector;
    out.lapDistanceMeters = safeFinite(car.lapDistanceMeters);
    out.currentLap = car.currentLap;
    out.rank = car.rank;
    out.finished = car.finished;
    out.currentLapTimeSec = car.currentLapTimeSec;
    out.bestLapTimeSec = car.bestLapTimeSec;
    out.totalRaceTimeSec = car.totalRaceTimeSec;
}

}  // namespace turismo::phys_detail
