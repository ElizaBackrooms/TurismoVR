#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "turismo/car_loader.h"
#include "turismo/course_loader.h"
#include "turismo/types.h"

namespace turismo {

struct CarControlInput {
    float throttle = 0.0f;      // [0, 1]
    float brake = 0.0f;         // [0, 1]
    float steer = 0.0f;         // [-1, +1] (-1 = full left, +1 = full right)
    float handbrake = 0.0f;     // [0, 1]
    bool shiftUp = false;
    bool shiftDown = false;
    bool autoTransmission = true;
    bool absEnabled = true;
    bool tcsEnabled = true;
    bool stabilityControlEnabled = true;
    bool gridHold = false;
};

struct WheelState {
    Pose worldPose;
    Vec3 localOffset;
    float compressionMeters = 0.0f;
    float spinAngleRad = 0.0f;
    float steerAngleRad = 0.0f;
    float slipRatio = 0.0f;
    float slipAngleRad = 0.0f;
    float tireLoadN = 0.0f;
    float tireTemp = -30000.0f;
    float tireGripFactor = 1.0f;
    SurfaceType surface = SurfaceType::Asphalt;
    bool grounded = true;
    bool smokeActive = false;
    float skidVolume = 0.0f;  // [0, 1]
};

struct CarPhysicsState {
    uint8_t slotIndex = 0;
    bool isPlayer = false;

    Pose chassisPose;
    Pose bodyPose;
    Pose prevBodyPose;
    std::array<Pose, 4> prevWheelPoses;

    Vec3 velocityWorld;
    float forwardSpeedMps = 0.0f;
    float lateralSpeedMps = 0.0f;
    float speedometerKmh = 0.0f;
    float speedometerMph = 0.0f;

    float engineRpm = 900.0f;
    float turboBoostBar = 0.0f;
    std::array<float, 2> turboSpool{0.0f, 0.0f};
    bool blowoffTriggered = false;
    bool revLimiterActive = false;

    int8_t gear = 1;           // 0 = Reverse, 1..6 = forward
    uint8_t clutchState = 1;   // 0=open, 1=locked, 2=launch, 3=rev-match
    float steerAngleRad = 0.0f;
    float pitchRad = 0.0f;
    float rollRad = 0.0f;

    float slipstreamFactor = 0.0f;  // [0, 1]; 1.0 = full 75% aero drag/downforce cut
    float impactImpulse = 0.0f;     // [0, 1] transient hit spike for haptics/vignette
    float rumbleIntensity = 0.0f;   // [0, 1] continuous kerb/slip rumble

    std::array<WheelState, 4> wheels;  // 0=FL, 1=FR, 2=RL, 3=RR

    uint16_t currentSector = 0;
    float lapDistanceMeters = 0.0f;
    int32_t currentLap = 1;
    int32_t rank = 1;
    bool finished = false;
    double currentLapTimeSec = 0.0;
    double bestLapTimeSec = 0.0;
    double totalRaceTimeSec = 0.0;
};

struct SurfaceQueryResult {
    bool hit = false;
    float groundHeightMeters = 0.0f;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    SurfaceType surface = SurfaceType::Asphalt;
    uint8_t surfaceDetail = 0;
    bool isPitLane = false;
    uint16_t sectorIndex = 0;
};

struct WallHitResult {
    bool hit = false;
    float hitFraction = 1.0f;
    Vec2 hitNormal{0.0f, 0.0f};
    uint8_t cornerMask = 0;
};

class PhysicsWorld {
public:
    PhysicsWorld();
    ~PhysicsWorld();
    PhysicsWorld(PhysicsWorld&&) noexcept;
    PhysicsWorld& operator=(PhysicsWorld&&) noexcept;
    PhysicsWorld(const PhysicsWorld&) = delete;
    PhysicsWorld& operator=(const PhysicsWorld&) = delete;

    void reset(const CourseModel& course,
               const std::vector<CarSpecInfo>& cars,
               uint8_t playerSlot = 0);

    // Enables AI control of the player slot for automated demo/trailer captures.
    void setPlayerAutopilot(bool enabled);
    bool isPlayerAutopilot() const;

    // Fixed 60Hz dynamics step (advances all cars, AI, collisions, lap progress).
    void step(float dtSec, const CarControlInput& playerInput);

    SurfaceQueryResult querySurface(const Vec3& worldPos, uint16_t hintSector = 0) const;
    WallHitResult probeWallSweep(const Vec2& prevPosXZ,
                                 const Vec2& curPosXZ,
                                 uint16_t hintSector = 0) const;

    uint32_t carCount() const;
    const CarPhysicsState& car(uint32_t index) const;
    CarPhysicsState& carMutable(uint32_t index);

    Pose interpolatedBodyPose(uint32_t index, float alpha) const;
    Pose interpolatedWheelPose(uint32_t index, uint32_t wheelIdx, float alpha) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace turismo
