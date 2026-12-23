#include "test_common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "../core/render/glb_loader.h"
#include "../core/render/render_internal.h"
#include "turismo/audio.h"
#include "turismo/car_loader.h"
#include "turismo/cockpit.h"
#include "turismo/disc_reader.h"
#include "turismo/renderer.h"
#include "turismo/vr_input.h"

namespace {

using namespace turismo;
using namespace turismo::test;

void checkMeshValid(const SubMesh& sm, const char* name, bool strictUnitNormalAndUv = false) {
    TVR_CHECK_MSG(!sm.vertices.empty(), name);
    TVR_CHECK_MSG(!sm.indices.empty(), name);
    TVR_CHECK_MSG(sm.indices.size() % 3 == 0, name);
    for (const Vertex& v : sm.vertices) {
        TVR_CHECK(isFiniteVec3(v.pos));
        TVR_CHECK(isFiniteVec3(v.normal));
        TVR_CHECK(std::isfinite(v.uv.x) && std::isfinite(v.uv.y));
        if (strictUnitNormalAndUv) {
            const float nLen = v.normal.length();
            TVR_CHECK_MSG(nLen > 0.90f && nLen < 1.10f, name);
            TVR_CHECK_MSG(v.uv.x >= -1e-3f && v.uv.x <= 1.001f, name);
            TVR_CHECK_MSG(v.uv.y >= -1e-3f && v.uv.y <= 1.001f, name);
        }
    }
    for (uint32_t idx : sm.indices) {
        TVR_CHECK(idx < sm.vertices.size());
    }
}

bool rayTriangleIntersect(const Vec3& orig,
                          const Vec3& dir,
                          const Vec3& v0,
                          const Vec3& v1,
                          const Vec3& v2,
                          float& outT) {
    const Vec3 e1 = v1 - v0;
    const Vec3 e2 = v2 - v0;
    const Vec3 pvec = dir.cross(e2);
    const float det = e1.dot(pvec);
    if (std::abs(det) < 1e-7f) {
        return false;
    }
    const float invDet = 1.0f / det;
    const Vec3 tvec = orig - v0;
    const float u = tvec.dot(pvec) * invDet;
    if (u < 0.0f || u > 1.0f) {
        return false;
    }
    const Vec3 qvec = tvec.cross(e1);
    const float v = dir.dot(qvec) * invDet;
    if (v < 0.0f || u + v > 1.0f) {
        return false;
    }
    const float t = e2.dot(qvec) * invDet;
    if (t > 1e-3f) {
        outT = t;
        return true;
    }
    return false;
}

bool rayHitsSubMeshForward(const SubMesh& sm, const Vec3& orig, const Vec3& dir, float maxDist) {
    for (size_t i = 0; i + 2 < sm.indices.size(); i += 3) {
        const Vec3& v0 = sm.vertices[sm.indices[i + 0]].pos;
        const Vec3& v1 = sm.vertices[sm.indices[i + 1]].pos;
        const Vec3& v2 = sm.vertices[sm.indices[i + 2]].pos;
        float t = 0.0f;
        if (rayTriangleIntersect(orig, dir, v0, v1, v2, t) && t < maxDist) {
            return true;
        }
    }
    return false;
}

void writePpm(const std::string& path, const RgbaTexture& tex) {
    std::ofstream out(path, std::ios::binary);
    TVR_REQUIRE(out.is_open());
    out << "P6\n" << tex.width << " " << tex.height << "\n255\n";
    for (size_t i = 0; i + 3 < tex.rgba.size(); i += 4) {
        out.put(static_cast<char>(tex.rgba[i + 0]));
        out.put(static_cast<char>(tex.rgba[i + 1]));
        out.put(static_cast<char>(tex.rgba[i + 2]));
    }
}

void writeSubMeshObj(const std::string& path, const SubMesh& sm) {
    std::ofstream out(path);
    TVR_REQUIRE(out.is_open());
    for (const Vertex& v : sm.vertices) {
        out << "v " << v.pos.x << " " << v.pos.y << " " << v.pos.z << "\n";
        out << "vt " << v.uv.x << " " << (1.0f - v.uv.y) << "\n";
        out << "vn " << v.normal.x << " " << v.normal.y << " " << v.normal.z << "\n";
        out << "vc " << static_cast<int>(v.color.r) << " "
            << static_cast<int>(v.color.g) << " "
            << static_cast<int>(v.color.b) << " "
            << static_cast<int>(v.color.a) << " " << v.envWeight << "\n";
    }
    for (size_t i = 0; i + 2 < sm.indices.size(); i += 3) {
        const uint32_t a = sm.indices[i + 0] + 1;
        const uint32_t b = sm.indices[i + 1] + 1;
        const uint32_t c = sm.indices[i + 2] + 1;
        out << "f " << a << "/" << a << "/" << a << " "
            << b << "/" << b << "/" << b << " "
            << c << "/" << c << "/" << c << "\n";
    }
}

void writeClippedCarHoodObj(const std::string& path, const CarModel& car, float cutZ) {
    std::ofstream out(path);
    TVR_REQUIRE(out.is_open());
    if (car.bodyLods.empty()) {
        return;
    }
    uint32_t base = 1;
    for (const SubMesh& sm : car.bodyLods[0].submeshes) {
        if (sm.textureIndex < 0) {
            continue;
        }
        std::vector<uint32_t> remap(sm.vertices.size(), 0);
        uint32_t localCount = 0;
        for (size_t i = 0; i + 2 < sm.indices.size(); i += 3) {
            const uint32_t i0 = sm.indices[i + 0];
            const uint32_t i1 = sm.indices[i + 1];
            const uint32_t i2 = sm.indices[i + 2];
            const Vertex& v0 = sm.vertices[i0];
            const Vertex& v1 = sm.vertices[i1];
            const Vertex& v2 = sm.vertices[i2];
            if (v0.pos.z > cutZ && v1.pos.z > cutZ && v2.pos.z > cutZ) {
                continue;
            }
            for (uint32_t idx : {i0, i1, i2}) {
                if (remap[idx] == 0) {
                    const Vertex& v = sm.vertices[idx];
                    out << "v " << v.pos.x << " " << v.pos.y << " " << v.pos.z << "\n";
                    out << "vt " << v.uv.x << " " << (1.0f - v.uv.y) << "\n";
                    out << "vn " << v.normal.x << " " << v.normal.y << " " << v.normal.z << "\n";
                    remap[idx] = base + localCount++;
                }
            }
            out << "f " << remap[i0] << "/" << remap[i0] << "/" << remap[i0] << " "
                << remap[i1] << "/" << remap[i1] << "/" << remap[i1] << " "
                << remap[i2] << "/" << remap[i2] << "/" << remap[i2] << "\n";
        }
        base += localCount;
    }
}

void verifyCockpitForCar(const DiscReader& disc, uint16_t carId, const std::string& exportDir = {}) {
    CarLoader carLoader;
    CarModel car;
    TVR_REQUIRE(carLoader.loadCar(disc, carId, 0, car, false));

    const CockpitConfig cfg = buildCockpitConfig(car);
    TVR_CHECK(isFiniteVec3(cfg.driverEyeLocal));
    TVR_CHECK(isFiniteVec3(cfg.steeringWheelHubLocal));
    TVR_CHECK(isFiniteVec3(cfg.mirrorLocal));
    TVR_CHECK(cfg.steeringWheelRadius > 0.10f && cfg.steeringWheelRadius < 0.25f);
    TVR_CHECK(cfg.driverEyeLocal.z > cfg.steeringWheelHubLocal.z);
    TVR_CHECK(cfg.steeringWheelHubLocal.z > cfg.hoodBounds.min.z);
    TVR_CHECK(cfg.mirrorLocal.y > cfg.driverEyeLocal.y);

    const CockpitMeshSet meshes = buildCockpitMeshes(cfg);
    checkMeshValid(meshes.interiorShell, "interiorShell", true);
    checkMeshValid(meshes.steeringWheel, "steeringWheel", true);
    checkMeshValid(meshes.mirrorHousing, "mirrorHousing", true);
    checkMeshValid(meshes.mirrorGlass, "mirrorGlass", true);
    checkMeshValid(meshes.gaugeClusterBase, "gaugeClusterBase", true);
    checkMeshValid(meshes.tachNeedle, "tachNeedle", true);
    checkMeshValid(meshes.speedNeedle, "speedNeedle", true);

    const size_t totalTris =
        (meshes.interiorShell.indices.size() +
         meshes.steeringWheel.indices.size() +
         meshes.mirrorHousing.indices.size() +
         meshes.mirrorGlass.indices.size() +
         meshes.gaugeClusterBase.indices.size() +
         meshes.tachNeedle.indices.size() +
         meshes.speedNeedle.indices.size()) / 3;

    TVR_CHECK_MSG(totalTris >= 2000 && totalTris <= 18000,
                  "car " + std::to_string(carId) + " totalTris=" + std::to_string(totalTris));

    // Verify wide panoramic unobstructed forward driver eye sightline (-Z cone above dashTop and below roof/mirror)
    int blockedRays = 0;
    for (int yi = -3; yi <= 3; ++yi) {
        const float yaw = static_cast<float>(yi) * 0.11f;  // +/- 18.9 deg horizontal
        for (int pi = 0; pi <= 3; ++pi) {
            const float pitch = -0.02f + static_cast<float>(pi) * 0.05f;  // -1.1 .. +7.4 deg
            const Vec3 dir = Vec3{
                std::sin(yaw) * std::cos(pitch),
                std::sin(pitch),
                -std::cos(yaw) * std::cos(pitch)
            }.normalized();
            if (rayHitsSubMeshForward(meshes.interiorShell, cfg.driverEyeLocal, dir, 3.0f) ||
                rayHitsSubMeshForward(meshes.steeringWheel, cfg.driverEyeLocal, dir, 3.0f) ||
                rayHitsSubMeshForward(meshes.mirrorHousing, cfg.driverEyeLocal, dir, 3.0f) ||
                rayHitsSubMeshForward(meshes.gaugeClusterBase, cfg.driverEyeLocal, dir, 3.0f)) {
                ++blockedRays;
            }
        }
    }
    TVR_CHECK_MSG(blockedRays == 0,
                  "car " + std::to_string(carId) + " blockedSightlineRays=" + std::to_string(blockedRays));

    std::cout << "[INFO] Cockpit QA Car " << carId << " ('" << car.spec.name
              << "'): totalTris=" << totalTris
              << " (shell=" << meshes.interiorShell.indices.size() / 3
              << ", wheel=" << meshes.steeringWheel.indices.size() / 3
              << ", mirror=" << meshes.mirrorHousing.indices.size() / 3
              << "), blockedEyeRays=" << blockedRays << "\n";

    if (!exportDir.empty()) {
        std::filesystem::create_directories(exportDir);
        writeSubMeshObj(exportDir + "/interior_shell.obj", meshes.interiorShell);
        writeSubMeshObj(exportDir + "/steering_wheel.obj", meshes.steeringWheel);
        writeSubMeshObj(exportDir + "/mirror_housing.obj", meshes.mirrorHousing);
        writeSubMeshObj(exportDir + "/mirror_glass.obj", meshes.mirrorGlass);
        writeSubMeshObj(exportDir + "/gauge_cluster.obj", meshes.gaugeClusterBase);
        writeSubMeshObj(exportDir + "/tach_needle.obj", meshes.tachNeedle);
        writeSubMeshObj(exportDir + "/speed_needle.obj", meshes.speedNeedle);
        writeClippedCarHoodObj(exportDir + "/car_hood.obj", car, cfg.hoodBounds.max.z + 0.02f);

        const RgbaTexture atlas = render_internal::buildCockpitMaterialAtlasTexture();
        const RgbaTexture gauge = render_internal::buildGaugeClusterFaceTexture(
            static_cast<float>(car.spec.redlineRpm),
            static_cast<float>(car.spec.maxRpm),
            true);
        writePpm(exportDir + "/atlas.ppm", atlas);
        writePpm(exportDir + "/gauge.ppm", gauge);
        if (!car.textures.empty() && car.textures[0].valid()) {
            writePpm(exportDir + "/car_1.ppm", car.textures[0]);
        }

        std::ofstream meta(exportDir + "/cockpit_meta.txt");
        meta << "car=" << car.spec.name << "\n";
        meta << "total_tris=" << totalTris << "\n";
        meta << "eye=" << cfg.driverEyeLocal.x << " " << cfg.driverEyeLocal.y << " " << cfg.driverEyeLocal.z << "\n";
        meta << "wheel=" << cfg.steeringWheelHubLocal.x << " " << cfg.steeringWheelHubLocal.y << " " << cfg.steeringWheelHubLocal.z << "\n";
        meta << "mirror=" << cfg.mirrorLocal.x << " " << cfg.mirrorLocal.y << " " << cfg.mirrorLocal.z << "\n";
        meta << "hood_min=" << cfg.hoodBounds.min.x << " " << cfg.hoodBounds.min.y << " " << cfg.hoodBounds.min.z << "\n";
        meta << "hood_max=" << cfg.hoodBounds.max.x << " " << cfg.hoodBounds.max.y << " " << cfg.hoodBounds.max.z << "\n";
        meta << "cabin_min=" << cfg.cabinBounds.min.x << " " << cfg.cabinBounds.min.y << " " << cfg.cabinBounds.min.z << "\n";
        meta << "cabin_max=" << cfg.cabinBounds.max.x << " " << cfg.cabinBounds.max.y << " " << cfg.cabinBounds.max.z << "\n";
    }
}

void testCockpitAndRendererMath(const DiscReader& disc, const std::string& exportDir) {
    // Verify procedural 2048x2048 PBR atlas and 1024x512 gauge texture
    const RgbaTexture atlas = render_internal::buildCockpitMaterialAtlasTexture();
    TVR_CHECK(atlas.valid() && atlas.width == 2048 && atlas.height == 2048);
    const RgbaTexture gauge = render_internal::buildGaugeClusterFaceTexture(7000.0f, 8500.0f, true);
    TVR_CHECK(gauge.valid() && gauge.width == 1024 && gauge.height == 512);

    verifyCockpitForCar(disc, 1, exportDir);  // RX7 Aspec LM
    verifyCockpitForCar(disc, 4);             // ROADSTER

    CarLoader carLoader;
    CarModel car;
    TVR_REQUIRE(carLoader.loadCar(disc, 1, 0, car, false));
    const CockpitConfig cfg = buildCockpitConfig(car);

    // Gauge needle angles sweep monotonically across RPM / speed range
    const float tachIdle = computeTachNeedleAngleRad(900.0f, 8500.0f);
    const float tachMid = computeTachNeedleAngleRad(4500.0f, 8500.0f);
    const float tachMax = computeTachNeedleAngleRad(8500.0f, 8500.0f);
    TVR_CHECK(std::isfinite(tachIdle) && std::isfinite(tachMid) && std::isfinite(tachMax));
    TVR_CHECK(tachIdle < tachMid && tachMid < tachMax);

    const float spd0 = computeSpeedNeedleAngleRad(0.0f, 280.0f);
    const float spd140 = computeSpeedNeedleAngleRad(140.0f, 280.0f);
    const float spd280 = computeSpeedNeedleAngleRad(280.0f, 280.0f);
    TVR_CHECK(std::isfinite(spd0) && std::isfinite(spd140) && std::isfinite(spd280));
    TVR_CHECK(spd0 < spd140 && spd140 < spd280);

    // Comfort camera anchor: seat offset + horizon lock dampening
    Pose pitchedBody;
    pitchedBody.position = {10.0f, 2.0f, -20.0f};
    pitchedBody.orientation = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, 0.35f);

