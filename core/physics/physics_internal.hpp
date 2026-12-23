#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "turismo/car_loader.h"
#include "turismo/course_loader.h"
#include "turismo/physics.h"
#include "turismo/types.h"

namespace turismo::phys_detail {

inline constexpr float kGravityMps2 = 9.80005f;
inline constexpr float kAirDensityHalfEff = 0.40f;  // GT1: 3276/4096/2 = 0.40
inline constexpr float kSlipstreamMinDrag = 0.25f;  // 75% drag & downforce cut
inline constexpr float kSlipstreamTriggerMps = 27.7778f;  // 100 km/h
inline constexpr float kMinCollisionBounceMps = 1.3889f;  // 5.0 km/h
inline constexpr float kStopSnapMps = 0.2778f;            // 1.0 km/h
inline constexpr float kMaxPitchRollRad = kPi * 0.25f;    // +-45 deg

// Safe finite check & clamp helpers so NaN/Inf can never propagate.
inline float safeFinite(float v, float fallback = 0.0f) {
    return std::isfinite(v) ? v : fallback;
}

inline double safeFiniteD(double v, double fallback = 0.0) {
    return std::isfinite(v) ? v : fallback;
}

inline float clampf(float v, float lo, float hi) {
    if (!std::isfinite(v)) return lo;
    return std::max(lo, std::min(v, hi));
}

inline float wrapAngleRad(float a) {
    if (!std::isfinite(a)) return 0.0f;
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

struct PiecewiseCurve {
    std::vector<float> xs;
    std::vector<float> ys;
    bool extrapLo = false;
    bool extrapHi = false;

    float eval(float x) const {
        if (xs.empty() || ys.empty() || xs.size() != ys.size()) return 0.0f;
        const size_t n = xs.size();
        if (n == 1) return ys[0];
        if (x <= xs[0]) {
            if (extrapLo && x != xs[0]) {
                const float dx = xs[1] - xs[0];
                if (std::abs(dx) > 1e-6f) {
                    return ys[0] + (ys[1] - ys[0]) * ((x - xs[0]) / dx);
                }
            }
            return ys[0];
        }
        if (x >= xs[n - 1]) {
            if (extrapHi && x != xs[n - 1]) {
                const float dx = xs[n - 1] - xs[n - 2];
                if (std::abs(dx) > 1e-6f) {
                    return ys[n - 1] + (ys[n - 1] - ys[n - 2]) * ((x - xs[n - 1]) / dx);
                }
            }
            return ys[n - 1];
        }
        // Binary search
        size_t lo = 0;
        size_t hi = n - 1;
        while (hi - lo > 1) {
            const size_t mid = (lo + hi) >> 1;
            if (x < xs[mid]) {
                hi = mid;
            } else {
                lo = mid;
            }
        }
        const float dx = xs[hi] - xs[lo];
        if (std::abs(dx) <= 1e-6f) return ys[lo];
        const float t = (x - xs[lo]) / dx;
        return ys[lo] + t * (ys[hi] - ys[lo]);
    }
};

struct SuspSpecModel {
    float minComp = -0.07f;
    float maxComp = 0.06f;
    float staticComp = -0.03f;
    float rideOffset = 0.05f;
    float kSpring = 42000.0f;  // N/m per corner
    float kBump = 180000.0f;   // N/m^2 progressive bump stop
    float arbK = 95000.0f;     // N/m^2 quadratic anti-roll bar
    float unsprungMass = 32.0f;
    float preload = 313.6f;    // unsprung * g

    // 6-regime asymmetric damper curve (compression velocity m/s -> N)
    float dNegSpeed1 = 0.09f;
    float dNegSpeed2 = 0.30f;
    float dNegForce1 = 1900.0f;
    float dNegForce2 = 3400.0f;
    float dNegSlope1 = 21111.0f;
    float dNegSlope2 = 7142.0f;

    float dPosSpeed1 = 0.08f;
    float dPosSpeed2 = 0.28f;
    float dPosForce1 = 1500.0f;
    float dPosForce2 = 2700.0f;
    float dPosSlope1 = 18750.0f;
    float dPosSlope2 = 6000.0f;
};

struct TurboStage {
    bool active = false;
    float centerRpm = 3500.0f;
    float height = 0.0f;     // dimensionless boost multiplier contribution
    float spoolRate = 2.8f;  // 1/s first-order response
};

struct EngineModel {
    PiecewiseCurve torqueCurve;  // rpm -> Nm (at full boost)
    float idleRpm = 900.0f;
    float redlineRpm = 7000.0f;
    float maxRpm = 8000.0f;
    float peakTorqueNm = 240.0f;
    float engineBrakeAtMaxNm = 45.0f;
    float flywheelInertia = 0.26f;  // kg*m^2
    bool hasTurbo = false;
    float boostLimit = 0.0f;
    std::array<TurboStage, 2> turbos;
};

struct TransmissionModel {
    uint8_t driveType = 0;  // 0=FR/MR, 1=FF, 2=4WD_VCD, 3=4WD_FIXED, 4=4WD_ACTIVE
    uint8_t gearCount = 5;
    float frontTorqueSplit = 0.0f;
    float finalDrive = 4.10f;
    std::array<float, 8> gearRatios{};
    std::array<float, 8> totalRatio{};
    std::array<float, 8> shiftUpRpm{};
    std::array<float, 8> shiftDownRpm{};
    std::array<float, 8> reflectedMassKg{};  // effective inertia reflected to wheel
    std::array<float, 2> tireRadius{0.31f, 0.31f};
    std::array<float, 2> wheelEffMassKg{24.0f, 24.0f};
    float vcdStiffness = 1.0f;
};

struct TireModel {
    // Slip ratio [0..1] -> mu for drive and brake
    PiecewiseCurve driveLonCurveF;
    PiecewiseCurve brakeLonCurveF;
    PiecewiseCurve driveLonCurveR;
    PiecewiseCurve brakeLonCurveR;
    // Slip angle [0..pi/2] -> lateral mu
    PiecewiseCurve slipAngleCurveF;
    PiecewiseCurve slipAngleCurveR;
    // Longitudinal slip [0..1] -> lateral scale factor [0..1]
    PiecewiseCurve latScaleCurveF;
    PiecewiseCurve latScaleCurveR;
    // Load sensitivity: vertical load (N) -> effective grip (N)
    PiecewiseCurve loadGripCurveF;
    PiecewiseCurve loadGripCurveR;
    // Camber angle (rad) -> grip scale
    PiecewiseCurve camberCurveF;
    PiecewiseCurve camberCurveR;

    float drivePeakSlipF = 0.12f;
    float brakePeakSlipF = 0.14f;
    float drivePeakSlipR = 0.12f;
    float brakePeakSlipR = 0.14f;

    float staticCamberF = 0.015f;
    float staticCamberR = 0.018f;
};

struct WheelInternal {
    float comp = -0.03f;
    float compVel = 0.0f;
    float springForce = 0.0f;
    float damperForce = 0.0f;
    float totalLoadN = 3000.0f;
    float effectiveGripN = 3000.0f;
    float groundHeight = 0.0f;
    float rippleHeight = 0.0f;
    float rippleAmp = 1.0f;
    float spinAngle = 0.0f;
    float slipRatio = 0.0f;
    float latForceCombined = 0.0f;
    float tireTemp = -30000.0f;
    float wearGrip = 0.90f;
    SurfaceType surface = SurfaceType::Asphalt;
    uint8_t surfaceDetail = 0;
    bool isPitLane = false;
    bool grounded = true;
    uint8_t smoke = 0;
    float smokeTimer = 0.0f;
    float skidVolume = 0.0f;
};

struct AiDriverInternal {
    uint8_t activeLine = 0;
    uint16_t waypointIdx = 0;
    uint8_t recoveryState = 0;  // 0=normal, 1=turnaround/brake, 2=reverse
    float laneOffsetMeters = 0.0f;
    float targetSpeedMps = 40.0f;
    float brakeDemand = 0.0f;
    float threat = 0.0f;
    std::array<int8_t, 8> zones{};
    float graceTimerSec = 0.0f;
    float catchupSpeedScale = 1.0f;
};

struct CarDynamicsInternal {
    CarSpecInfo spec;
    EngineModel engine;
    TransmissionModel trans;
    TireModel tires;
    SuspSpecModel suspF;
    SuspSpecModel suspR;

    float frontLen = 2.1f;
    float rearLen = 2.1f;
    float halfWidth = 0.875f;
    float height = 1.30f;
    float frontArm = 1.30f;
    float rearArm = 1.30f;
    float wheelbase = 2.60f;
    float halfTrack = 0.76f;
    float cgHeight = 0.50f;
    float massKg = 1200.0f;
    float sprungMassKg = 1072.0f;
    float yawInertia = 1950.0f;
    float pitchInertia = 1850.0f;
    float rollInertia = 520.0f;

    float dragK = 0.29f;
    float downforceKF = 0.0f;
    float downforceKR = 0.0f;
    float maxBrakeTorqueF = 3200.0f;
    float maxBrakeTorqueR = 2300.0f;
    float handbrakeTorqueR = 2900.0f;
    float absGainF = 7.0f;
    float absGainR = 7.0f;
    float topSpeedMps = 70.0f;

    // World kinematics (OpenXR Y-up, -Z forward, right-handed)
    Vec3 pos{0.0f, 0.0f, 0.0f};
    Vec2 prevPosXZ{0.0f, 0.0f};
    Vec3 vel{0.0f, 0.0f, 0.0f};
    float yawRad = 0.0f;   // 0 = facing -Z; positive = rotated left (+CCW around +Y)
    float pitchRad = 0.0f; // positive = nose up
    float rollRad = 0.0f;  // positive = rolling right (right side drops)
    float yawVelRad = 0.0f;
    float pitchVelRad = 0.0f;
    float rollVelRad = 0.0f;

    // Local body-frame kinematics
    float fwdSpeedMps = 0.0f;
    float sideSpeedMps = 0.0f;
    float fwdAccelMps2 = 0.0f;
    float latAccelMps2 = 0.0f;
    std::array<float, 2> axleSpeedMps{0.0f, 0.0f};
    std::array<float, 2> axleSideSpeedMps{0.0f, 0.0f};
    std::array<float, 2> slipAngleRad{0.0f, 0.0f};
    std::array<float, 2> slipWeight{0.0f, 0.0f};
    std::array<uint8_t, 2> axleFlags{0, 0};

    // Drivetrain / controls
    float throttlePedal = 0.0f;
    float throttle = 0.0f;
    float brakePedal = 0.0f;
    float brakeF = 0.0f;
    float brakeR = 0.0f;
    float handbrake = 0.0f;
    bool stabilityControl = true;
    float steerAngleRad = 0.0f;
    float steerVelRad = 0.0f;
    float maxSteerRad = 0.56f;  // ~32 deg

    int8_t gear = 1;
    uint8_t clutchState = 1;
    uint8_t shiftLock = 0;
    float shiftTimerSec = 0.0f;
    float reverseHoldTimerSec = 0.0f;
    bool prevShiftUp = false;
    bool prevShiftDown = false;
    float engineRpm = 900.0f;
    std::array<float, 2> turboSpoolRpm{0.0f, 0.0f};
    float boostRatio = 1.0f;
    float turboBoostBar = 0.0f;
    int8_t blowoffLatch = -1;
    bool blowoffTriggered = false;
    bool revCut = false;

    // Forces & aero
    float dragForceN = 0.0f;
    float rollingDragN = 0.0f;
    float downforceFN = 0.0f;
    float downforceRN = 0.0f;
    float frontDriveForceN = 0.0f;
    float rearDriveForceN = 0.0f;
    float frontBrakeForceN = 0.0f;
    float rearBrakeForceN = 0.0f;
    float frontCorneringForceN = 0.0f;
    float rearCorneringForceN = 0.0f;
    std::array<float, 2> latForceN{0.0f, 0.0f};
    float slipstreamIn = 0.0f;
    float slipstream = 0.0f;

    // Collisions & feedback
    Vec2 extPushForceXZ{0.0f, 0.0f};
    float impactRaw = 0.0f;
    float impactTimer = 0.0f;
    float rumbleIntensity = 0.0f;
    bool airborne = false;
    bool inPitCorridor = false;

    std::array<WheelInternal, 4> wheels;
    std::array<Vec2, 4> prevCornersXZ;
    std::array<Vec2, 4> curCornersXZ;

    // Course progress
    uint16_t currentSector = 0;
    float lapDistanceMeters = 0.0f;
    float prevLapDistanceMeters = 0.0f;
    int32_t currentLap = 1;
    int32_t effectiveLap = 1;
    bool reverseLapFlag = false;
    int32_t rank = 1;
    bool finished = false;
    double currentLapTimeSec = 0.0;
    double bestLapTimeSec = 0.0;
    double totalRaceTimeSec = 0.0;

    AiDriverInternal ai;
    CarPhysicsState exportedState;
};

struct CourseSpatialIndex {
    float cellSize = 16.0f;
    float minX = -500.0f;
    float minZ = -500.0f;
    int gridW = 1;
    int gridH = 1;
    std::vector<std::vector<uint32_t>> triCells;
    std::vector<std::vector<uint32_t>> wallCells;
    std::vector<std::vector<uint32_t>> sectorTris;
    std::vector<std::vector<uint32_t>> sectorWalls;
    std::vector<Aabb> triBounds;
    bool built = false;

    void build(const CourseModel& course);
    SurfaceQueryResult querySurface(const CourseModel& course,
                                    const Vec3& worldPos,
                                    uint16_t hintSector) const;
    WallHitResult probeWallSweep(const CourseModel& course,
                                 const Vec2& prevPosXZ,
                                 const Vec2& curPosXZ,
                                 uint16_t hintSector) const;
};

// Coordinate helpers (OpenXR: Y-up, +X right, -Z forward, yaw=0 -> -Z)
inline void computeBasisFromEuler(float pitchRad, float rollRad, float yawRad,
                                  Vec3& outForward, Vec3& outRight, Vec3& outUp) {
    // Yaw around +Y (positive = left / CCW from above)
    // Pitch around local +X (positive = nose up)
    // Roll around local forward -Z (positive = roll right)
    const Quat qYaw = Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad);
    const Quat qPitch = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, pitchRad);
    const Quat qRoll = Quat::fromAxisAngle({0.0f, 0.0f, -1.0f}, rollRad);
    const Quat q = (qYaw * qPitch * qRoll).normalized();
    outRight = q.rotate({1.0f, 0.0f, 0.0f}).normalized();
    outUp = q.rotate({0.0f, 1.0f, 0.0f}).normalized();
    outForward = q.rotate({0.0f, 0.0f, -1.0f}).normalized();
}

