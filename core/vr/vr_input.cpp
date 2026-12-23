#include "turismo/vr_input.h"

#include <algorithm>
#include <cmath>

namespace turismo {

namespace {

constexpr float kTwoPi = 2.0f * kPi;
constexpr float kThumbstickDeadzone = 0.06f;
constexpr float kMaxSeatHeightMeters = 0.25f;
constexpr float kMaxSeatForeAftMeters = 0.35f;
constexpr float kWheelGrabEngage = 0.65f;
constexpr float kWheelGrabRelease = 0.45f;
constexpr float kWheelGrabRadiusMargin = 0.09f;
constexpr float kWheelGrabMaxZDelta = 0.12f;
constexpr float kWheelMaxLockRad = 3.665f;  // 210 deg each way
constexpr float kWheelFilterRate = 14.0f;
constexpr float kWheelCenterDeadzone = 0.03f;
constexpr float kWheelDeltaMaxPerFrame = 0.16f;
constexpr float kThumbstickWheelMaxRad = 1.65f;
constexpr float kThumbstickWheelFollowRate = 16.0f;
constexpr float kWheelCenterDecayRate = 6.0f;

float wrapAnglePi(float angle) {
    while (angle > kPi) {
        angle -= kTwoPi;
    }
    while (angle < -kPi) {
        angle += kTwoPi;
    }
    return angle;
}

float applyDeadzone(float value, float deadzone) {
    const float absVal = std::abs(value);
    if (absVal <= deadzone || !std::isfinite(value)) {
        return 0.0f;
    }
    const float scaled = (absVal - deadzone) / (1.0f - deadzone);
    return std::copysign(std::clamp(scaled, 0.0f, 1.0f), value);
}

Pose extractYawOrigin(const Pose& headPose) {
    const Vec3 fwd = headPose.orientation.rotate({0.0f, 0.0f, -1.0f});
    const float horizSq = fwd.x * fwd.x + fwd.z * fwd.z;
    float yawRad = 0.0f;
    if (horizSq > 1e-6f) {
        yawRad = std::atan2(-fwd.x, -fwd.z);
    }
    return {Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad), headPose.position};
}

}  // namespace

void VrInputProcessor::setVirtualWheelSensitivity(float sens) {
    if (std::isfinite(sens)) {
        virtualWheelSensitivity_ = std::clamp(sens, 0.2f, 1.5f);
    }
}

float VrInputProcessor::virtualWheelSensitivity() const {
    return virtualWheelSensitivity_;
}

void VrInputProcessor::configureWheel(const Vec3& hubCarLocal, float radiusMeters) {
    wheel_.hubCarLocal = hubCarLocal;
    wheel_.radiusMeters = std::max(0.08f, radiusMeters);
    wheel_.maxLockAngleRad = kWheelMaxLockRad;
}

void VrInputProcessor::recenter(const Pose& headPose) {
    seat_.recenterOrigin = headPose;
    const Vec3 fwd = headPose.orientation.rotate({0.0f, 0.0f, -1.0f});
    const float horizSq = fwd.x * fwd.x + fwd.z * fwd.z;
    seat_.yawOffsetRad = (horizSq > 1e-6f) ? std::atan2(-fwd.x, -fwd.z) : 0.0f;
}

void VrInputProcessor::adjustSeat(float deltaForeAftMeters, float deltaHeightMeters) {
    if (std::isfinite(deltaForeAftMeters)) {
        seat_.seatOffsetMeters.z = std::clamp(
            seat_.seatOffsetMeters.z + deltaForeAftMeters,
            -kMaxSeatForeAftMeters,
            kMaxSeatForeAftMeters);
    }
    if (std::isfinite(deltaHeightMeters)) {
        seat_.seatOffsetMeters.y = std::clamp(
            seat_.seatOffsetMeters.y + deltaHeightMeters,
            -kMaxSeatHeightMeters,
            kMaxSeatHeightMeters);
    }
}

void VrInputProcessor::resetSeat() {
    seat_.seatOffsetMeters = {0.0f, 0.0f, 0.0f};
    seat_.yawOffsetRad = 0.0f;
}

float VrInputProcessor::computeWheelPlaneAngle(const Vec3& wheelHubCarLocal,
                                               const Vec3& handCarLocal) {
    const float dx = handCarLocal.x - wheelHubCarLocal.x;
    const float dy = handCarLocal.y - wheelHubCarLocal.y;
    if (!std::isfinite(dx) || !std::isfinite(dy) || (dx * dx + dy * dy) < 1e-6f) {
        return 0.0f;
    }
    // 12 o'clock (+Y) = 0 rad; clockwise toward +X = positive (right turn).
    return std::atan2(dx, dy);
}