    SeatCalibration seat;
    seat.seatOffsetMeters = {0.0f, 0.05f, -0.04f};

    ComfortSettings noLock{false, 0.0f, true, 0.65f};
    ComfortSettings fullLock{true, 1.0f, true, 0.65f};
    const Pose camNoLock = VrRenderer::computeComfortCameraAnchor(
        pitchedBody, cfg.driverEyeLocal, noLock, seat);
    const Pose camFullLock = VrRenderer::computeComfortCameraAnchor(
        pitchedBody, cfg.driverEyeLocal, fullLock, seat);
    TVR_CHECK(isFinitePose(camNoLock));
    TVR_CHECK(isFinitePose(camFullLock));
    const Vec3 upLocked = camFullLock.orientation.rotate({0.0f, 1.0f, 0.0f});
    const Vec3 upUnlocked = camNoLock.orientation.rotate({0.0f, 1.0f, 0.0f});
    TVR_CHECK(upLocked.y > upUnlocked.y + 0.04f);

    // Vignette increases with speed and impact
    const float vigSlow = VrRenderer::computeComfortVignette(5.0f, 0.0f, fullLock);
    const float vigFast = VrRenderer::computeComfortVignette(65.0f, 0.0f, fullLock);
    const float vigHit = VrRenderer::computeComfortVignette(20.0f, 0.9f, fullLock);
    TVR_CHECK(vigSlow >= 0.0f && vigFast > vigSlow && vigHit > vigSlow);
    TVR_CHECK(vigFast <= fullLock.vignetteMaxIntensity + 1e-4f);

