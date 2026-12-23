#include "physics_internal.hpp"

#include <algorithm>
#include <cmath>

namespace turismo::phys_detail {

namespace {

float calcTurboBoostRaw(const EngineModel& eng, float spool0, float spool1) {
    float sum = 0.0f;
    const float sp[2] = {spool0, spool1};
    for (int i = 0; i < 2; ++i) {
        const auto& t = eng.turbos[i];
        if (!t.active || t.height <= 0.0f || t.centerRpm <= 1.0f) continue;
        if (sp[i] > 0.0f && sp[i] < 2.0f * t.centerRpm) {
            const float norm = (sp[i] - t.centerRpm) / t.centerRpm;
            const float contrib = t.height * (1.0f - norm * norm);
            if (contrib > 0.0f) sum += contrib;
        }
    }
    return 1.0f + sum;
}

float calcTurboBoostClamped(const EngineModel& eng, float spool0, float spool1) {
    const float raw = calcTurboBoostRaw(eng, spool0, spool1);
    return std::min(raw, 1.0f + eng.boostLimit);
}

float evalEngineTorque(CarDynamicsInternal& car, float dt) {
    const EngineModel& eng = car.engine;
    float throttle = clampf(car.throttle, 0.0f, 1.0f);

    if (eng.hasTurbo) {
        const float target = clampf(car.boostRatio, 0.0f, 1.0f) * car.engineRpm;
        for (int i = 0; i < 2; ++i) {
            if (!eng.turbos[i].active) continue;
            const float d = (target - car.turboSpoolRpm[i]) * eng.turbos[i].spoolRate * dt;
            car.turboSpoolRpm[i] += d;
            if ((d > 0.0f && car.turboSpoolRpm[i] > car.engineRpm) ||
                (d < 0.0f && car.turboSpoolRpm[i] < car.engineRpm)) {
                car.turboSpoolRpm[i] = car.engineRpm;
            }
            car.turboSpoolRpm[i] = clampf(car.turboSpoolRpm[i], 0.0f, eng.maxRpm * 1.1f);
        }

        const float boostSpool = calcTurboBoostClamped(eng, car.turboSpoolRpm[0], car.turboSpoolRpm[1]);
        const float boostFull = std::max(1.0f, calcTurboBoostClamped(eng, car.engineRpm, car.engineRpm));
        const float boostWeighted = throttle * boostSpool;
        car.turboBoostBar = std::max(0.0f, (boostSpool - 1.0f) * throttle);
        throttle = clampf(boostWeighted / boostFull, 0.0f, 1.0f);
        car.boostRatio = throttle;

        // Blow-off valve audio latch (car_engine_torque.c:73-86)
        car.blowoffTriggered = false;
        if (car.blowoffLatch == 0) {
            if (car.throttle < 0.5f) {
                car.blowoffLatch = 1;
                car.blowoffTriggered = (boostSpool > 1.05f);
            }
        } else if (car.blowoffLatch == -1) {
            if (car.throttle > 0.75f) {
                car.blowoffLatch = 0;
            }
        } else {
            car.blowoffLatch = -1;
        }
    } else {
        car.turboBoostBar = 0.0f;
        car.blowoffTriggered = false;
    }

    // Rev limiter with 500 RPM hysteresis (car_engine_torque.c:94-107)
    if (!car.revCut) {
        if (car.engineRpm >= eng.maxRpm) {
            car.revCut = true;
        }
    } else {
        if (car.engineRpm < eng.maxRpm - 500.0f) {
            car.revCut = false;
        }
    }

    const float rpmFrac = clampf(car.engineRpm / std::max(1000.0f, eng.maxRpm), 0.0f, 1.2f);
    const float engineBrakeNm = eng.engineBrakeAtMaxNm * rpmFrac;
    if (car.revCut) {
        return -engineBrakeNm;
    }
    const float peakAtRpm = std::max(0.0f, eng.torqueCurve.eval(car.engineRpm));
    return throttle * (peakAtRpm + engineBrakeNm) - engineBrakeNm;
}

float calcWheelSlipRatioGT1(float carFwdSpeedMps, float wheelSpeedMps, int8_t& outDir, int8_t& outSign) {
    constexpr float kDeadband = 0.1387f;   // 568 / 4096 m/s (~0.5 km/h)
    constexpr float kLowSpeedTaper = 5.5566f;  // 22760 / 4096 m/s (20 km/h)

    float slip = 0.0f;
    outDir = 0;
    outSign = 0;

    if (wheelSpeedMps >= -kDeadband && wheelSpeedMps <= kDeadband) {
        if (wheelSpeedMps < carFwdSpeedMps) {
            slip = 1.0f;
            outSign = -1;
        } else if (carFwdSpeedMps < wheelSpeedMps) {
            slip = 1.0f;
            outSign = 1;
        } else {
            slip = 0.0f;
            outSign = 0;
        }
        outDir = -1;
    } else if (wheelSpeedMps > 0.0f) {
        if (wheelSpeedMps >= carFwdSpeedMps) {
            slip = (carFwdSpeedMps - wheelSpeedMps) / wheelSpeedMps;
            outSign = 1;
            outDir = 1;
        } else {
            if (std::abs(carFwdSpeedMps) <= kDeadband) {
                slip = 0.0f;
            } else {
                slip = (carFwdSpeedMps - wheelSpeedMps) / carFwdSpeedMps;
            }
            outSign = -1;
            outDir = -1;
        }
    } else {
        if (carFwdSpeedMps >= wheelSpeedMps) {
            slip = (carFwdSpeedMps - wheelSpeedMps) / wheelSpeedMps;
            outSign = -1;
            outDir = 1;
        } else {
            if (std::abs(carFwdSpeedMps) <= kDeadband) {
                slip = 0.0f;
            } else {
                slip = (carFwdSpeedMps - wheelSpeedMps) / carFwdSpeedMps;
            }
            outSign = 1;
            outDir = -1;
        }
    }

    slip = clampf(slip, -1.0f, 1.0f);
    if (outDir == 0) {
        slip = 0.0f;
    } else {
        const float v = std::abs((outDir > 0) ? wheelSpeedMps : carFwdSpeedMps);
        if (v < kLowSpeedTaper) {
            slip *= (v / kLowSpeedTaper);
        }
    }
    return clampf(slip, -1.0f, 1.0f);
}

void buildSuspSpec(SuspSpecModel& susp, float cornerSprungMassKg, float unsprungMassKg,
                   float freqHz, float minComp, float maxComp) {
    const float omega = 2.0f * kPi * freqHz;
    susp.unsprungMass = unsprungMassKg;
    susp.preload = unsprungMassKg * kGravityMps2;
    susp.kSpring = std::max(12000.0f, cornerSprungMassKg * omega * omega);
    susp.kBump = 4.2f * susp.kSpring;
    susp.arbK = 2.5f * susp.kSpring;

    // Solve static sag analytically via quadratic formula (car_physics_init.c:634-649)
    const float weightN = cornerSprungMassKg * kGravityMps2;
    const float k1 = susp.kSpring;
    const float k2 = susp.kBump;
    if (k2 > 1.0f) {
        const float disc = std::sqrt(std::max(0.0f, k1 * k1 + 4.0f * k2 * weightN));
        susp.staticComp = -((disc - k1) / (2.0f * k2));
    } else {
        susp.staticComp = -(weightN / k1);
    }

    susp.minComp = susp.staticComp - std::abs(minComp);
    susp.maxComp = std::max(maxComp, susp.preload / susp.kSpring);
    susp.rideOffset = susp.staticComp;

    // 6-regime asymmetric damper (critical damping c_crit = 2 * sqrt(k * m))
    const float cCrit = 2.0f * std::sqrt(susp.kSpring * cornerSprungMassKg);
    susp.dPosSlope1 = 0.58f * cCrit;  // compression low-speed
    susp.dNegSlope1 = 0.85f * cCrit;  // rebound low-speed
    susp.dPosSpeed1 = 0.08f;
    susp.dNegSpeed1 = 0.09f;
    susp.dPosForce1 = susp.dPosSlope1 * susp.dPosSpeed1;
    susp.dNegForce1 = susp.dNegSlope1 * susp.dNegSpeed1;

    susp.dPosSlope2 = 0.24f * cCrit;  // compression high-speed blowoff
    susp.dNegSlope2 = 0.34f * cCrit;  // rebound high-speed blowoff
    susp.dPosSpeed2 = 0.30f;
    susp.dNegSpeed2 = 0.32f;
    susp.dPosForce2 = susp.dPosForce1 + (susp.dPosSpeed2 - susp.dPosSpeed1) * susp.dPosSlope2;
    susp.dNegForce2 = susp.dNegForce1 + (susp.dNegSpeed2 - susp.dNegSpeed1) * susp.dNegSlope2;
}

void buildDefaultTireCurves(TireModel& t, float nominalCornerLoadN, float gripScale) {
    // Longitudinal drive curve: slip [-1..1] -> mu
    t.driveLonCurveF.xs = {-1.0f, -0.40f, -0.14f, -0.04f, 0.0f, 0.04f, 0.12f, 0.35f, 1.0f};
    t.driveLonCurveF.ys = {0.82f * gripScale, 0.94f * gripScale, 1.08f * gripScale, 0.72f * gripScale,
                           0.0f,
                           0.75f * gripScale, 1.10f * gripScale, 0.95f * gripScale, 0.83f * gripScale};
    t.driveLonCurveR = t.driveLonCurveF;

    // Stronger dedicated longitudinal braking curves (~20% higher peak deceleration authority
    // with broad post-peak slip retention so ABS modulates cleanly without sudden lockup)
    t.brakeLonCurveF.xs = {-1.0f, -0.40f, -0.16f, -0.04f, 0.0f, 0.04f, 0.16f, 0.40f, 1.0f};
    t.brakeLonCurveF.ys = {1.00f * gripScale, 1.15f * gripScale, 1.34f * gripScale, 0.90f * gripScale,
                           0.0f,
                           0.90f * gripScale, 1.34f * gripScale, 1.15f * gripScale, 1.00f * gripScale};
    t.brakeLonCurveR = t.brakeLonCurveF;

    t.drivePeakSlipF = 0.12f;
    t.brakePeakSlipF = 0.16f;
    t.drivePeakSlipR = 0.12f;
    t.brakePeakSlipR = 0.15f;

    // Lateral slip angle (rad, folded to [0..pi/2]) -> lateral mu
    // Boosted ~12% peak mu with smoother post-peak slip retention up to ~35 deg (0.61 rad)
    t.slipAngleCurveF.xs = {0.0f, 0.03f, 0.07f, 0.12f, 0.18f, 0.35f, 0.61f, 1.57f};
    t.slipAngleCurveF.ys = {0.0f, 0.52f * gripScale, 0.96f * gripScale, 1.15f * gripScale,
                            1.20f * gripScale, 1.16f * gripScale, 1.09f * gripScale, 0.96f * gripScale};
    t.slipAngleCurveR.xs = t.slipAngleCurveF.xs;
    // Broad progressive rear cornering curve (~13% stability margin over front)
    t.slipAngleCurveR.ys = {0.0f, 0.62f * gripScale, 1.10f * gripScale, 1.30f * gripScale,
                            1.36f * gripScale, 1.34f * gripScale, 1.28f * gripScale, 1.15f * gripScale};

    // Combined slip friction-circle attenuation (|lonSlip| -> latScale)
    t.latScaleCurveF.xs = {0.0f, 0.05f, 0.12f, 0.25f, 0.50f, 1.0f};
    t.latScaleCurveF.ys = {1.0f, 0.90f, 0.66f, 0.46f, 0.32f, 0.22f};
    t.latScaleCurveR.xs = t.latScaleCurveF.xs;
    t.latScaleCurveR.ys = {1.0f, 0.98f, 0.92f, 0.80f, 0.65f, 0.50f};

    // Load sensitivity: vertical load (N) -> effective peak load force (N)
    const float w0 = 0.0f;
    const float w1 = 0.5f * nominalCornerLoadN;
    const float w2 = 1.0f * nominalCornerLoadN;
    const float w3 = 2.0f * nominalCornerLoadN;
    const float w4 = 3.5f * nominalCornerLoadN;
    t.loadGripCurveF.xs = {w0, w1, w2, w3, w4};
    t.loadGripCurveF.ys = {0.0f, w1 * 1.06f, w2 * 1.00f, w3 * 0.88f, w4 * 0.74f};
    t.loadGripCurveF.extrapHi = true;
    t.loadGripCurveR = t.loadGripCurveF;

    // Camber grip curve: |effectiveCamberRad| -> scale
    t.camberCurveF.xs = {0.0f, 0.025f, 0.06f, 0.15f};
    t.camberCurveF.ys = {1.00f, 1.03f, 0.96f, 0.85f};
    t.camberCurveR = t.camberCurveF;
}

}  // namespace

void initCarDynamics(CarDynamicsInternal& car, const CarSpecInfo& spec, uint8_t slotIndex, bool isPlayer) {
    car = CarDynamicsInternal{};
    car.spec = spec;
    car.exportedState.slotIndex = slotIndex;
    car.exportedState.isPlayer = isPlayer;

    car.massKg = std::max(500.0f, static_cast<float>(spec.massKg));
    car.frontLen = std::max(1.0f, spec.frontLenMeters);
    car.rearLen = std::max(1.0f, spec.rearLenMeters);
    car.halfWidth = std::max(0.6f, spec.widthMeters * 0.5f);
    car.height = std::max(0.9f, spec.heightMeters);
    car.wheelbase = std::max(1.8f, (car.frontLen + car.rearLen) * 0.62f);
    car.frontArm = car.wheelbase * 0.48f;
    car.rearArm = car.wheelbase * 0.52f;
    car.halfTrack = std::max(0.55f, car.halfWidth * 0.86f);
    car.cgHeight = std::clamp(car.height * 0.38f, 0.36f, 0.68f);

    const float unsprungF = 30.0f;
    const float unsprungR = 30.0f;
    car.sprungMassKg = std::max(350.0f, car.massKg - 2.0f * (unsprungF + unsprungR));
    car.yawInertia = car.massKg * (car.wheelbase * car.wheelbase + (2.0f * car.halfTrack) * (2.0f * car.halfTrack)) / 10.5f;
    car.pitchInertia = car.sprungMassKg * (car.wheelbase * car.wheelbase) / 8.5f;
    car.rollInertia = car.sprungMassKg * (car.halfTrack * car.halfTrack * 4.0f) / 7.0f;

    // Engine model
    EngineModel& eng = car.engine;
    eng.idleRpm = std::max(600.0f, static_cast<float>(spec.idleRpm));
    eng.redlineRpm = std::max(eng.idleRpm + 2000.0f, static_cast<float>(spec.redlineRpm));
    eng.maxRpm = std::max(eng.redlineRpm + 300.0f, static_cast<float>(spec.maxRpm));
    eng.peakTorqueNm = std::max(80.0f, static_cast<float>(spec.torqueNm));
    if (spec.torqueCurve.size() >= 2) {
        eng.torqueCurve.xs.clear();
        eng.torqueCurve.ys.clear();
        float maxT = 0.0f;
        for (const auto& pt : spec.torqueCurve) {
            eng.torqueCurve.xs.push_back(pt.first);
            eng.torqueCurve.ys.push_back(pt.second);
            maxT = std::max(maxT, pt.second);
        }
        if (maxT > 10.0f) eng.peakTorqueNm = maxT;
    } else {
        const float pHp = std::max(60.0f, static_cast<float>(spec.powerHp));
        // Convert HP at redline to torque: T(Nm) = HP * 7127 / RPM
        const float redlineTorque = clampf((pHp * 7127.0f) / (eng.redlineRpm * 0.94f),
                                           eng.peakTorqueNm * 0.55f, eng.peakTorqueNm * 0.96f);
        const float tPeak = std::max(eng.peakTorqueNm, redlineTorque);
        eng.peakTorqueNm = tPeak;
        eng.torqueCurve.xs = {
            0.0f,
            eng.idleRpm,
            eng.idleRpm + 0.22f * (eng.redlineRpm - eng.idleRpm),
            eng.idleRpm + 0.45f * (eng.redlineRpm - eng.idleRpm),
            eng.idleRpm + 0.65f * (eng.redlineRpm - eng.idleRpm),
            eng.idleRpm + 0.85f * (eng.redlineRpm - eng.idleRpm),
            eng.redlineRpm,
            eng.maxRpm,
            eng.maxRpm + 1000.0f
        };
        eng.torqueCurve.ys = {
            tPeak * 0.45f,
            tPeak * 0.58f,
            tPeak * 0.78f,
            tPeak * 0.93f,
            tPeak * 1.00f,
            tPeak * 0.95f,
            redlineTorque,
            redlineTorque * 0.80f,
            redlineTorque * 0.55f
        };
    }
    eng.engineBrakeAtMaxNm = eng.peakTorqueNm * 0.18f;
    eng.flywheelInertia = 0.16f;

    if (spec.turboBoostBar > 0.02f) {
        eng.hasTurbo = true;
        eng.boostLimit = spec.turboBoostBar * 0.50f;
        if (spec.turboBoostBar > 0.80f) {
            eng.turbos[0] = {true, eng.redlineRpm * 0.42f, spec.turboBoostBar * 0.28f, 4.0f};
            eng.turbos[1] = {true, eng.redlineRpm * 0.76f, spec.turboBoostBar * 0.26f, 2.6f};
        } else {
            eng.turbos[0] = {true, eng.redlineRpm * 0.52f, spec.turboBoostBar * 0.48f, 3.2f};
            eng.turbos[1] = {false, 0.0f, 0.0f, 0.0f};
        }
    } else {
        eng.hasTurbo = false;
        eng.boostLimit = 0.0f;
    }

    // Transmission
    TransmissionModel& tr = car.trans;
    tr.driveType = (spec.drivetrain <= 4) ? spec.drivetrain : 0;
    tr.gearCount = std::clamp<uint8_t>(spec.gearCount, 1, 6);
    tr.finalDrive = std::clamp(spec.finalDrive, 2.0f, 6.5f);
    tr.frontTorqueSplit = clampf(spec.frontTorqueSplit, 0.0f, 1.0f);
    if (tr.driveType == 3 && tr.frontTorqueSplit <= 0.01f) {
        tr.frontTorqueSplit = 0.35f;
    }
    tr.tireRadius[0] = clampf(spec.wheelRadiusF, 0.24f, 0.42f);
    tr.tireRadius[1] = clampf(spec.wheelRadiusR, 0.24f, 0.42f);

    for (int g = 0; g < 8; ++g) {
        const float r = std::abs(spec.gearRatios[g]);
        tr.gearRatios[g] = (r > 0.1f) ? r : ((g == 0) ? 3.2f : 0.8f);
        tr.totalRatio[g] = tr.gearRatios[g] * tr.finalDrive;
        const float rTire = (tr.driveType == 1 || tr.driveType == 2) ? tr.tireRadius[0] : tr.tireRadius[1];
        const float refEngineMass = eng.flywheelInertia * (tr.totalRatio[g] * tr.totalRatio[g]) / (rTire * rTire);
        tr.reflectedMassKg[g] = 28.0f + refEngineMass;
    }
    tr.wheelEffMassKg[0] = 28.0f;
    tr.wheelEffMassKg[1] = 28.0f;

    const float maxShiftRpm = std::min(eng.redlineRpm, eng.maxRpm - 350.0f);
    const float shiftDownBase = std::max(eng.idleRpm + 500.0f, 1800.0f);
    for (int g = 1; g < tr.gearCount; ++g) {
        tr.shiftUpRpm[g] = maxShiftRpm;
        const float dropRpm = maxShiftRpm * (tr.totalRatio[g + 1] / tr.totalRatio[g]);
        tr.shiftDownRpm[g + 1] = std::max(shiftDownBase + 400.0f, dropRpm - 450.0f);
    }
    tr.shiftDownRpm[1] = 0.0f;
    tr.shiftUpRpm[tr.gearCount] = eng.maxRpm + 1000.0f;

    // Aerodynamics with 10% induced drag from downforce (car_physics_init.c:515-519)
    const float frontalArea = (2.0f * car.halfWidth) * car.height;
    const float cd = std::max(0.20f, spec.dragCoeff);
    car.downforceKF = kAirDensityHalfEff * frontalArea * std::max(0.0f, spec.downforceFront);
    car.downforceKR = kAirDensityHalfEff * frontalArea * std::max(0.0f, spec.downforceRear);
    car.dragK = kAirDensityHalfEff * frontalArea * cd + 0.10f * (car.downforceKF + car.downforceKR);

    // Brakes scaled to car mass with GT front-biased balance (~74% F / 26% R) so fronts engage ABS before rears
    const float weightN = car.massKg * kGravityMps2;
    car.maxBrakeTorqueF = weightN * 1.65f * tr.tireRadius[0];
    car.maxBrakeTorqueR = weightN * 0.58f * tr.tireRadius[1];
    car.handbrakeTorqueR = weightN * 1.05f * tr.tireRadius[1];
    car.absGainF = 4.5f;
    car.absGainR = 8.5f;

    // Estimate theoretical top speed (m/s)
    const float drivenRadius = (tr.driveType == 1 || tr.driveType == 2) ? tr.tireRadius[0] : tr.tireRadius[1];
    const float gearTopMps = (eng.maxRpm / 60.0f) * (2.0f * kPi * drivenRadius) / tr.totalRatio[tr.gearCount];
    const float powerWatts = std::max(50000.0f, static_cast<float>(spec.powerHp) * 735.5f);
    const float aeroTopMps = std::cbrt(powerWatts / std::max(0.15f, car.dragK));
    car.topSpeedMps = clampf(std::min(gearTopMps, aeroTopMps * 1.04f), 38.0f, 115.0f);

    // Suspension & tires
    const float frontCornerSprung = (car.sprungMassKg * 0.52f) * 0.5f;
    const float rearCornerSprung = (car.sprungMassKg * 0.48f) * 0.5f;
    buildSuspSpec(car.suspF, frontCornerSprung, unsprungF, 1.65f, -0.075f, 0.06f);
    buildSuspSpec(car.suspR, rearCornerSprung, unsprungR, 1.72f, -0.075f, 0.06f);

    const float gripScale = (spec.powerHp > 420) ? 1.34f : ((spec.powerHp > 280) ? 1.14f : 1.04f);
    buildDefaultTireCurves(car.tires, weightN * 0.25f, gripScale);

    // Initial state
    car.engineRpm = eng.idleRpm;
    car.turboSpoolRpm = {eng.idleRpm, eng.idleRpm};
    car.gear = 1;
    car.clutchState = 2;
    for (int i = 0; i < 4; ++i) {
        car.wheels[i].comp = (i < 2) ? car.suspF.staticComp : car.suspR.staticComp;
        car.wheels[i].totalLoadN = (i < 2) ? (frontCornerSprung + unsprungF) * kGravityMps2
                                           : (rearCornerSprung + unsprungR) * kGravityMps2;
        car.wheels[i].effectiveGripN = car.wheels[i].totalLoadN;
        car.wheels[i].tireTemp = -15000.0f;
        car.wheels[i].wearGrip = 0.95f;
    }
}

void updateCarAerodynamics(CarDynamicsInternal& car, float dt) {
    // Slipstream ramp (update_car_physics.c:23-37; Q16->Q12 conversion is /16 = 1.0/s up, /64 = 0.25/s down)
    if (car.slipstreamIn > 0.0f) {
        car.slipstream = clampf(car.slipstream + car.slipstreamIn * dt, 0.0f, 1.0f);
    } else {
        car.slipstream = clampf(car.slipstream - 0.25f * dt, 0.0f, 1.0f);
    }
    const float aeroScale = (1.0f - kSlipstreamMinDrag) * (1.0f - car.slipstream) + kSlipstreamMinDrag;

    const float v = car.fwdSpeedMps;
    const float q = v * v * aeroScale;
    const float dragMag = q * car.dragK;
    car.dragForceN = (v >= 0.0f) ? -dragMag : dragMag;
    car.downforceFN = q * car.downforceKF;
    car.downforceRN = q * car.downforceKR;
}

void applyAbs(CarDynamicsInternal& car) {
    if (car.brakeF > 0.0f) {
        float best = -1.0f;
        for (int i = 0; i < 2; ++i) {
            if (car.wheels[i].grounded) {
                best = std::max(best, car.wheels[i].slipRatio);
            }
        }
        // Full 100% braking up to brakePeakSlipF; modulate smoothly above peak without dropping pressure excessively
        if (best > car.tires.brakePeakSlipF) {
            const float scale = clampf(1.0f - (best - car.tires.brakePeakSlipF) * car.absGainF, 0.25f, 1.0f);
            car.brakeF *= scale;
        }
    }
    if (car.brakeR > 0.0f) {
        float best = -1.0f;
        for (int i = 2; i < 4; ++i) {
            if (car.wheels[i].grounded) {
                best = std::max(best, car.wheels[i].slipRatio);
            }
        }
        const float peakTargetR = car.tires.brakePeakSlipR * 0.85f;
        if (best > peakTargetR) {
            const float scale = clampf(1.0f - (best - peakTargetR) * car.absGainR, 0.18f, 1.0f);
            car.brakeR *= scale;
        }
    }
}

void applyTcs(CarDynamicsInternal& car) {
    // 2WD-only TCS (car_apply_tcs.c:39-76)
    if (car.clutchState != 1) return;
    if (car.trans.driveType == 2 || car.trans.driveType == 3 || car.trans.driveType == 4) return;
    if (car.throttle <= 0.0f) return;

    const float rearSlip = std::abs(car.slipAngleRad[1]);
    if (rearSlip > 0.22f && std::abs(car.fwdSpeedMps) > 8.0f) {
        car.throttle *= clampf(1.0f - (rearSlip - 0.22f) * 1.5f, 0.35f, 1.0f);
    }
    if (car.engineRpm < 0.5f * car.engine.redlineRpm) return;

    float lowest = 1.0f;
    for (int i = 0; i < 4; ++i) {
        if (car.wheels[i].grounded) {
            lowest = std::min(lowest, car.wheels[i].slipRatio);
        }
    }
    const float peakDrive = std::min(car.tires.drivePeakSlipF, car.tires.drivePeakSlipR);
    // Driving wheelspin has negative slipRatio; hold near optimal peak slip for maximum launch traction
    const float scale = clampf(1.0f + (lowest + peakDrive) * 1.4f, 0.28f, 1.0f);
    car.throttle *= scale;
}

void applyPlayerControlsAndAssists(CarDynamicsInternal& car, const CarControlInput& input, float dt) {
    // Tighter speed-sensitive max steer angle:
    // 0.48 rad @ 0 km/h -> 0.18 rad @ 80 km/h -> 0.11 rad @ 160 km/h -> 0.075 rad @ 240+ km/h
    static const PiecewiseCurve kMaxSteerCurve{
        {0.0f, 22.222f, 44.444f, 66.667f},
        {0.48f, 0.18f, 0.11f, 0.075f},
        false, false
    };
    const float absSpd = std::abs(car.fwdSpeedMps);
    const float maxSteer = kMaxSteerCurve.eval(absSpd);
    car.maxSteerRad = maxSteer;
    car.stabilityControl = input.stabilityControlEnabled;

    // input.steer in [-1, +1] (-1 = left, +1 = right)
    const float rawSteer = clampf(input.steer, -1.0f, 1.0f);
    // Smooth precision steering curve near center
    const float absRaw = std::abs(rawSteer);
    const float shaped = (0.55f * absRaw + 0.45f * absRaw * absRaw * absRaw) * (rawSteer >= 0.0f ? 1.0f : -1.0f);
    float targetSteerRad = shaped * maxSteer;
    if (car.stabilityControl && car.gear != 0 && !input.gridHold && absSpd > 8.0f) {
        // Subtle pneumatic-trail self-aligning counter-steer assist when rear begins to step out
        const float rearSlip = car.slipAngleRad[1];
        if (std::abs(rearSlip) > 0.05f) {
            const float excess = rearSlip - std::copysign(0.05f, rearSlip);
            targetSteerRad = clampf(targetSteerRad - excess * 0.22f, -maxSteer, maxSteer);
        }
    }

    // Smooth steering response (fast enough for VR virtual wheel, stable for thumbstick)
    const float steerRate = 5.4f * dt;
    const float diff = targetSteerRad - car.steerAngleRad;
    if (std::abs(diff) <= steerRate) {
        car.steerAngleRad = targetSteerRad;
    } else {
        car.steerAngleRad += (diff > 0.0f ? steerRate : -steerRate);
    }

    // Single progressive pedal shaping (trigger input is now linearized in VrInputProcessor)
    const float rawThrottle = clampf(input.throttle, 0.0f, 1.0f);
    const float rawBrake = clampf(input.brake, 0.0f, 1.0f);
    car.throttlePedal = std::pow(rawThrottle, 1.18f);
    car.brakePedal = std::pow(rawBrake, 1.15f);
    car.handbrake = clampf(input.handbrake, 0.0f, 1.0f);

    if (input.autoTransmission && car.exportedState.isPlayer && car.gear == 0 && !input.gridHold) {
        // In Automatic Reverse: brake pedal (L2) drives backward; throttle pedal (R2) brakes/returns to 1st
        if (rawThrottle > 0.05f) {
            car.throttle = 0.0f;
            car.brakeF = car.throttlePedal;
            car.brakeR = car.throttlePedal;
        } else {
            car.throttle = car.brakePedal;
            car.brakeF = 0.0f;
            car.brakeR = 0.0f;
        }
    } else {
        car.throttle = car.throttlePedal;
        car.brakeF = car.brakePedal;
        car.brakeR = car.brakePedal;
    }

    if (input.absEnabled) {
        applyAbs(car);
    }
    if (car.gear == 0 || input.tcsEnabled) {
        applyTcs(car);
    }
    if (car.stabilityControl && car.gear != 0 && !input.gridHold && car.throttle > 0.0f && absSpd > 6.0f) {
        // ASM/ESC corner-exit throttle trim as rear slip angle builds past 0.14 rad
        const float rearSlip = std::abs(car.slipAngleRad[1]);
        if (rearSlip > 0.14f) {
            const float slipExcess = clampf((rearSlip - 0.14f) / 0.22f, 0.0f, 1.0f);
            car.throttle *= (1.0f - 0.65f * slipExcess);
        }
    }
}

void evalCarEngineAndClutch(CarDynamicsInternal& car, float dt,
                            float& outFrontDriveN, float& outRearDriveN,
                            float& outFrontBrakeN, float& outRearBrakeN) {
    const TransmissionModel& tr = car.trans;
    const int g = std::clamp<int>(car.gear, 0, tr.gearCount);
    const float ratio = tr.totalRatio[g];

    // Engage clutch from neutral/open when gear != neutral
    if (car.clutchState == 0) {
        if (std::abs(car.fwdSpeedMps) > 2.778f) {
            car.clutchState = 3;  // rev-match
        } else {
            car.clutchState = 2;  // launch slip
        }
    }

    outFrontBrakeN = (car.brakeF * car.maxBrakeTorqueF) / tr.tireRadius[0];
    outRearBrakeN = (car.brakeR * car.maxBrakeTorqueR + car.handbrake * car.handbrakeTorqueR) / tr.tireRadius[1];

    if (car.clutchState == 0) {
        outFrontDriveN = 0.0f;
        outRearDriveN = 0.0f;
        car.axleFlags = {0, 0};
        return;
    }

    switch (tr.driveType) {
        case 0:
        case 4:
            car.axleFlags[0] = 0;
            car.axleFlags[1] = 8;
            break;
        case 1:
            car.axleFlags[0] = 8;
            car.axleFlags[1] = 0;
            break;
        case 2:
            car.axleFlags[0] = 8;
            car.axleFlags[1] = 4;
            break;
        case 3:
            car.axleFlags[0] = 4;
            car.axleFlags[1] = 8;
            break;
    }

    float axleWheelTorqueNm = 0.0f;
    if (car.clutchState == 1) {
        const float engTorque = evalEngineTorque(car, dt);
        axleWheelTorqueNm = engTorque * ratio;
        if (g == 0) axleWheelTorqueNm = -axleWheelTorqueNm;
    } else {
        // Clutch slipping (2 = launch, 3 = rev-match shift)
        const float drivenSpeed = (tr.driveType == 1 || tr.driveType == 2) ? car.axleSpeedMps[0] : car.axleSpeedMps[1];
        const float drivenRad = (tr.driveType == 1 || tr.driveType == 2) ? tr.tireRadius[0] : tr.tireRadius[1];
        float gearRpm = (drivenSpeed * ratio * 60.0f) / (2.0f * kPi * drivenRad);
        if (g == 0) gearRpm = -gearRpm;

        if (car.clutchState == 3) {
            car.shiftTimerSec = std::max(0.0f, car.shiftTimerSec - dt);
            car.throttle = (car.engineRpm > gearRpm) ? 0.0f : 1.0f;
        }
        const float engTorque = evalEngineTorque(car, dt);
        float clutchNm = 0.0f;
        if (car.clutchState == 3) {
            const float maxShiftClutchNm = std::max(car.engine.peakTorqueNm * 1.80f, 350.0f);
            clutchNm = (car.engineRpm < gearRpm) ? -maxShiftClutchNm : maxShiftClutchNm;
        } else {
            // Brisk GT1 launch clutch: flash up toward launch RPM while transmitting strong launch torque
            const float targetLaunchRpm = clampf(
                car.engine.idleRpm + car.throttle * (car.engine.redlineRpm * 0.58f - car.engine.idleRpm),
                car.engine.idleRpm, car.engine.redlineRpm * 0.65f);
            if (car.throttle < 0.05f && std::abs(car.fwdSpeedMps) < 1.5f) {
                clutchNm = 0.0f;
            } else if (car.engineRpm < gearRpm) {
                clutchNm = -car.engine.peakTorqueNm * 1.05f;
            } else if (car.engineRpm < targetLaunchRpm) {
                const float ramp = clampf(car.engineRpm / std::max(1000.0f, targetLaunchRpm), 0.50f, 0.90f);
                clutchNm = std::max(0.0f, engTorque * ramp);
            } else {
                clutchNm = std::max(engTorque * 1.05f, car.engine.peakTorqueNm * 1.10f * car.throttle);
            }
        }

        const float dRpm = ((engTorque - clutchNm) / std::max(0.08f, car.engine.flywheelInertia)) * (60.0f / (2.0f * kPi)) * dt;
        const float prevRpm = car.engineRpm;
        car.engineRpm = clampf(car.engineRpm + dRpm, car.engine.idleRpm, car.engine.maxRpm + 200.0f);

        // Lock clutch when engine RPM meets/crosses gear RPM or brisk 0.12s shift completes
        const bool shiftTimeout = (car.clutchState == 3 && car.shiftTimerSec <= 0.0f);
        if (shiftTimeout ||
            (prevRpm >= gearRpm && car.engineRpm <= gearRpm) ||
            (prevRpm <= gearRpm && car.engineRpm >= gearRpm) ||
            std::abs(car.engineRpm - gearRpm) < 80.0f) {
            if (shiftTimeout || car.throttle >= 0.05f || std::abs(car.fwdSpeedMps) >= 1.5f) {
                car.clutchState = 1;
                car.shiftTimerSec = 0.0f;
                car.engineRpm = std::max(car.engine.idleRpm, gearRpm);
            }
        }

        float transmitted = clutchNm;
        if (g == 0) transmitted = -transmitted;
        axleWheelTorqueNm = transmitted * ratio;
    }

    // Distribute torque by drivetrain topology (car_drivetrain.c:243-296)
    float frontTorqueNm = 0.0f;
    float rearTorqueNm = 0.0f;
    switch (tr.driveType) {
        case 1:  // FF
            frontTorqueNm = axleWheelTorqueNm;
            break;
        case 2: {  // 4WD VCD
            const float vcdNm = (car.axleSpeedMps[0] - car.axleSpeedMps[1]) * 180.0f * std::max(0.2f, tr.frontTorqueSplit);
            rearTorqueNm = clampf(vcdNm, -std::abs(axleWheelTorqueNm), std::abs(axleWheelTorqueNm));
            frontTorqueNm = axleWheelTorqueNm - rearTorqueNm;
            break;
        }
        case 3:  // 4WD Fixed
            frontTorqueNm = axleWheelTorqueNm * tr.frontTorqueSplit;
            rearTorqueNm = axleWheelTorqueNm - frontTorqueNm;
            break;
        case 4: {  // 4WD Active (ATTESA E-TS)
            float diff = car.axleSpeedMps[1] - car.axleSpeedMps[0];
            float sr = car.axleSpeedMps[1];
            if (sr < 0.0f) {
                diff = -diff;
                sr = -sr;
            }
            if (diff > 0.0f) {
                const float speedRamp = clampf(sr / 11.111f, 0.0f, 1.0f);  // 40 km/h saturation
                const float frontFrac = clampf(speedRamp * diff * 0.16f, 0.0f, 0.50f);
                frontTorqueNm = axleWheelTorqueNm * frontFrac;
                rearTorqueNm = axleWheelTorqueNm - frontTorqueNm;
                car.axleFlags[0] |= 4;
            } else {
                rearTorqueNm = axleWheelTorqueNm;
            }
            break;
        }
        default:  // 0: FR / MR
            rearTorqueNm = axleWheelTorqueNm;
            break;
    }

    outFrontDriveN = frontTorqueNm / tr.tireRadius[0];
    outRearDriveN = rearTorqueNm / tr.tireRadius[1];

    if (outFrontBrakeN > 0.0f) car.axleFlags[0] |= 2;
    if (outRearBrakeN > 0.0f) car.axleFlags[1] |= 2;
    if (!car.wheels[0].grounded && !car.wheels[1].grounded) car.axleFlags[0] |= 1;
    if (!car.wheels[2].grounded && !car.wheels[3].grounded) car.axleFlags[1] |= 1;
}

static void calcLongitudinalTireForces(CarDynamicsInternal& car, float savedSpeed,
                                       float& outFrontTireForceN, float& outRearTireForceN,
                                       float& outFrontBrakeTireN, float& outRearBrakeTireN) {
    int8_t dir[2] = {0, 0};
    int8_t sign[2] = {0, 0};
    const float slipF = calcWheelSlipRatioGT1(savedSpeed, car.axleSpeedMps[0], dir[0], sign[0]);
    const float slipR = calcWheelSlipRatioGT1(savedSpeed, car.axleSpeedMps[1], dir[1], sign[1]);

    car.wheels[0].slipRatio = car.wheels[1].slipRatio = slipF;
    car.wheels[2].slipRatio = car.wheels[3].slipRatio = slipR;

    const float muF = std::abs((dir[0] > 0 ? car.tires.driveLonCurveF : car.tires.brakeLonCurveF).eval(slipF));
    const float muR = std::abs((dir[1] > 0 ? car.tires.driveLonCurveR : car.tires.brakeLonCurveR).eval(slipR));

    const float loadF = car.wheels[0].effectiveGripN + car.wheels[1].effectiveGripN;
    const float loadR = car.wheels[2].effectiveGripN + car.wheels[3].effectiveGripN;

    const float fForce = muF * loadF * static_cast<float>(sign[0]);
    const float rForce = muR * loadR * static_cast<float>(sign[1]);

    outFrontTireForceN = (dir[0] > 0) ? fForce : 0.0f;
    outFrontBrakeTireN = (dir[0] > 0) ? 0.0f : fForce;
    outRearTireForceN = (dir[1] > 0) ? rForce : 0.0f;
    outRearBrakeTireN = (dir[1] > 0) ? 0.0f : rForce;
}

static void integrateAxleHalfStep(CarDynamicsInternal& car, int axle, float halfDt,
                                  float driveN, float brakeN, float tireForceN) {
    const int g = std::clamp<int>(car.gear, 0, car.trans.gearCount);
    const float effMass = (car.axleFlags[axle] & 8) ? car.trans.reflectedMassKg[g]
                                                    : car.trans.wheelEffMassKg[axle];
    if (car.axleFlags[axle] & (8 | 4)) {
        const float netForce = driveN - tireForceN;
        car.axleSpeedMps[axle] += (netForce / std::max(5.0f, effMass)) * halfDt;
    } else if (car.axleFlags[axle] & 2) {
        // Braked undriven axle still receives road tire reaction torque opposing brake lockup
        car.axleSpeedMps[axle] += (-tireForceN / std::max(5.0f, effMass)) * halfDt;
    }
    if (car.axleFlags[axle] & 2) {
        const float dv = (brakeN / std::max(5.0f, car.trans.wheelEffMassKg[axle])) * halfDt;
        if (car.axleSpeedMps[axle] > 0.0f) {
            car.axleSpeedMps[axle] = std::max(0.0f, car.axleSpeedMps[axle] - dv);
        } else if (car.axleSpeedMps[axle] < 0.0f) {
            car.axleSpeedMps[axle] = std::min(0.0f, car.axleSpeedMps[axle] + dv);
        }
    }
    car.axleSpeedMps[axle] = clampf(car.axleSpeedMps[axle], -130.0f, 150.0f);
}

void stepDrivetrainHalfSteps(CarDynamicsInternal& car, float dt,
                             float frontDriveN, float rearDriveN,
                             float frontBrakeN, float rearBrakeN) {
    // Surface rolling drag (softened off-road multipliers so touching grass/dirt slows smoothly)
    static constexpr std::array<float, 8> kSurfaceDragMult = {
        0.10f, 0.20f, 7.0f, 11.5f, 14.0f, 7.0f, 7.0f, 1.0f
    };
    static const PiecewiseCurve kRollingDragCurve{
        {0.0f, 1.111f, 5.556f, 16.111f, 32.222f, 55.556f, 85.556f, 111.111f},
        {0.0f, 0.002f, 0.010f, 0.015f, 0.032f, 0.072f, 0.144f, 0.255f},
        false, true
    };
    float weightedLoadN = 0.0f;
    for (int i = 0; i < 4; ++i) {
        const uint8_t sIdx = static_cast<uint8_t>(car.wheels[i].surface) & 7;
        weightedLoadN += car.wheels[i].totalLoadN * kSurfaceDragMult[sIdx];
    }
    const float rollCoeff = kRollingDragCurve.eval(std::abs(car.fwdSpeedMps));
    car.rollingDragN = (car.fwdSpeedMps > 0.01f) ? (-rollCoeff * weightedLoadN)
                     : ((car.fwdSpeedMps < -0.01f) ? (rollCoeff * weightedLoadN) : 0.0f);

    const float savedSpeed = car.fwdSpeedMps;
    const float halfDt1 = dt * 0.5f;
    const float halfDt2 = dt - halfDt1;

    float fTireDrive = 0.0f, rTireDrive = 0.0f, fTireBrake = 0.0f, rTireBrake = 0.0f;
    calcLongitudinalTireForces(car, savedSpeed, fTireDrive, rTireDrive, fTireBrake, rTireBrake);

    // 1st half-step + overshoot clamp (step_car_dynamics.c:137-162)
    std::array<float, 2> preAxle = car.axleSpeedMps;
    integrateAxleHalfStep(car, 0, halfDt1, frontDriveN, frontBrakeN, fTireDrive + fTireBrake);
    integrateAxleHalfStep(car, 1, halfDt1, rearDriveN, rearBrakeN, rTireDrive + rTireBrake);
    for (int a = 0; a < 2; ++a) {
        if (car.axleFlags[a] != 0) {
            if (preAxle[a] < savedSpeed && car.axleSpeedMps[a] > savedSpeed) car.axleSpeedMps[a] = savedSpeed;
            else if (preAxle[a] > savedSpeed && car.axleSpeedMps[a] < savedSpeed) car.axleSpeedMps[a] = savedSpeed;
        }
    }

    // Midpoint force re-evaluation
    calcLongitudinalTireForces(car, savedSpeed, fTireDrive, rTireDrive, fTireBrake, rTireBrake);
    car.frontDriveForceN = fTireDrive;
    car.rearDriveForceN = rTireDrive;
    car.frontBrakeForceN = fTireBrake;
    car.rearBrakeForceN = rTireBrake;

    // Unified single lateral tire model (friction-circle attenuated slip-angle force
    // crossfaded smoothly into low-speed viscous damping below 5 km/h).
    const float steerCos = std::cos(car.steerAngleRad);
    const float steerSin = std::sin(car.steerAngleRad);

    const float fLatScale = car.tires.latScaleCurveF.eval(std::abs(car.wheels[0].slipRatio));
    const float rLatScale = car.tires.latScaleCurveR.eval(std::abs(car.wheels[2].slipRatio));
    const float fGripSum = car.wheels[0].effectiveGripN + car.wheels[1].effectiveGripN;
    const float rGripSum = car.wheels[2].effectiveGripN + car.wheels[3].effectiveGripN;

    float frontSlipForceN = 0.0f;
    if (car.slipWeight[0] > 1e-4f) {
        const float relAng = wrapAngleRad((car.axleSpeedMps[0] >= 0.0f ? car.steerAngleRad : car.steerAngleRad + kPi) - car.slipAngleRad[0]);
        float folded = std::abs(relAng);
        if (folded > kPi * 0.5f) folded = kPi - folded;
        const float sign = (relAng >= 0.0f) ? 1.0f : -1.0f;
        const float mu = fLatScale * car.slipWeight[0] * sign * car.tires.slipAngleCurveF.eval(folded);
        frontSlipForceN = (car.axleSpeedMps[0] >= 0.0f) ? (mu * fGripSum) : -(mu * fGripSum);
    }

    float rearSlipForceN = 0.0f;
    if (car.slipWeight[1] > 1e-4f) {
        const float relAng = wrapAngleRad((car.axleSpeedMps[1] >= 0.0f ? 0.0f : kPi) - car.slipAngleRad[1]);
        float folded = std::abs(relAng);
        if (folded > kPi * 0.5f) folded = kPi - folded;
        const float sign = (relAng >= 0.0f) ? 1.0f : -1.0f;
        const float mu = rLatScale * car.slipWeight[1] * sign * car.tires.slipAngleCurveR.eval(folded);
        rearSlipForceN = (car.axleSpeedMps[1] >= 0.0f) ? (mu * rGripSum) : -(mu * rGripSum);
    }

    // Low-speed viscous lateral damping (calc_low_speed_lateral_damping, < 5 km/h = 1.389 m/s),
    // blended only by (1 - slipWeight) so forces never double-count.
    const float fSideSpeed = steerCos * car.axleSideSpeedMps[0] - steerSin * car.fwdSpeedMps;
    const float rSideSpeed = car.axleSideSpeedMps[1];
    auto lowSpeedLatDamp = [](float axleSpd, float sideSpd) -> float {
        if (std::abs(axleSpd) >= 1.389f) return 0.0f;
        const float vFactor = clampf(sideSpd * 3.6f, -2.0f, 2.0f);
        const float spdFade = (1.389f - std::abs(axleSpd)) / 1.389f;
        return -0.72f * spdFade * vFactor;
    };

    float frontDampN = 0.0f;
    if (car.slipWeight[0] < 1.0f && std::abs(car.axleSpeedMps[0]) < 1.389f &&
        std::abs(car.fwdSpeedMps - car.axleSpeedMps[0]) < 0.28f) {
        frontDampN = (1.0f - car.slipWeight[0]) * lowSpeedLatDamp(car.axleSpeedMps[0], fSideSpeed) * fGripSum;
    }
    float rearDampN = 0.0f;
    if (car.slipWeight[1] < 1.0f && std::abs(car.axleSpeedMps[1]) < 1.389f &&
        std::abs(car.fwdSpeedMps - car.axleSpeedMps[1]) < 0.28f) {
        rearDampN = (1.0f - car.slipWeight[1]) * lowSpeedLatDamp(car.axleSpeedMps[1], rSideSpeed) * rGripSum;
    }

    car.frontCorneringForceN = frontSlipForceN + frontDampN;
    car.rearCorneringForceN = rearSlipForceN + rearDampN;
    car.latForceN[0] = 0.0f;
    car.latForceN[1] = 0.0f;

    car.wheels[0].latForceCombined = car.wheels[1].latForceCombined = std::abs(car.frontCorneringForceN) * 0.5f;
    car.wheels[2].latForceCombined = car.wheels[3].latForceCombined = std::abs(car.rearCorneringForceN) * 0.5f;

    // Effective car inertial mass (including wheels)
    float effCarMass = car.massKg;
    if ((car.axleFlags[0] & 1) == 0 && !(car.axleFlags[0] & 0x0C)) effCarMass += car.trans.wheelEffMassKg[0];
    if ((car.axleFlags[1] & 1) == 0 && !(car.axleFlags[1] & 0x0C)) effCarMass += car.trans.wheelEffMassKg[1];
    const float invEffMass = 1.0f / std::max(200.0f, effCarMass);

    // Longitudinal integration (car_integrate_longitudinal.c)
    const float driveLongN = steerCos * fTireDrive + rTireDrive + car.rollingDragN + car.dragForceN;
    float longAccel = driveLongN * invEffMass;
    car.fwdSpeedMps += longAccel * dt;

    if (std::abs(car.fwdSpeedMps) > 1e-5f) {
        const float resistN = steerCos * fTireBrake + rTireBrake
                            - steerSin * car.frontCorneringForceN;
        const float resistAccel = resistN * invEffMass;
        const float nextSpd = car.fwdSpeedMps + resistAccel * dt;
        if ((car.fwdSpeedMps > 0.0f && nextSpd > 0.0f) || (car.fwdSpeedMps < 0.0f && nextSpd < 0.0f)) {
            longAccel += resistAccel;
            car.fwdSpeedMps = nextSpd;
        } else {
            longAccel = -savedSpeed / std::max(1e-4f, dt);
            car.fwdSpeedMps = 0.0f;
        }
    }
    car.fwdAccelMps2 = longAccel;

    // 2nd half-step axle integration with overshoot clamp
    preAxle = car.axleSpeedMps;
    integrateAxleHalfStep(car, 0, halfDt2, frontDriveN, frontBrakeN, fTireDrive + fTireBrake);
    integrateAxleHalfStep(car, 1, halfDt2, rearDriveN, rearBrakeN, rTireDrive + rTireBrake);
    for (int a = 0; a < 2; ++a) {
        if (car.axleFlags[a] != 0) {
            if (preAxle[a] < savedSpeed && car.axleSpeedMps[a] > savedSpeed) car.axleSpeedMps[a] = savedSpeed;
            else if (preAxle[a] > savedSpeed && car.axleSpeedMps[a] < savedSpeed) car.axleSpeedMps[a] = savedSpeed;
        }
    }

    // Yaw & lateral integration (car_integrate_yaw_and_lateral.c)
    // Project tire forces onto car right axis: F_right = F_tireRight * cos(steer) + F_tireFwd * sin(steer)
    const float totalFrontLat = steerCos * car.frontCorneringForceN + steerSin * (fTireDrive + fTireBrake);
    const float totalRearLat = car.rearCorneringForceN;

    if (car.airborne) {
        car.latAccelMps2 = 0.0f;
    } else {
        // Yaw moment in OpenXR: positive lateral force pushes +X (right),
        // so positive front lateral force rotates nose RIGHT (negative yaw around +Y).
        // Add speed-proportional tire/aero yaw-rate damping for smooth high-speed stability.
        const float yawDampCoeff = 1.35f + 0.030f * std::abs(car.fwdSpeedMps);
        const float yawDampingTorque = -car.yawVelRad * car.yawInertia * yawDampCoeff;
        float asmYawTorque = 0.0f;
        if (car.stabilityControl && std::abs(car.fwdSpeedMps) > 5.0f) {
            const float avgWear = 0.5f * (car.wheels[0].wearGrip + car.wheels[2].wearGrip);
            const float brakeMargin = (car.fwdAccelMps2 < -1.0f) ? clampf(-car.fwdAccelMps2 / 22.0f, 0.0f, 0.38f) : 0.0f;
            const float maxLatAccel = (1.22f - brakeMargin) * kGravityMps2 * avgWear;
            const float maxYawRate = maxLatAccel / std::max(5.0f, std::abs(car.fwdSpeedMps));
            const float rawTargetYaw = -(car.fwdSpeedMps / std::max(1.5f, car.wheelbase)) * std::tan(car.steerAngleRad);
            const float targetYawRate = clampf(rawTargetYaw, -maxYawRate, maxYawRate);
            const float yawErr = targetYawRate - car.yawVelRad;

            const float absRearSlip = std::abs(car.slipAngleRad[1]);
            const bool excessYaw = std::abs(car.yawVelRad) > std::abs(targetYawRate) + 0.04f;
            const bool wrongYawSign = (car.yawVelRad * targetYawRate < -0.01f);
            const bool counterSteering = (car.yawVelRad > 0.05f && car.steerAngleRad > 0.02f) ||
                                         (car.yawVelRad < -0.05f && car.steerAngleRad < -0.02f);

            if (absRearSlip > 0.14f || excessYaw || wrongYawSign || counterSteering) {
                float asmGain = 1.6f;
                if (absRearSlip > 0.14f) {
                    asmGain += clampf((absRearSlip - 0.14f) * 14.0f, 0.0f, 4.5f);
                }
                if (counterSteering) {
                    asmGain += 2.2f;
                }
                asmYawTorque = clampf(yawErr * car.yawInertia * asmGain,
                                      -car.yawInertia * 4.5f, car.yawInertia * 4.5f);
            }
        }
        const float yawMoment = -(totalFrontLat * car.frontArm - totalRearLat * car.rearArm) + yawDampingTorque + asmYawTorque;
        car.yawVelRad = clampf(car.yawVelRad + (yawMoment / car.yawInertia) * dt, -6.28f, 6.28f);
        car.latAccelMps2 = (-totalFrontLat - totalRearLat) / car.massKg;
    }

    // World velocity integration (car_integrate_world_velocity.c)
    Vec3 fwdAxis, rightAxis, upAxis;
    computeBasisFromEuler(car.pitchRad, car.rollRad, car.yawRad, fwdAxis, rightAxis, upAxis);

    const bool brakingAtStandstill =
        (car.slipWeight[0] <= 1e-4f && car.slipWeight[1] <= 1e-4f) &&
        (std::abs(car.fwdSpeedMps) < kStopSnapMps) &&
        ((car.axleFlags[0] & 2) || (car.axleFlags[1] & 2));

    if (brakingAtStandstill) {
        car.vel.x = 0.0f;
        car.vel.z = 0.0f;
        car.fwdSpeedMps = 0.0f;
        car.sideSpeedMps = 0.0f;
        car.fwdAccelMps2 = 0.0f;
        car.latAccelMps2 = 0.0f;
        car.yawVelRad = 0.0f;
    } else {
        // Note: lateral acceleration in body +X (right) = -latAccelMps2 because latForce resists +sideSpeed
        const Vec3 dv = fwdAxis * (car.fwdAccelMps2 * dt) + rightAxis * (-car.latAccelMps2 * dt);
        car.vel.x += dv.x;
        car.vel.z += dv.z;
    }

    // External collision push forces
    if (std::abs(car.extPushForceXZ.x) > 1e-3f || std::abs(car.extPushForceXZ.y) > 1e-3f) {
        car.vel.x += (car.extPushForceXZ.x / car.massKg) * dt;
        car.vel.z += (car.extPushForceXZ.y / car.massKg) * dt;
        car.extPushForceXZ = {0.0f, 0.0f};
    }

    // Velocity cap safety guard against NaN/explosion
    car.vel.x = clampf(car.vel.x, -160.0f, 160.0f);
    car.vel.y = clampf(car.vel.y, -60.0f, 60.0f);
    car.vel.z = clampf(car.vel.z, -160.0f, 160.0f);
}

void updateGearboxAndClutch(CarDynamicsInternal& car, const CarControlInput& input, bool isAuto, float dt) {
    const TransmissionModel& tr = car.trans;
    const int g = std::clamp<int>(car.gear, 0, tr.gearCount);
    const float ratio = tr.totalRatio[g];
    const float drivenSpeed = (tr.driveType == 1 || tr.driveType == 2) ? car.axleSpeedMps[0] : car.axleSpeedMps[1];
    const float drivenRad = (tr.driveType == 1 || tr.driveType == 2) ? tr.tireRadius[0] : tr.tireRadius[1];

    if (car.clutchState == 0) {
        const float engT = evalEngineTorque(car, dt);
        car.engineRpm += (engT / std::max(0.08f, car.engine.flywheelInertia)) * (60.0f / (2.0f * kPi)) * dt;
        car.engineRpm = clampf(car.engineRpm, car.engine.idleRpm, car.engine.maxRpm + 100.0f);
    } else {
        float wheelRpm = (drivenSpeed * ratio * 60.0f) / (2.0f * kPi * drivenRad);
        if (g == 0) wheelRpm = -wheelRpm;
        if (car.clutchState == 1) {
            car.engineRpm = wheelRpm;
        }
        car.engineRpm = clampf(car.engineRpm, car.engine.idleRpm, car.engine.maxRpm + 100.0f);
    }

    if (input.gridHold) {
        car.reverseHoldTimerSec = 0.0f;
        return;
    }

    int8_t nextGear = -1;
    if (isAuto) {
        const bool aiReversing = !car.exportedState.isPlayer && (car.ai.recoveryState == 2);
        const bool allowReverse = car.exportedState.isPlayer || aiReversing;
        if (g == 0) {
            car.reverseHoldTimerSec = 0.0f;
            if (aiReversing) {
                // Stay in Reverse while AI recoveryState == 2
            } else if (car.exportedState.isPlayer) {
                if (input.throttle > 0.05f || (input.brake <= 0.05f && car.fwdSpeedMps >= 0.30f)) {
                    nextGear = 1;
                }
            } else if (car.fwdSpeedMps >= 0.30f || car.throttlePedal > 0.10f || !allowReverse) {
                nextGear = 1;
            }
        } else {
            if (aiReversing && car.fwdSpeedMps < 0.28f && car.brakePedal > 0.25f && car.throttlePedal < 0.05f) {
                nextGear = 0;
            } else if (car.exportedState.isPlayer &&
                       std::abs(car.fwdSpeedMps) < 1.5f &&
                       input.brake > 0.35f &&
                       input.throttle < 0.05f) {
                car.reverseHoldTimerSec += dt;
                if (car.reverseHoldTimerSec >= 0.35f) {
                    nextGear = 0;
                    car.reverseHoldTimerSec = 0.0f;
                }
            } else {
                car.reverseHoldTimerSec = 0.0f;
            }

            if (nextGear == -1 && g < tr.gearCount) {
                const float emergencyTopMps = ((car.engine.maxRpm + 1000.0f) / 60.0f) * (2.0f * kPi * drivenRad) / ratio;
                if (car.fwdSpeedMps > emergencyTopMps) {
                    nextGear = static_cast<int8_t>(g + 1);
                } else if (car.clutchState == 1 && car.engineRpm > tr.shiftUpRpm[g]) {
                    // Wheelspin upshift lock (car_select_gear.c:66-101)
                    bool excessSpin = false;
                    int wStart = 2;
                    int wEnd = 4;
                    if (tr.driveType == 1 || tr.driveType == 2) {
                        wStart = 0;
                        wEnd = 2;
                    } else if (tr.driveType == 3) {
                        wStart = 0;
                        wEnd = 4;
                    }
                    for (int w = wStart; w < wEnd; ++w) {
                        if (car.wheels[w].grounded && car.wheels[w].slipRatio < -0.18f) {
                            excessSpin = true;
                        }
                    }
                    if (!excessSpin) {
                        nextGear = static_cast<int8_t>(g + 1);
                    }
                }
            }
            if (nextGear == -1 && g > 1 && car.clutchState == 1 && car.engineRpm < tr.shiftDownRpm[g]) {
                nextGear = static_cast<int8_t>(g - 1);
            }
        }
    } else {
        // Manual shifting with edge detection
        const bool upEdge = input.shiftUp && !car.prevShiftUp;
        const bool downEdge = input.shiftDown && !car.prevShiftDown;
        car.prevShiftUp = input.shiftUp;
        car.prevShiftDown = input.shiftDown;

        if (upEdge && g < tr.gearCount) {
            nextGear = static_cast<int8_t>(g + 1);
        } else if (downEdge && g > 0) {
            if (g == 1 && std::abs(car.fwdSpeedMps) < 2.0f) {
                nextGear = 0;
            } else if (g >= 2) {
                nextGear = static_cast<int8_t>(g - 1);
            }
        }
    }

    if (nextGear != -1 && nextGear != car.gear) {
        car.gear = nextGear;
        if (car.clutchState != 0) {
            const bool revMatchShift = (std::abs(car.fwdSpeedMps) > 2.778f);
            car.clutchState = revMatchShift ? 3 : 2;
            car.shiftTimerSec = revMatchShift ? 0.12f : 0.0f;
        }
    }
}

}  // namespace turismo::phys_detail