CarControlInput VrInputProcessor::updateDrivingInput(const VrRawInput& raw,
                                                     const Pose& carBodyPose,
                                                     const Pose& cameraAnchorPose,
                                                     float dtSec) {
    const float safeDt = (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.1f) : kPhysicsDt;
    (void)prevStickClick_;
    wheel_.maxLockAngleRad = kWheelMaxLockRad;

    // Transform controller grip poses from OpenXR tracker space into car-local space.
    const Pose yawOriginInv = extractYawOrigin(seat_.recenterOrigin).inverse();
    const Pose carWorldInv = carBodyPose.inverse();

    auto toCarLocal = [&](const Pose& trackerPose) -> Vec3 {
        const Pose recentered = yawOriginInv * trackerPose;
        const Vec3 worldPos = cameraAnchorPose.transformPoint(recentered.position);
        return carWorldInv.transformPoint(worldPos);
    };

    const bool allowVirtualWheel = (steeringMode_ != SteeringMode::ThumbstickOnly);
    const bool allowThumbstick = (steeringMode_ != SteeringMode::VirtualWheelOnly);

    auto updateHandGrab = [&](const HandState& hand,
                              bool& grabbed,
                              float& prevHandAngle,
                              float& startWheelAngle,
                              bool& outHandActive,
                              bool& outNearRim,
                              Vec3& outHandLocal,
                              float& outGrabRelAngle,
                              bool& outActive,
                              float& outDelta) {
        outActive = false;
        outDelta = 0.0f;
        outHandActive = hand.active;
        outNearRim = false;
        if (!hand.active) {
            grabbed = false;
            return;
        }

        const Vec3 handLocal = toCarLocal(hand.gripPose);
        outHandLocal = handLocal;
        if (!allowVirtualWheel) {
            grabbed = false;
            return;
        }

        const Vec3 delta = handLocal - wheel_.hubCarLocal;
        const float distFromHub = delta.length();
        const float maxGrabDist = wheel_.radiusMeters + kWheelGrabRadiusMargin;
        const bool nearRim =
            (distFromHub <= maxGrabDist) && (std::abs(delta.z) <= kWheelGrabMaxZDelta);
        outNearRim = nearRim;

        if (!grabbed) {
            if (hand.grip >= kWheelGrabEngage && nearRim) {
                grabbed = true;
                prevHandAngle = computeWheelPlaneAngle(wheel_.hubCarLocal, handLocal);
                startWheelAngle = wheel_.wheelAngleRad;
                outGrabRelAngle = wrapAnglePi(prevHandAngle - wheel_.wheelAngleRad);
            }
        } else {
            if (hand.grip < kWheelGrabRelease) {
                grabbed = false;
            } else {
                const float curAngle = computeWheelPlaneAngle(wheel_.hubCarLocal, handLocal);
                float rawDelta = wrapAnglePi(curAngle - prevHandAngle);
                prevHandAngle = curAngle;

                const float xyDist = std::hypot(
                    handLocal.x - wheel_.hubCarLocal.x,
                    handLocal.y - wheel_.hubCarLocal.y);
                const float hubAtten = std::clamp((xyDist - 0.03f) / 0.06f, 0.15f, 1.0f);
                rawDelta *= hubAtten * virtualWheelSensitivity_;
                outDelta = std::clamp(rawDelta, -kWheelDeltaMaxPerFrame, kWheelDeltaMaxPerFrame);
                outActive = true;
            }
        }
    };

    bool leftActive = false;
    bool rightActive = false;
    float leftDelta = 0.0f;
    float rightDelta = 0.0f;
    updateHandGrab(raw.leftHand, wheel_.leftGrabbed,
                   wheel_.leftGrabStartHandAngle, wheel_.leftGrabStartWheelAngle,
                   wheel_.leftHandActive, wheel_.leftNearRim, wheel_.leftHandCarLocal, wheel_.leftGrabRelAngle,
                   leftActive, leftDelta);
    updateHandGrab(raw.rightHand, wheel_.rightGrabbed,
                   wheel_.rightGrabStartHandAngle, wheel_.rightGrabStartWheelAngle,
                   wheel_.rightHandActive, wheel_.rightNearRim, wheel_.rightHandCarLocal, wheel_.rightGrabRelAngle,
                   rightActive, rightDelta);

    float stickSteer = 0.0f;
    if (allowThumbstick) {
        float rawStick = 0.0f;
        if (raw.leftHand.active) {
            rawStick = applyDeadzone(raw.leftHand.thumbstick.x, kThumbstickDeadzone);
        }
        if (rawStick == 0.0f && raw.rightHand.active) {
            rawStick = applyDeadzone(raw.rightHand.thumbstick.x, kThumbstickDeadzone);
        }
        const float absS = std::abs(rawStick);
        stickSteer = std::copysign(0.48f * absS + 0.52f * absS * absS * absS, rawStick);
    }

    if (leftActive && rightActive) {
        wheel_.wheelAngleRad += 0.5f * (leftDelta + rightDelta);
    } else if (leftActive) {
        wheel_.wheelAngleRad += leftDelta;
    } else if (rightActive) {
        wheel_.wheelAngleRad += rightDelta;
    } else if (!wheel_.leftGrabbed && !wheel_.rightGrabbed) {
        if (allowThumbstick) {
            const float targetAngle = stickSteer * kThumbstickWheelMaxRad;
            const float alpha = 1.0f - std::exp(-kThumbstickWheelFollowRate * safeDt);
            wheel_.wheelAngleRad += (targetAngle - wheel_.wheelAngleRad) * alpha;
            if (stickSteer == 0.0f && std::abs(wheel_.wheelAngleRad) < 1e-4f) {
                wheel_.wheelAngleRad = 0.0f;
            }
        } else {
            wheel_.wheelAngleRad *= std::exp(-kWheelCenterDecayRate * safeDt);
            if (std::abs(wheel_.wheelAngleRad) < 1e-4f) {
                wheel_.wheelAngleRad = 0.0f;
            }
        }
    }

    wheel_.wheelAngleRad = std::clamp(
        wheel_.wheelAngleRad, -wheel_.maxLockAngleRad, wheel_.maxLockAngleRad);
    const float rawWheelNorm = (wheel_.maxLockAngleRad > 1e-4f)
        ? std::clamp(wheel_.wheelAngleRad / wheel_.maxLockAngleRad, -1.0f, 1.0f)
        : 0.0f;

    if (allowVirtualWheel && (wheel_.leftGrabbed || wheel_.rightGrabbed)) {
        const float lpAlpha = 1.0f - std::exp(-kWheelFilterRate * safeDt);
        filteredWheelSteer_ += (rawWheelNorm - filteredWheelSteer_) * lpAlpha;
        const float absF = std::abs(filteredWheelSteer_);
        float u = 0.0f;
        if (absF > kWheelCenterDeadzone) {
            u = std::copysign(
                std::clamp((absF - kWheelCenterDeadzone) / (1.0f - kWheelCenterDeadzone), 0.0f, 1.0f),
                filteredWheelSteer_);
        }
        wheel_.normalizedSteer = std::copysign(
            0.35f * std::abs(u) + 0.65f * std::pow(std::abs(u), 2.4f),
            u);
    } else {
        filteredWheelSteer_ = rawWheelNorm;
        wheel_.normalizedSteer = rawWheelNorm;
    }

    CarControlInput input{};
    if (allowVirtualWheel && (wheel_.leftGrabbed || wheel_.rightGrabbed)) {
        input.steer = wheel_.normalizedSteer;
    } else if (allowThumbstick) {
        input.steer = stickSteer;
    } else if (steeringMode_ == SteeringMode::VirtualWheelOnly) {
        input.steer = wheel_.normalizedSteer;
    }

    if (raw.rightHand.active && std::isfinite(raw.rightHand.trigger)) {
        const float trig = std::clamp(raw.rightHand.trigger, 0.0f, 1.0f);
        input.throttle = (trig > 0.02f) ? std::clamp((trig - 0.02f) / 0.96f, 0.0f, 1.0f) : 0.0f;
    }
    if (raw.leftHand.active && std::isfinite(raw.leftHand.trigger)) {
        const float trig = std::clamp(raw.leftHand.trigger, 0.0f, 1.0f);
        input.brake = (trig > 0.02f) ? std::clamp((trig - 0.02f) / 0.96f, 0.0f, 1.0f) : 0.0f;
    }

    // X (left primary) short-press recenter (without disturbing X+stick seat tuning).
    const bool nowLeftA = raw.leftHand.active && raw.leftHand.primaryButton;
    if (nowLeftA) {
        if (!prevLeftA_) {
            prevLeftB_ = false;
        }
        if (std::abs(raw.leftHand.thumbstick.y) > 0.15f ||
            std::abs(raw.rightHand.thumbstick.y) > 0.15f) {
            prevLeftB_ = true;
        }
    } else if (prevLeftA_ && !prevLeftB_) {
        recenter(raw.headPose);
    }
    prevLeftA_ = nowLeftA;

    // Shift Up (A / right primary) and Shift Down (B / right secondary) on rising edge.
    const bool rightARising = raw.rightHand.active && raw.rightHand.primaryButton && !prevRightA_;
    const bool rightBRising = raw.rightHand.active && raw.rightHand.secondaryButton && !prevRightB_;
    prevRightA_ = raw.rightHand.active && raw.rightHand.primaryButton;
    prevRightB_ = raw.rightHand.active && raw.rightHand.secondaryButton;

    input.shiftUp = rightARising;
    input.shiftDown = rightBRising;
    input.handbrake = (raw.rightHand.active && raw.rightHand.thumbstickClick) ? 1.0f : 0.0f;

    input.steer = std::clamp(input.steer, -1.0f, 1.0f);
    return input;
}