    // Curved VR menu panel ray intersection
    Pose panelPose;
    panelPose.position = {0.0f, 1.2f, 0.0f};
    panelPose.orientation = Quat::identity();
    Vec2 hitUv{};
    const bool hitCenter = VrRenderer::intersectRayCurvedPanel(
        {0.0f, 1.2f, 0.0f}, {0.0f, 0.0f, -1.0f}, panelPose, 2.2f, 1.8f, 1.0f, hitUv);
    TVR_CHECK(hitCenter);
    TVR_CHECK(std::abs(hitUv.x - 0.5f) < 0.05f);
    TVR_CHECK(std::abs(hitUv.y - 0.5f) < 0.05f);

    const bool hitBackwards = VrRenderer::intersectRayCurvedPanel(
        {0.0f, 1.2f, 0.0f}, {0.0f, 0.0f, 1.0f}, panelPose, 2.2f, 1.8f, 1.0f, hitUv);
    TVR_CHECK(!hitBackwards);
}

void testVirtualSteeringWheelAndInput() {
    const Vec3 hub{-0.33f, 0.88f, -0.25f};
    const float aTop = VrInputProcessor::computeWheelPlaneAngle(hub, {hub.x, hub.y + 0.16f, hub.z});
    const float aRight = VrInputProcessor::computeWheelPlaneAngle(hub, {hub.x + 0.16f, hub.y, hub.z});
    const float aLeft = VrInputProcessor::computeWheelPlaneAngle(hub, {hub.x - 0.16f, hub.y, hub.z});
    TVR_CHECK(std::abs(aTop) < 1e-4f);
    TVR_CHECK(std::abs(aRight - (kPi * 0.5f)) < 1e-3f);
    TVR_CHECK(std::abs(aLeft + (kPi * 0.5f)) < 1e-3f);

    VrInputProcessor proc;
    proc.configureWheel(hub, 0.165f);
    proc.setSteeringMode(SteeringMode::VirtualWheelOnly);

    const Pose identityPose{};
    VrRawInput raw;
    raw.headPose = Pose{Quat::identity(), {0.0f, 0.0f, 0.0f}};
    raw.rightHand.active = true;
    raw.rightHand.grip = 1.0f;
    // Place right hand at top of wheel (12 o'clock) in car-local space
    raw.rightHand.gripPose.position = {hub.x, hub.y + 0.165f, hub.z};
    (void)proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK(proc.virtualWheel().rightGrabbed);

    // #103: Small hand wobble (~3 deg) is damped by center deadzone + expo
    const float wobbleRad = 0.05f;
    raw.rightHand.gripPose.position = {
        hub.x + 0.165f * std::sin(wobbleRad),
        hub.y + 0.165f * std::cos(wobbleRad),
        hub.z
    };
    CarControlInput wobbleOut = proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK_MSG(std::abs(wobbleOut.steer) < 0.03f, std::to_string(wobbleOut.steer));

    // #103: Dulled sensitivity (0.55) vs 1.0 across smooth 135 deg turn
    auto measureTurn = [&](float sens) -> float {
        VrInputProcessor wp;
        wp.configureWheel(hub, 0.165f);
        wp.setSteeringMode(SteeringMode::VirtualWheelOnly);
        wp.setVirtualWheelSensitivity(sens);
        VrRawInput r{};
        r.headPose = identityPose;
        r.rightHand.active = true;
        r.rightHand.grip = 1.0f;
        r.rightHand.gripPose.position = {hub.x, hub.y + 0.165f, hub.z};
        (void)wp.updateDrivingInput(r, identityPose, identityPose, kPhysicsDt);
        CarControlInput out{};
        const int steps = 20;
        const float targetRad = 2.356f;  // 135 deg
        for (int s = 1; s <= steps; ++s) {
            const float ang = targetRad * (static_cast<float>(s) / steps);
            r.rightHand.gripPose.position = {
                hub.x + 0.165f * std::sin(ang),
                hub.y + 0.165f * std::cos(ang),
                hub.z
            };
            out = wp.updateDrivingInput(r, identityPose, identityPose, kPhysicsDt);
        }
        return out.steer;
    };
    const float steerCalm = measureTurn(0.55f);
    const float steerFull = measureTurn(1.00f);
    TVR_CHECK_MSG(steerCalm > 0.05f && steerCalm < steerFull,
                  "calm=" + std::to_string(steerCalm) + " full=" + std::to_string(steerFull));

    // Continue sweep on proc for two-hand grab test
    CarControlInput rightTurn{};
    for (int s = 1; s <= 20; ++s) {
        const float ang = (2.2f * s) / 20.0f;
        raw.rightHand.gripPose.position = {
            hub.x + 0.165f * std::sin(ang),
            hub.y + 0.165f * std::cos(ang),
            hub.z
        };
        rightTurn = proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    }
    TVR_CHECK(proc.virtualWheel().wheelAngleRad > 0.5f);
    TVR_CHECK(rightTurn.steer > 0.05f && rightTurn.steer <= 1.0f);

    raw.leftHand.active = true;
    raw.leftHand.grip = 1.0f;
    raw.leftHand.gripPose.position = {hub.x - 0.165f, hub.y, hub.z};
    (void)proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK(proc.virtualWheel().leftGrabbed && proc.virtualWheel().rightGrabbed);

    raw.leftHand.grip = 0.0f;
    raw.rightHand.grip = 0.0f;
    proc.setSteeringMode(SteeringMode::ThumbstickOnly);
    raw.leftHand.active = true;
    raw.leftHand.thumbstick = {-0.8f, 0.0f};
    raw.rightHand.trigger = 0.85f;
    raw.leftHand.trigger = 0.0f;
    const CarControlInput stickInput = proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK(stickInput.steer < -0.5f);
    TVR_CHECK(stickInput.throttle > 0.8f);
    TVR_CHECK(stickInput.brake == 0.0f);

    // #48: Thumbstick steering animates wheel_.wheelAngleRad toward steer * 1.65f
    proc.setSteeringMode(SteeringMode::DualBoth);
    raw.leftHand.thumbstick = {-1.0f, 0.0f};
    raw.rightHand.thumbstick = {0.0f, 0.0f};
    for (int i = 0; i < 30; ++i) {
        (void)proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    }
    TVR_CHECK(proc.virtualWheel().wheelAngleRad < -1.0f);

    // #48: Tightened grab check - holding grip near lap does not grab wheel
    raw.leftHand.grip = 1.0f;
    raw.leftHand.gripPose.position = {hub.x, hub.y - 0.35f, hub.z + 0.25f};
    raw.rightHand.grip = 1.0f;
    raw.rightHand.gripPose.position = {hub.x + 0.30f, hub.y - 0.35f, hub.z + 0.25f};
    (void)proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK(!proc.virtualWheel().leftGrabbed && !proc.virtualWheel().rightGrabbed);

    // #48: Right thumbstick X fallback when left thumbstick X is neutral
    raw.leftHand.grip = 0.0f;
    raw.rightHand.grip = 0.0f;
    raw.leftHand.thumbstick = {0.0f, 0.0f};
    raw.rightHand.thumbstick = {0.85f, 0.0f};
    const CarControlInput rightStickInput = proc.updateDrivingInput(raw, identityPose, identityPose, kPhysicsDt);
    TVR_CHECK(rightStickInput.steer > 0.5f);

    proc.recenter(Pose{Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.5f), {0.1f, 0.2f, 0.3f}});
    TVR_CHECK(std::abs(proc.seatCalibration().yawOffsetRad) > 0.4f);
    proc.adjustSeat(5.0f, 5.0f);
    TVR_CHECK(proc.seatCalibration().seatOffsetMeters.z <= 0.40f);
    TVR_CHECK(proc.seatCalibration().seatOffsetMeters.y <= 0.30f);
    proc.resetSeat();
    TVR_CHECK(proc.seatCalibration().seatOffsetMeters.length() < 1e-5f);

    CarPhysicsState carState;
    carState.rumbleIntensity = 0.5f;
    carState.impactImpulse = 0.8f;
    const HapticPulse h = proc.computeDrivingHaptics(carState, true);
    TVR_CHECK(h.leftAmplitude > 0.1f && h.rightAmplitude > 0.1f);

    // Verify directional left-kerb vibration asymmetry and linearized trigger pedal travel
    CarPhysicsState kerbState{};
    kerbState.forwardSpeedMps = 26.0f;
    kerbState.wheels[0].grounded = true;
    kerbState.wheels[0].surface = SurfaceType::Curb;
    kerbState.wheels[1].grounded = true;
    kerbState.wheels[1].surface = SurfaceType::Asphalt;
    const HapticPulse kh = proc.computeDrivingHaptics(kerbState, false);
    TVR_CHECK(kh.leftAmplitude > 0.45f && kh.leftAmplitude > kh.rightAmplitude + 0.25f);

    VrRawInput trigRaw{};
    trigRaw.rightHand.active = true;
    trigRaw.rightHand.trigger = 0.50f;
    trigRaw.leftHand.active = true;
    trigRaw.leftHand.trigger = 0.99f;
    const CarControlInput trigCtrl = proc.updateDrivingInput(trigRaw, Pose{}, Pose{}, 1.0f / 90.0f);
    TVR_CHECK(trigCtrl.throttle > 0.48f && trigCtrl.throttle < 0.52f);
    TVR_CHECK(trigCtrl.brake >= 0.999f);

    // Verify 3D racing glove procedural meshes across all 6 v6 GloveStyles
    const SubMesh gloveL = render_internal::buildDriverGloveMesh(-1.0f);
    const SubMesh gloveR = render_internal::buildDriverGloveMesh(1.0f);
    TVR_CHECK(!gloveL.vertices.empty() && !gloveL.indices.empty());
    TVR_CHECK(!gloveR.vertices.empty() && !gloveR.indices.empty());

    std::vector<uint32_t> gloveColorSignatures;
    for (uint8_t gs = 0; gs < 6; ++gs) {
        const SubMesh g = render_internal::buildDriverGloveMesh(1.0f, static_cast<GloveStyle>(gs));
        TVR_CHECK(!g.vertices.empty() && !g.indices.empty());
        uint32_t sig = 0;
        for (const auto& v : g.vertices) {
            sig = sig * 131u + static_cast<uint32_t>(v.color.r) * 65536u +
                  static_cast<uint32_t>(v.color.g) * 256u + static_cast<uint32_t>(v.color.b);
        }
        gloveColorSignatures.push_back(sig);
    }
    std::sort(gloveColorSignatures.begin(), gloveColorSignatures.end());
    gloveColorSignatures.erase(std::unique(gloveColorSignatures.begin(), gloveColorSignatures.end()),
                                 gloveColorSignatures.end());
    TVR_CHECK_MSG(gloveColorSignatures.size() == 6,
                  "distinctGlovePalettes=" + std::to_string(gloveColorSignatures.size()));

    // Verify v7 builtin decals (1..10 including dynamic #00..#99 racing number) and floating window / mini music UV helpers
    for (int d = 1; d <= 10; ++d) {
        const RgbaTexture decal = render_internal::buildBuiltinDecalTexture(d, 42);
        TVR_CHECK_MSG(decal.valid() && decal.width >= 64 && decal.height >= 64,
                      "builtinDecal=" + std::to_string(d));
        size_t opaque = 0;
        for (size_t i = 3; i < decal.rgba.size(); i += 4) {
            if (decal.rgba[i] >= 128) ++opaque;
        }
        TVR_CHECK(opaque > 100);
    }
    const RgbaTexture decalNum42 = render_internal::buildBuiltinDecalTexture(10, 42);
    const RgbaTexture decalNum77 = render_internal::buildBuiltinDecalTexture(10, 77);
    TVR_CHECK(decalNum42.valid() && decalNum77.valid() && decalNum42.rgba != decalNum77.rgba);

    TVR_CHECK(kWindowScaleMin == 0.60f && kWindowScaleMax == 1.60f);
    TVR_CHECK(isWindowTitleBarUv({0.50f, 0.95f}) && !isWindowResizeHandleUv({0.50f, 0.95f}));
    TVR_CHECK(isWindowResizeHandleUv({0.95f, 0.05f}) && !isWindowTitleBarUv({0.95f, 0.05f}));
    TVR_CHECK(!isWindowTitleBarUv({0.50f, 0.50f}) && !isWindowResizeHandleUv({0.50f, 0.50f}));

    for (uint8_t b = 1; b <= 4; ++b) {
        const MiniMusicBtnRect r = getMiniMusicButtonRect(b);
        const Vec2 centerUv{(r.minU + r.maxU) * 0.5f, 1.0f - (r.minVTopDown + r.maxVTopDown) * 0.5f};
        TVR_CHECK(isInsideMiniMusicWidgetUv(centerUv));
        TVR_CHECK_MSG(hitTestMiniMusicWidgetUv(centerUv) == b, "btn=" + std::to_string(b));
    }
    TVR_CHECK(!isInsideMiniMusicWidgetUv({0.20f, 0.50f}));
    TVR_CHECK(hitTestMiniMusicWidgetUv({0.20f, 0.50f}) == 0);
}