inline Quat quatFromBasis(const Vec3& right, const Vec3& up, const Vec3& forward) {
    const Vec3 colX = right.normalized();
    const Vec3 colY = up.normalized();
    const Vec3 colZ = (-forward).normalized();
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

// Subsystem initialization & step functions
void initCarDynamics(CarDynamicsInternal& car, const CarSpecInfo& spec, uint8_t slotIndex, bool isPlayer);
void updateCarAerodynamics(CarDynamicsInternal& car, float dt);
void evalCarEngineAndClutch(CarDynamicsInternal& car, float dt,
                            float& outFrontDriveN, float& outRearDriveN,
                            float& outFrontBrakeN, float& outRearBrakeN);
void applyPlayerControlsAndAssists(CarDynamicsInternal& car, const CarControlInput& input, float dt);
void applyAbs(CarDynamicsInternal& car);
void applyTcs(CarDynamicsInternal& car);
void stepDrivetrainHalfSteps(CarDynamicsInternal& car, float dt,
                             float frontDriveN, float rearDriveN,
                             float frontBrakeN, float rearBrakeN);
void updateGearboxAndClutch(CarDynamicsInternal& car, const CarControlInput& input, bool isAuto, float dt);
void updateTireWear(CarDynamicsInternal& car, float dt);
void updateWheelLoadsAndSlipAngles(CarDynamicsInternal& car);
void updateCarSuspensions(std::vector<CarDynamicsInternal>& cars, float dt);
void updateWheelContacts(CarDynamicsInternal& car, const CourseModel& course, const CourseSpatialIndex& spatial);
void updateCarBodyPoseAndTelemetry(CarDynamicsInternal& car, float dt);

// Course & collision
uint16_t updateCourseSector(const CourseModel& course, uint16_t sector, const Vec3& pos);
float computeCourseDistance(const CourseModel& course, uint16_t& inOutSector, const Vec3& pos);
void updateCarCornersXZ(CarDynamicsInternal& car);
void stepCarCollisions(std::vector<CarDynamicsInternal>& cars,
                       const CourseModel& course,
                       const CourseSpatialIndex& spatial,
                       float dt);

// AI driver
void initAiDriver(CarDynamicsInternal& car, const CourseModel& course);
CarControlInput computeAiControl(CarDynamicsInternal& car,
                                 const CourseModel& course,
                                 const CourseSpatialIndex& spatial,
                                 float dt);

}  // namespace turismo::phys_detail