HapticPulse VrInputProcessor::computeDrivingHaptics(const CarPhysicsState& carState,
                                                   bool gearShifted) const {
    HapticPulse pulse{};
    float leftAmp = 0.0f;
    float rightAmp = 0.0f;
    float freq = 160.0f;
    float dur = 0.02f;

    // Kerb & surface slip rumble, weighted toward left/right wheels.
    const float rumble = std::isfinite(carState.rumbleIntensity)
        ? std::clamp(carState.rumbleIntensity, 0.0f, 1.0f)
        : 0.0f;
    const float leftWheelBias = std::max(carState.wheels[0].skidVolume, carState.wheels[2].skidVolume);
    const float rightWheelBias = std::max(carState.wheels[1].skidVolume, carState.wheels[3].skidVolume);
    leftAmp += rumble * (0.35f + 0.15f * std::clamp(leftWheelBias, 0.0f, 1.0f));
    rightAmp += rumble * (0.35f + 0.15f * std::clamp(rightWheelBias, 0.0f, 1.0f));

    // Directional left/right track curb vibration when riding painted rumble strips
    const float spdScale = std::clamp(std::abs(carState.forwardSpeedMps) / 28.0f, 0.0f, 1.0f);
    if (spdScale > 0.08f) {
        const bool curbL = (carState.wheels[0].grounded && carState.wheels[0].surface == SurfaceType::Curb) ||
                           (carState.wheels[2].grounded && carState.wheels[2].surface == SurfaceType::Curb);
        const bool curbR = (carState.wheels[1].grounded && carState.wheels[1].surface == SurfaceType::Curb) ||
                           (carState.wheels[3].grounded && carState.wheels[3].surface == SurfaceType::Curb);
        if (curbL) {
            leftAmp = std::max(leftAmp, 0.28f + 0.36f * spdScale);
        }
        if (curbR) {
            rightAmp = std::max(rightAmp, 0.28f + 0.36f * spdScale);
        }
    }

    // Rev-limiter buzz.
    if (carState.revLimiterActive) {
        leftAmp += 0.25f;
        rightAmp += 0.25f;
        freq = 220.0f;
    }

    // Gear-shift tactile kick.
    if (gearShifted) {
        leftAmp = std::max(leftAmp, 0.60f);
        rightAmp = std::max(rightAmp, 0.60f);
        dur = 0.045f;
        freq = 180.0f;
    }

    // Wall / car collision jolt.
    const float impact = std::isfinite(carState.impactImpulse)
        ? std::clamp(carState.impactImpulse, 0.0f, 1.0f)
        : 0.0f;
    if (impact > 0.05f) {
        const float jolt = std::clamp(impact * 0.95f, 0.0f, 1.0f);
        leftAmp = std::max(leftAmp, jolt);
        rightAmp = std::max(rightAmp, jolt);
        dur = std::max(dur, 0.06f);
        freq = 120.0f;
    }

    pulse.leftAmplitude = std::clamp(leftAmp, 0.0f, 1.0f);
    pulse.rightAmplitude = std::clamp(rightAmp, 0.0f, 1.0f);
    pulse.durationSec = dur;
    pulse.frequencyHz = freq;
    return pulse;
}

}  // namespace turismo