void testSpuAdpcmAndAudio(const DiscReader& disc) {
    std::array<uint8_t, 32> spuBytes{};
    spuBytes[0] = 0x08;
    spuBytes[1] = 0x04;
    for (int i = 2; i < 16; ++i) {
        spuBytes[i] = static_cast<uint8_t>((i & 1) ? 0x3A : 0x52);
    }
    spuBytes[16] = 0x17;
    spuBytes[17] = 0x03;
    for (int i = 18; i < 32; ++i) {
        spuBytes[i] = 0x2F;
    }

    SpuAdpcmSample sample;
    TVR_CHECK(decodeSpuAdpcm(spuBytes, sample));
    TVR_CHECK_MSG(sample.pcm.size() == 56, std::to_string(sample.pcm.size()));
    TVR_CHECK(sample.loops);
    TVR_CHECK(sample.loopStartSample == 0);
    bool nonZeroPcm = false;
    for (int16_t s : sample.pcm) {
        if (s != 0) {
            nonZeroPcm = true;
            break;
        }
    }
    TVR_CHECK(nonZeroPcm);

    const auto musicFile = disc.findFile("MUSIC.DAT");
    TVR_REQUIRE(musicFile.has_value());
    bool decodedRealXa = false;
    std::vector<int16_t> xaPcm;
    const uint32_t maxProbeSectors = std::min<uint32_t>(musicFile->size / kUserSectorBytes, 400);
    for (uint32_t off = 0; off < maxProbeSectors; ++off) {
        uint8_t raw[kRawSectorBytes]{};
        if (!disc.readRawSector2352(musicFile->lba + off, raw)) {
            continue;
        }
        if (decodeCdXaAdpcmSector(raw, xaPcm) && !xaPcm.empty()) {
            decodedRealXa = true;
            break;
        }
    }
    TVR_CHECK(decodedRealXa);
    TVR_CHECK_MSG(xaPcm.size() >= 2016 * 2, std::to_string(xaPcm.size()));

    AudioEngine engine;
    TVR_CHECK(engine.initialize(48000));
    TVR_CHECK(engine.loadSoundDat(disc));
    TVR_CHECK(engine.loadEngineBanks(disc, 0, 1));
    TVR_CHECK(engine.startMusicTrack(disc, 0, true));

    EngineSoundParams ep;
    ep.rpm = 5400.0f;
    ep.throttle = 0.85f;
    ep.turboSpool = 0.6f;
    ep.gearShifted = true;
    ep.speedMps = 45.0f;
    engine.updateEngine(ep);

    std::vector<float> mix(1024 * 2, 0.0f);
    engine.renderMix(mix.data(), 1024);
    double energy = 0.0;
    for (float f : mix) {
        TVR_CHECK(std::isfinite(f));
        TVR_CHECK(f >= -1.5f && f <= 1.5f);
        energy += static_cast<double>(f) * static_cast<double>(f);
    }
    TVR_CHECK(energy > 1e-4);

    // Spatialized GT1 rival car audio, near-field pan softening & fixed low-speed Doppler
    const Pose listener{Quat::identity(), {0.0f, 1.0f, 0.0f}};
    const Vec3 listenerVel{0.0f, 0.0f, -20.0f};
    const RivalEngineAudioState rightFar = AudioEngine::computeSpatialCarAudio(
        listener, listenerVel, {15.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -20.0f}, 5500.0f);
    const RivalEngineAudioState rightNear = AudioEngine::computeSpatialCarAudio(
        listener, listenerVel, {1.5f, 1.0f, 0.0f}, {0.0f, 0.0f, -20.0f}, 5500.0f);
    const RivalEngineAudioState leftFar = AudioEngine::computeSpatialCarAudio(
        listener, listenerVel, {-15.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -20.0f}, 5500.0f);
    TVR_CHECK(rightFar.active && rightNear.active && leftFar.active);
    TVR_CHECK(rightFar.gainR > rightFar.gainL);
    TVR_CHECK(leftFar.gainL > leftFar.gainR);
    const float panRatioFar =
        std::abs(rightFar.gainR - rightFar.gainL) / std::max(1e-5f, rightFar.gainR + rightFar.gainL);
    const float panRatioNear =
        std::abs(rightNear.gainR - rightNear.gainL) / std::max(1e-5f, rightNear.gainR + rightNear.gainL);
    TVR_CHECK_MSG(panRatioNear < panRatioFar,
                  "panRatioNear=" + std::to_string(panRatioNear) + " panRatioFar=" + std::to_string(panRatioFar));

    // Low-speed & high-speed Doppler (fixing retail GT1 negative-shift srav bug)
    const RivalEngineAudioState lowSpeedApproach = AudioEngine::computeSpatialCarAudio(
        listener, Vec3{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, -20.0f}, {0.0f, 0.0f, 3.0f}, 4500.0f);
    const RivalEngineAudioState receding = AudioEngine::computeSpatialCarAudio(
        listener, Vec3{0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, -20.0f}, {0.0f, 0.0f, -35.0f}, 6500.0f);
    TVR_CHECK_MSG(lowSpeedApproach.dopplerPitch > 1.005f,
                  "lowSpeedApproach.dopplerPitch=" + std::to_string(lowSpeedApproach.dopplerPitch));
    TVR_CHECK_MSG(receding.dopplerPitch < 0.95f,
                  "receding.dopplerPitch=" + std::to_string(receding.dopplerPitch));

    // Verify active right-side rival renders cleanly into stereo mix when player & music are silent
    engine.stopMusic();
    EngineSoundParams silentPlayer{};
    silentPlayer.rpm = 0.0f;
    engine.updateEngine(silentPlayer);
    const std::array<RivalEngineAudioState, 1> singleRight = {rightFar};
    engine.updateRivalEngines(singleRight);
    std::vector<float> rivalMix(2048 * 2, 0.0f);
    engine.renderMix(rivalMix.data(), 2048);
    double energyL = 0.0;
    double energyR = 0.0;
    for (size_t i = 0; i < 2048; ++i) {
        const float l = rivalMix[i * 2 + 0];
        const float r = rivalMix[i * 2 + 1];
        TVR_CHECK(std::isfinite(l) && std::isfinite(r));
        energyL += static_cast<double>(l) * static_cast<double>(l);
        energyR += static_cast<double>(r) * static_cast<double>(r);
    }
    TVR_CHECK_MSG(energyR > 1e-4 && energyR > energyL * 1.2,
                  "energyL=" + std::to_string(energyL) + " energyR=" + std::to_string(energyR));

    // v6: Verify 26 MUSIC.DAT tracks, pause/resume, and custom WAV discovery + playback
    const std::vector<MusicTrackInfo> discTracks = engine.listDiscMusicTracks(disc);
    TVR_CHECK_MSG(discTracks.size() == 26, "discTracks=" + std::to_string(discTracks.size()));
    for (const auto& t : discTracks) {
        TVR_CHECK(!t.isCustomFile && !t.title.empty() && t.sectorCount > 0);
    }

    // Create a minimal temporary 44.1kHz stereo 16-bit PCM WAV file to test scanCustomMusicDir + startCustomMusicFile
    const std::filesystem::path tmpMusicDir =
        std::filesystem::temp_directory_path() / "turismo_v6_music_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpMusicDir, ec);
    std::filesystem::create_directories(tmpMusicDir, ec);
    const std::filesystem::path wavPath = tmpMusicDir / "test_synth.wav";
    {
        const uint32_t sampleRate = 44100;
        const uint16_t channels = 2;
        const uint16_t bitsPerSample = 16;
        const uint32_t frames = 8820;  // 0.2s
        const uint32_t dataBytes = frames * channels * (bitsPerSample / 8);
        const uint32_t riffSize = 36 + dataBytes;
        std::ofstream wf(wavPath, std::ios::binary);
        TVR_REQUIRE(wf.is_open());
        auto writeU32 = [&](uint32_t v) {
            const char b[4] = {
                static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
                static_cast<char>((v >> 16) & 0xFF), static_cast<char>((v >> 24) & 0xFF)};
            wf.write(b, 4);
        };
        auto writeU16 = [&](uint16_t v) {
            const char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
            wf.write(b, 2);
        };
        wf.write("RIFF", 4);
        writeU32(riffSize);
        wf.write("WAVEfmt ", 8);
        writeU32(16);
        writeU16(1);
        writeU16(channels);
        writeU32(sampleRate);
        writeU32(sampleRate * channels * (bitsPerSample / 8));
        writeU16(channels * (bitsPerSample / 8));
        writeU16(bitsPerSample);
        wf.write("data", 4);
        writeU32(dataBytes);
        for (uint32_t f = 0; f < frames; ++f) {
            const float s = std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(f) /
                                     static_cast<float>(sampleRate));
            const int16_t pcm = static_cast<int16_t>(s * 18000.0f);
            writeU16(static_cast<uint16_t>(pcm));
            writeU16(static_cast<uint16_t>(pcm));
        }
    }

    const std::vector<MusicTrackInfo> customTracks =
        AudioEngine::scanCustomMusicDir(tmpMusicDir.string());
    TVR_CHECK_MSG(customTracks.size() == 1, "customTracks=" + std::to_string(customTracks.size()));
    if (!customTracks.empty()) {
        TVR_CHECK(customTracks[0].isCustomFile);
        engine.updateRivalEngines({});
        engine.setMasterVolume(0.0f, 1.0f);
        TVR_CHECK(engine.startCustomMusicFile(customTracks[0].filePath, true));
        TVR_CHECK(!engine.isMusicPaused());

        std::vector<float> customMix(1024 * 2, 0.0f);
        engine.renderMix(customMix.data(), 1024);
        double customEnergy = 0.0;
        for (float f : customMix) {
            TVR_CHECK(std::isfinite(f));
            customEnergy += static_cast<double>(f) * static_cast<double>(f);
        }
        TVR_CHECK_MSG(customEnergy > 1e-3, "customEnergy=" + std::to_string(customEnergy));

        engine.setMusicPaused(true);
        TVR_CHECK(engine.isMusicPaused());
        std::fill(customMix.begin(), customMix.end(), 0.0f);
        engine.renderMix(customMix.data(), 1024);
        double pausedEnergy = 0.0;
        for (float f : customMix) {
            pausedEnergy += static_cast<double>(f) * static_cast<double>(f);
        }
        TVR_CHECK_MSG(pausedEnergy < 1e-6, "pausedEnergy=" + std::to_string(pausedEnergy));

        engine.setMusicPaused(false);
        TVR_CHECK(!engine.isMusicPaused());
        engine.renderMix(customMix.data(), 1024);
        double resumedEnergy = 0.0;
        for (float f : customMix) {
            resumedEnergy += static_cast<double>(f) * static_cast<double>(f);
        }
        TVR_CHECK(resumedEnergy > 1e-3);
        engine.stopMusic();

        // v7: Verify AudioEngine::hasMusicTrackFinished() on non-looping custom WAV
        TVR_CHECK(engine.startCustomMusicFile(customTracks[0].filePath, false));
        TVR_CHECK(!engine.hasMusicTrackFinished());
        for (int blk = 0; blk < 30 && !engine.hasMusicTrackFinished(); ++blk) {
            engine.renderMix(customMix.data(), 1024);
        }
        TVR_CHECK(engine.hasMusicTrackFinished());
        engine.stopMusic();
        TVR_CHECK(!engine.hasMusicTrackFinished());
    }
    std::filesystem::remove_all(tmpMusicDir, ec);

    engine.shutdown();

    std::cout << "[INFO] Audio: SPU ADPCM 56 samples OK, CD-XA sector " << xaPcm.size()
              << " stereo samples OK, AudioEngine mix energy=" << energy << "\n";
}

