#pragma once

#include <cstdint>

#include "turismo/physics.h"
#include "turismo/types.h"

namespace turismo {

enum class SteeringMode : uint8_t {
    DualBoth = 0,
    ThumbstickOnly = 1,
    VirtualWheelOnly = 2
};

struct HandState {
    bool active = false;
    Pose aimPose;
    Pose gripPose;
    Vec2 thumbstick;       // x: [-1, 1] left/right, y: [-1, 1] down/up
    float trigger = 0.0f;  // [0, 1]
    float grip = 0.0f;     // [0, 1]
    bool primaryButton = false;    // A / X
    bool secondaryButton = false;  // B / Y
    bool thumbstickClick = false;
    bool menuButton = false;
};

struct VrRawInput {
    Pose headPose;
    HandState leftHand;
    HandState rightHand;
    double predictedDisplayTimeSec = 0.0;
};

struct SeatCalibration {
    Vec3 seatOffsetMeters{0.0f, 0.0f, 0.0f};  // +Y up, -Z forward
    float yawOffsetRad = 0.0f;
    Pose recenterOrigin;
};

struct VirtualWheelState {
    Vec3 hubCarLocal{-0.33f, 0.88f, -0.25f};
    float radiusMeters = 0.165f;
    float maxLockAngleRad = 2.61799f;  // 150 deg each way
    bool leftGrabbed = false;
    bool rightGrabbed = false;
    float wheelAngleRad = 0.0f;        // negative = left, positive = right
    float normalizedSteer = 0.0f;      // [-1, +1]
    float leftGrabStartHandAngle = 0.0f;
    float leftGrabStartWheelAngle = 0.0f;
    float rightGrabStartHandAngle = 0.0f;
    float rightGrabStartWheelAngle = 0.0f;
    bool leftHandActive = false;
    bool rightHandActive = false;
    bool leftNearRim = false;
    bool rightNearRim = false;
    Vec3 leftHandCarLocal{};
    Vec3 rightHandCarLocal{};
    float leftGrabRelAngle = 0.0f;
    float rightGrabRelAngle = 0.0f;
};

struct HapticPulse {
    float leftAmplitude = 0.0f;
    float rightAmplitude = 0.0f;
    float durationSec = 0.02f;
    float frequencyHz = 160.0f;
};

class VrInputProcessor {
public:
    void setSteeringMode(SteeringMode mode) { steeringMode_ = mode; }
    SteeringMode steeringMode() const { return steeringMode_; }

    void setVirtualWheelSensitivity(float sens);
    float virtualWheelSensitivity() const;

    void configureWheel(const Vec3& hubCarLocal, float radiusMeters = 0.165f);
    void recenter(const Pose& headPose);
    void adjustSeat(float deltaForeAftMeters, float deltaHeightMeters);
    void resetSeat();

    const SeatCalibration& seatCalibration() const { return seat_; }
    const VirtualWheelState& virtualWheel() const { return wheel_; }

    CarControlInput updateDrivingInput(const VrRawInput& raw,
                                       const Pose& carBodyPose,
                                       const Pose& cameraAnchorPose,
                                       float dtSec);

    HapticPulse computeDrivingHaptics(const CarPhysicsState& carState,
                                      bool gearShifted) const;

    // Pure math helper: computes signed wheel-plane angle [-pi, pi] of hand relative to hub.
    static float computeWheelPlaneAngle(const Vec3& wheelHubCarLocal,
                                        const Vec3& handCarLocal);

private:
    SteeringMode steeringMode_ = SteeringMode::DualBoth;
    SeatCalibration seat_{};
    VirtualWheelState wheel_{};
    bool prevLeftA_ = false;
    bool prevRightA_ = false;
    bool prevLeftB_ = false;
    bool prevRightB_ = false;
    bool prevStickClick_ = false;
    float virtualWheelSensitivity_ = 0.55f;
    float filteredWheelSteer_ = 0.0f;
};

}  // namespace turismo