void testGlbCockpitLoader() {
    const char* kGlbCandidates[] = {
        "/mnt/c/Users/flowp/gan turismo/TurismoVR/app/src/main/assets/cockpit/jdm_gt_cockpit.glb",
        "C:/Users/flowp/gan turismo/TurismoVR/app/src/main/assets/cockpit/jdm_gt_cockpit.glb",
    };
    std::string glbPath;
    for (const char* p : kGlbCandidates) {
        if (std::filesystem::exists(p)) {
            glbPath = p;
            break;
        }
    }
    TVR_REQUIRE(!glbPath.empty());

    render_internal::GlbCockpitAsset asset;
    TVR_REQUIRE(render_internal::parseCockpitGlbFile(glbPath, asset));
    TVR_CHECK(asset.valid);
    TVR_CHECK(asset.totalTriangles >= 10000);
    TVR_CHECK(!asset.cockpitShell.empty());
    TVR_CHECK(!asset.steeringWheel.empty());
    TVR_CHECK(!asset.mirrorHousing.empty());
    TVR_CHECK(!asset.mirrorGlass.empty());
    TVR_CHECK(!asset.gaugeClusterBase.empty());
    TVR_CHECK(!asset.digitalLcd.empty());
    TVR_CHECK(asset.images.size() >= 3);
    for (const RgbaTexture& img : asset.images) {
        TVR_CHECK(img.valid());
        TVR_CHECK(img.width == 2048 && img.height == 2048);
    }

    auto checkGlbPrims = [](const std::vector<render_internal::GlbPrimitive>& prims, const char* label) {
        for (const auto& p : prims) {
            TVR_CHECK_MSG(!p.vertices.empty() && !p.indices.empty(), label);
            for (const auto& v : p.vertices) {
                TVR_CHECK(isFiniteVec3(v.pos));
                TVR_CHECK(isFiniteVec3(v.normal));
                TVR_CHECK(std::isfinite(v.tangent.x) && std::isfinite(v.tangent.y) &&
                          std::isfinite(v.tangent.z) && std::isfinite(v.tangent.w));
                TVR_CHECK(std::isfinite(v.uv.x) && std::isfinite(v.uv.y));
            }
        }
    };
    checkGlbPrims(asset.cockpitShell, "CockpitShell");
    checkGlbPrims(asset.steeringWheel, "SteeringWheel");
    checkGlbPrims(asset.mirrorHousing, "MirrorHousing");
    checkGlbPrims(asset.mirrorGlass, "MirrorGlass");
    checkGlbPrims(asset.gaugeClusterBase, "GaugeClusterBase");
    checkGlbPrims(asset.digitalLcd, "DigitalLcd");

    VrRenderer renderer;
    TVR_CHECK(renderer.initialize(512, 192));
    TVR_CHECK(renderer.loadCockpitGlbFile(glbPath));

    // v7: Verify custom_parts.glb (41 named nodes = 21 v6 + 20 CHARM_01..20, <= 4.0 MB, pivots & sightline)
    const char* kCustomCandidates[] = {
        "/mnt/c/Users/flowp/gan turismo/TurismoVR/app/src/main/assets/cockpit/custom_parts.glb",
        "C:/Users/flowp/gan turismo/TurismoVR/app/src/main/assets/cockpit/custom_parts.glb",
    };
    std::string customPath;
    for (const char* p : kCustomCandidates) {
        if (std::filesystem::exists(p)) {
            customPath = p;
            break;
        }
    }
    TVR_REQUIRE(!customPath.empty());
    const uintmax_t customBytes = std::filesystem::file_size(customPath);
    TVR_CHECK_MSG(customBytes > 10000 && customBytes <= 4u * 1024u * 1024u,
                  "customBytes=" + std::to_string(customBytes));

    render_internal::CustomPartsAsset customAsset;
    TVR_REQUIRE(render_internal::parseCustomPartsGlbFile(customPath, customAsset));
    TVR_CHECK(customAsset.valid);
    TVR_CHECK_MSG(customAsset.parts.size() == 41,
                  "partsCount=" + std::to_string(customAsset.parts.size()));
    TVR_CHECK_MSG(customAsset.totalTriangles >= 30000,
                  "customTris=" + std::to_string(customAsset.totalTriangles));

    const char* kRequiredParts[] = {
        "WHEEL_JDM_3SPOKE", "WHEEL_CARBON_GT3", "WHEEL_VINTAGE_WOOD",
        "WHEEL_DRIFT_SUEDE", "WHEEL_F1_YOKE",
        "RIM_TE37_6SPOKE", "RIM_STAR_5SPOKE", "RIM_BBS_MESH",
        "RIM_WATANABE_8SPOKE", "RIM_AERO_TURBINE", "RIM_TRACK_10SPOKE",
        "ACC_MIRROR_CHARM", "ACC_DASH_MASCOT", "ACC_BOOST_POD", "ACC_TURBO_TIMER",
        "SWITCH_CARBON_TOGGLE", "SWITCH_RALLY_BREAKER", "SWITCH_NEON_CYBER",
        "KNOB_TITANIUM_BALL", "KNOB_KATANA_HILT", "KNOB_CARBON_PISTOL",
        "CHARM_01", "CHARM_02", "CHARM_03", "CHARM_04", "CHARM_05",
        "CHARM_06", "CHARM_07", "CHARM_08", "CHARM_09", "CHARM_10",
        "CHARM_11", "CHARM_12", "CHARM_13", "CHARM_14", "CHARM_15",
        "CHARM_16", "CHARM_17", "CHARM_18", "CHARM_19", "CHARM_20",
    };
    for (const char* partName : kRequiredParts) {
        const render_internal::CustomPartMesh* part = customAsset.findPart(partName);
        TVR_CHECK_MSG(part != nullptr, partName);
        if (part == nullptr) continue;
        TVR_CHECK_MSG(!part->primitives.empty(), partName);
        TVR_CHECK_MSG(part->bounds.valid(), partName);
        checkGlbPrims(part->primitives, partName);
        if (std::string(partName).rfind("RIM_", 0) == 0) {
            TVR_CHECK_MSG(part->outerFaceIsPosX, partName);
            const float maxR = std::max({std::abs(part->bounds.min.y), std::abs(part->bounds.max.y),
                                         std::abs(part->bounds.min.z), std::abs(part->bounds.max.z)});
            TVR_CHECK_MSG(maxR >= 0.85f && maxR <= 1.15f,
                          std::string(partName) + " maxR=" + std::to_string(maxR));
        } else if (std::string(partName).rfind("CHARM_", 0) == 0) {
            // Pivot rule: top cord attachment near y=0, hanging downward along -Y
            TVR_CHECK_MSG(part->bounds.max.y <= 0.01f && part->bounds.max.y >= -0.01f,
                          std::string(partName) + " maxY=" + std::to_string(part->bounds.max.y));
            TVR_CHECK_MSG(part->bounds.min.y < -0.04f && part->bounds.min.y >= -0.15f,
                          std::string(partName) + " minY=" + std::to_string(part->bounds.min.y));
            const Vec3 sz = part->bounds.size();
            TVR_CHECK_MSG(sz.x <= 0.08f && sz.z <= 0.08f,
                          std::string(partName) + " width=(" + std::to_string(sz.x) + "," + std::to_string(sz.z) + ")");
        }
    }

    // Verify no accessory or mounted charm blocks the driver eye-to-gauge cluster sightline
    const Vec3 eyeP = asset.driverEyeAnchor;
    const Vec3 gaugeP = asset.gaugeClusterBounds.center();
    const Vec3 seg = gaugeP - eyeP;
    const float segLenSq = seg.dot(seg);
    TVR_REQUIRE(segLenSq > 1e-4f);
    auto checkSightlineClear = [&](const char* name, const Vec3& mountOffset) {
        const render_internal::CustomPartMesh* part = customAsset.findPart(name);
        if (part == nullptr) return;
        int blockedVerts = 0;
        for (const auto& prim : part->primitives) {
            for (const auto& v : prim.vertices) {
                const Vec3 wp = v.pos + mountOffset;
                const float t = (wp - eyeP).dot(seg) / segLenSq;
                if (t > 0.05f && t < 0.95f) {
                    const Vec3 closest = eyeP + seg * t;
                    if ((wp - closest).length() < 0.055f) {
                        ++blockedVerts;
                    }
                }
            }
        }
        TVR_CHECK_MSG(blockedVerts == 0,
                      std::string(name) + " blockedSightlineVerts=" + std::to_string(blockedVerts));
    };
    const char* kAccParts[] = {"ACC_MIRROR_CHARM", "ACC_DASH_MASCOT", "ACC_BOOST_POD", "ACC_TURBO_TIMER"};
    for (const char* accName : kAccParts) {
        checkSightlineClear(accName, {0.0f, 0.0f, 0.0f});
    }
    const Vec3 kMirrorCharmMount{0.0f, 1.215f, -0.24f};
    for (int ci = 1; ci <= 20; ++ci) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "CHARM_%02d", ci);
        checkSightlineClear(buf, kMirrorCharmMount);
    }

    TVR_CHECK(renderer.loadCustomPartsGlbFile(customPath));
    renderer.setBuiltinDecal(10, 42);
    renderer.shutdown();

    std::cout << "[INFO] GLB Cockpit OK: tris=" << asset.totalTriangles
              << " customParts=" << customAsset.parts.size()
              << " customTris=" << customAsset.totalTriangles << " bytes=" << customBytes << "\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::string exportDir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--export-cockpit") {
            exportDir = argv[i + 1];
        }
    }

    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));

    testCockpitAndRendererMath(disc, exportDir);
    testVirtualSteeringWheelAndInput();
    testSpuAdpcmAndAudio(disc);
    testGlbCockpitLoader();

    if (failureCount() != 0) {
        std::cerr << "test_cockpit_vr_audio FAILED with " << failureCount() << " failures\n";
        return 1;
    }
    std::cout << "test_cockpit_vr_audio PASSED\n";
    return 0;
}
