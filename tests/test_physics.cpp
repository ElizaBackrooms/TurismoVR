#include "test_common.hpp"

#include <cmath>
#include <iostream>
#include <vector>

#include "turismo/car_loader.h"
#include "turismo/course_loader.h"
#include "turismo/disc_reader.h"
#include "turismo/physics.h"

namespace {

using namespace turismo;
using namespace turismo::test;

CourseModel buildStraightFlatTestCourse(float halfWidth = 14.0f, float halfLength = 2500.0f) {
    CourseModel c;
    c.summary.id = 999;
    c.summary.name = "Test Straight";
    c.summary.lengthMeters = halfLength * 2.0f;
    c.lapLengthMeters = halfLength * 2.0f;
    c.gridCount = 6;
    for (int i = 0; i < 6; ++i) {
        c.gridPoses[i].position = {(i % 2 == 0) ? -2.0f : 2.0f, 0.0f, 10.0f + i * 8.0f};
        c.gridPoses[i].orientation = Quat::identity();
    }

    // Two large asphalt triangles covering [-halfWidth, +halfWidth] x [-halfLength, +halfLength]
    CourseSurfaceTri t0;
    t0.v0 = {-halfWidth, 0.0f,  halfLength};
    t0.v1 = { halfWidth, 0.0f,  halfLength};
    t0.v2 = { halfWidth, 0.0f, -halfLength};
    t0.normal = {0.0f, 1.0f, 0.0f};
    t0.surface = SurfaceType::Asphalt;

    CourseSurfaceTri t1;
    t1.v0 = {-halfWidth, 0.0f,  halfLength};
    t1.v1 = { halfWidth, 0.0f, -halfLength};
    t1.v2 = {-halfWidth, 0.0f, -halfLength};
    t1.normal = {0.0f, 1.0f, 0.0f};
    t1.surface = SurfaceType::Asphalt;

    c.collisionTris.push_back(t0);
    c.collisionTris.push_back(t1);

    // Side walls at x = -halfWidth and x = +halfWidth
    CourseWallSegment leftWall;
    leftWall.a = {-halfWidth,  halfLength};
    leftWall.b = {-halfWidth, -halfLength};
    leftWall.normal = {1.0f, 0.0f};

    CourseWallSegment rightWall;
    rightWall.a = { halfWidth, -halfLength};
    rightWall.b = { halfWidth,  halfLength};
    rightWall.normal = {-1.0f, 0.0f};

    c.walls.push_back(leftWall);
    c.walls.push_back(rightWall);

    // Straight sectors so sector queries & progress work
    const int kSectors = 100;
    const float dz = (halfLength * 2.0f) / kSectors;
    for (int i = 0; i < kSectors; ++i) {
        CourseSector s;
        s.index = static_cast<uint16_t>(i);
        s.prevIndex = static_cast<uint16_t>((i + kSectors - 1) % kSectors);
        s.nextIndex = static_cast<uint16_t>((i + 1) % kSectors);
        const float z = halfLength - i * dz;
        s.origin = {0.0f, 0.0f, z};
        s.center = s.origin;
        s.normal = {0.0f, 0.0f, -1.0f};
        s.distanceMeters = i * dz;
        c.sectors.push_back(s);
    }

    return c;
}

CarSpecInfo buildSportsCarSpec() {
    CarSpecInfo spec;
    spec.id = 1;
    spec.name = "Test GT Sports";
    spec.drivetrain = 0;  // FR
    spec.massKg = 1220;
    spec.powerHp = 320;
    spec.torqueNm = 380;
    spec.idleRpm = 900;
    spec.redlineRpm = 7200;
    spec.maxRpm = 8000;
    spec.frontLenMeters = 2.15f;
    spec.rearLenMeters = 2.15f;
    spec.widthMeters = 1.78f;
    spec.heightMeters = 1.26f;
    spec.wheelRadiusF = 0.31f;
    spec.wheelRadiusR = 0.31f;
    spec.gearRatios = {-3.20f, 3.25f, 2.05f, 1.45f, 1.10f, 0.86f, 0.0f, 0.0f};
    spec.gearCount = 5;
    spec.finalDrive = 4.10f;
    spec.dragCoeff = 0.30f;
    spec.turboBoostBar = 0.7f;
    spec.torqueCurve = {
        {1000.0f, 220.0f},
        {2500.0f, 310.0f},
        {4500.0f, 380.0f},
        {6500.0f, 360.0f},
        {7500.0f, 300.0f},
        {8200.0f, 180.0f},
    };
    return spec;
}

void checkCarFinite(const CarPhysicsState& s) {
    TVR_CHECK(isFinitePose(s.chassisPose));
    TVR_CHECK(isFinitePose(s.bodyPose));
    TVR_CHECK(isFinitePose(s.prevBodyPose));
    TVR_CHECK(isFiniteVec3(s.velocityWorld));
    TVR_CHECK(std::isfinite(s.forwardSpeedMps));
    TVR_CHECK(std::isfinite(s.lateralSpeedMps));
    TVR_CHECK(std::isfinite(s.speedometerKmh));
    TVR_CHECK(std::isfinite(s.engineRpm));
    TVR_CHECK(std::isfinite(s.turboBoostBar));
    TVR_CHECK(std::isfinite(s.steerAngleRad));
    TVR_CHECK(std::isfinite(s.pitchRad));
    TVR_CHECK(std::isfinite(s.rollRad));
    for (const WheelState& w : s.wheels) {
        TVR_CHECK(isFinitePose(w.worldPose));
        TVR_CHECK(std::isfinite(w.compressionMeters));
        TVR_CHECK(std::isfinite(w.spinAngleRad));
        TVR_CHECK(std::isfinite(w.slipRatio));
        TVR_CHECK(std::isfinite(w.slipAngleRad));
        TVR_CHECK(std::isfinite(w.tireLoadN));
    }
}

void testAccelerationShiftsAndBraking() {
    CourseModel track = buildStraightFlatTestCourse(20.0f, 4000.0f);
    CarSpecInfo carSpec = buildSportsCarSpec();

    PhysicsWorld world;
    world.reset(track, {carSpec}, 0);

    CarControlInput input;
    input.throttle = 1.0f;
    input.brake = 0.0f;
    input.steer = 0.0f;
    input.autoTransmission = true;
    input.absEnabled = true;
    input.tcsEnabled = true;

    int8_t maxGearSeen = 1;
    float maxKmhSeen = 0.0f;
    float timeTo100Sec = -1.0f;
    const float startZ = world.car(0).chassisPose.position.z;

    // 35 seconds at 60Hz (2100 steps) full throttle straight
    for (int step = 0; step < 2100; ++step) {
        world.step(kPhysicsDt, input);
        const auto& s = world.car(0);
        checkCarFinite(s);
        maxGearSeen = std::max(maxGearSeen, s.gear);
        maxKmhSeen = std::max(maxKmhSeen, s.speedometerKmh);
        if (timeTo100Sec < 0.0f && s.speedometerKmh >= 100.0f) {
            timeTo100Sec = (step + 1) * kPhysicsDt;
        }
    }

    const auto& peakState = world.car(0);
    TVR_CHECK_MSG(timeTo100Sec > 1.5f && timeTo100Sec < 12.0f, std::to_string(timeTo100Sec));
    TVR_CHECK_MSG(maxKmhSeen >= 180.0f, std::to_string(maxKmhSeen));
    TVR_CHECK_MSG(maxGearSeen >= 5, std::to_string(maxGearSeen));
    // Facing -Z forward -> Z must have decreased significantly
    TVR_CHECK(peakState.chassisPose.position.z < startZ - 500.0f);

    // Braking test: full brake until stopped (release before brake-hold-to-Reverse kicks in)
    input.throttle = 0.0f;
    input.brake = 1.0f;
    for (int step = 0; step < 600; ++step) {
        world.step(kPhysicsDt, input);
        checkCarFinite(world.car(0));
        if (world.car(0).speedometerKmh < 2.0f) {
            break;
        }
    }
    TVR_CHECK_MSG(world.car(0).speedometerKmh < 5.0f,
                  std::to_string(world.car(0).speedometerKmh));

    std::cout << "[INFO] Accel/Brake: 0-100 km/h in " << timeTo100Sec
              << "s, peak=" << maxKmhSeen << " km/h, maxGear=" << static_cast<int>(maxGearSeen)
              << ", post-brake=" << world.car(0).speedometerKmh << " km/h\n";
}

void testCorneringSymmetryAndWallCollision() {
    auto runTurn = [](float steerValue) -> float {
        CourseModel track = buildStraightFlatTestCourse(80.0f, 1000.0f);
        CarSpecInfo spec = buildSportsCarSpec();
        PhysicsWorld world;
        world.reset(track, {spec}, 0);
        const float startX = world.car(0).chassisPose.position.x;

        CarControlInput in;
        in.throttle = 1.0f;
        in.autoTransmission = true;
        for (int i = 0; i < 180; ++i) {
            world.step(kPhysicsDt, in);
        }
        in.throttle = 0.55f;
        in.steer = steerValue;
        for (int i = 0; i < 180; ++i) {
            world.step(kPhysicsDt, in);
            checkCarFinite(world.car(0));
        }
        return world.car(0).chassisPose.position.x - startX;
    };

    const float dxLeft = runTurn(-0.75f);
    const float dxRight = runTurn(+0.75f);
    TVR_CHECK_MSG(dxLeft < -3.0f, std::to_string(dxLeft));
    TVR_CHECK_MSG(dxRight > 3.0f, std::to_string(dxRight));
    TVR_CHECK_MSG(std::abs(std::abs(dxLeft) - std::abs(dxRight)) < 3.0f,
                  std::to_string(dxLeft) + " vs " + std::to_string(dxRight));

    // Wall collision test: narrow corridor, steer hard into right wall
    CourseModel narrowTrack = buildStraightFlatTestCourse(6.0f, 1000.0f);
    CarSpecInfo spec = buildSportsCarSpec();
    PhysicsWorld wallWorld;
    wallWorld.reset(narrowTrack, {spec}, 0);

    const SurfaceQueryResult sq = wallWorld.querySurface({0.0f, 1.0f, 0.0f}, 0);
    TVR_CHECK(sq.hit);
    TVR_CHECK(sq.surface == SurfaceType::Asphalt);
    TVR_CHECK(std::abs(sq.groundHeightMeters) < 0.1f);

    const WallHitResult wh = wallWorld.probeWallSweep({4.0f, 0.0f}, {8.0f, 0.0f}, 0);
    TVR_CHECK(wh.hit);
    TVR_CHECK(wh.hitNormal.x < -0.5f);

    CarControlInput wallIn;
    wallIn.throttle = 0.8f;
    wallIn.steer = 0.4f;
    for (int i = 0; i < 420; ++i) {
        wallWorld.step(kPhysicsDt, wallIn);
        checkCarFinite(wallWorld.car(0));
    }
    // Car must remain bounded inside corridor (no tunneling through wall at x = +6m)
    TVR_CHECK_MSG(wallWorld.car(0).chassisPose.position.x < 7.5f,
                  std::to_string(wallWorld.car(0).chassisPose.position.x));

    std::cout << "[INFO] Cornering: dxLeft=" << dxLeft << "m, dxRight=" << dxRight
              << "m, wallX=" << wallWorld.car(0).chassisPose.position.x << "m\n";
}

void testRealCourse10000Steps() {
    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));

    CourseLoader courseLoader;
    CourseModel course;
    TVR_REQUIRE(courseLoader.loadCourse(disc, 0, course));  // Grand Valley Speedway I

    CarLoader carLoader;
    CarModel carModel;
    TVR_REQUIRE(carLoader.loadCar(disc, 1, 0, carModel, false));

    std::vector<CarSpecInfo> specs(6, carModel.spec);
    for (size_t i = 0; i < specs.size(); ++i) {
        specs[i].id = static_cast<uint16_t>(1 + i);
    }

    PhysicsWorld world;
    // Set playerSlot = 255 so all 6 grid slots are AI-driven around the real track!
    world.reset(course, specs, 255);
    TVR_CHECK(world.carCount() == 6);

    CarControlInput dummyInput{};
    for (int step = 0; step < 10000; ++step) {
        world.step(kPhysicsDt, dummyInput);
        if (step % 25 == 0) {
            for (uint32_t c = 0; c < world.carCount(); ++c) {
                checkCarFinite(world.car(c));
            }
        }
    }

    float maxProgress = 0.0f;
    for (uint32_t c = 0; c < world.carCount(); ++c) {
        const auto& s = world.car(c);
        checkCarFinite(s);
        const float totalDist = (s.currentLap - 1) * course.lapLengthMeters + s.lapDistanceMeters;
        maxProgress = std::max(maxProgress, totalDist);
    }
    TVR_CHECK_MSG(maxProgress > 1500.0f, std::to_string(maxProgress));

    std::cout << "[INFO] 10,000-step 6-car Grand Valley stress test OK: lead progress="
              << maxProgress << " m\n";
}

void testMultiCourseAiAndPlayerHandling() {
    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));

    CourseLoader courseLoader;
    CarLoader carLoader;
    CarModel rx7;
    TVR_REQUIRE(carLoader.loadCar(disc, 1, 0, rx7, false));

    const uint16_t kCourseIds[] = {0, 1, 2, 8};
    for (uint16_t cid : kCourseIds) {
        CourseModel course;
        TVR_REQUIRE(courseLoader.loadCourse(disc, cid, course));

        std::vector<CarSpecInfo> specs(6, rx7.spec);
        for (size_t i = 0; i < specs.size(); ++i) {
            specs[i].id = static_cast<uint16_t>(1 + i);
        }

        PhysicsWorld world;
        world.reset(course, specs, 255);  // All 6 grid slots AI-driven
        TVR_REQUIRE(world.carCount() == 6);

        std::array<double, 6> sumKmh{};
        std::array<int, 6> impactFrames{};
        CarControlInput dummy{};
        for (int step = 0; step < 900; ++step) {
            world.step(kPhysicsDt, dummy);
            for (uint32_t c = 0; c < 6; ++c) {
                const auto& s = world.car(c);
                checkCarFinite(s);
                sumKmh[c] += s.speedometerKmh;
                if (s.impactImpulse > 0.15f) {
                    ++impactFrames[c];
                }
            }
        }

        for (uint32_t c = 0; c < 6; ++c) {
            const auto& s = world.car(c);
            const double avgKmh = sumKmh[c] / 900.0;
            const float progress =
                (s.currentLap - 1) * course.lapLengthMeters + s.lapDistanceMeters;
            TVR_CHECK_MSG(avgKmh > 60.0,
                          "course " + std::to_string(cid) + " car " + std::to_string(c) +
                              " avgKmh=" + std::to_string(avgKmh));
            TVR_CHECK_MSG(progress > 200.0f,
                          "course " + std::to_string(cid) + " car " + std::to_string(c) +
                              " progress=" + std::to_string(progress));
            TVR_CHECK_MSG(impactFrames[c] <= 15,
                          "course " + std::to_string(cid) + " car " + std::to_string(c) +
                              " impactFrames=" + std::to_string(impactFrames[c]));
        }
        std::cout << "[INFO] Course " << cid << " ('" << course.summary.name
                  << "') 15s 6-car AI OK: avg0=" << (sumKmh[0] / 900.0)
                  << " km/h, impFrames0=" << impactFrames[0] << "\n";
    }

    // Player RX7 smooth launch + left/right steering + trail-braking stability on Course 0
    CourseModel gv;
    TVR_REQUIRE(courseLoader.loadCourse(disc, 0, gv));
    PhysicsWorld playerWorld;
    playerWorld.reset(gv, {rx7.spec}, 0);

    CarControlInput in{};
    in.autoTransmission = true;
    in.absEnabled = true;
    in.tcsEnabled = true;
    in.throttle = 1.0f;
    float timeTo100 = -1.0f;
    // Straight acceleration for 5.5s (330 steps), then left/right slalom + braking
    for (int step = 0; step < 500; ++step) {
        if (step >= 330 && step < 370) {
            in.steer = -0.45f;
        } else if (step >= 370 && step < 410) {
            in.steer = 0.45f;
        } else {
            in.steer = 0.0f;
        }
        if (step >= 410) {
            in.throttle = 0.0f;
            in.brake = 0.85f;
        }
        playerWorld.step(kPhysicsDt, in);
        const auto& ps = playerWorld.car(0);
        checkCarFinite(ps);
        if (timeTo100 < 0.0f && ps.speedometerKmh >= 100.0f) {
            timeTo100 = (step + 1) * kPhysicsDt;
        }
        // Should never spin sideways wildly under gentle slalom & ABS braking
        TVR_CHECK(std::abs(ps.lateralSpeedMps) < 12.0f);
    }
    TVR_CHECK_MSG(timeTo100 > 1.5f && timeTo100 < 6.0f, std::to_string(timeTo100));
    std::cout << "[INFO] Player RX7 Course 0 handling OK: 0-100=" << timeTo100
              << "s, post-brake=" << playerWorld.car(0).speedometerKmh << " km/h\n";
}

void testV3BrakingReverseAndGridHold() {
    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));

    CarLoader carLoader;
    CarModel rx7;
    TVR_REQUIRE(carLoader.loadCar(disc, 1, 0, rx7, false));

    CourseModel straight = buildStraightFlatTestCourse(25.0f, 5000.0f);

    // 1. Braking distance 100 -> 0 km/h <= 45m on RX7 Aspec LM
    {
        PhysicsWorld w;
        w.reset(straight, {rx7.spec}, 0);
        CarControlInput in{};
        in.autoTransmission = true;
        in.absEnabled = true;
        in.tcsEnabled = true;
        in.throttle = 1.0f;
        for (int step = 0; step < 600; ++step) {
            w.step(kPhysicsDt, in);
            if (w.car(0).speedometerKmh >= 100.0f) {
                break;
            }
        }
        TVR_CHECK(w.car(0).speedometerKmh >= 100.0f);
        const float brakeStartZ = w.car(0).chassisPose.position.z;
        in.throttle = 0.0f;
        in.brake = 1.0f;
        float maxBrakeLat = 0.0f;
        for (int step = 0; step < 400; ++step) {
            w.step(kPhysicsDt, in);
            checkCarFinite(w.car(0));
            maxBrakeLat = std::max(maxBrakeLat, std::abs(w.car(0).lateralSpeedMps));
            if (w.car(0).speedometerKmh <= 1.0f) {
                break;
            }
        }
        const float stopDistM = brakeStartZ - w.car(0).chassisPose.position.z;
        TVR_CHECK_MSG(stopDistM > 15.0f && stopDistM < 33.0f,
                      "stopDistM=" + std::to_string(stopDistM));
        TVR_CHECK_MSG(maxBrakeLat < 1.0f, "maxBrakeLat=" + std::to_string(maxBrakeLat));
        std::cout << "[INFO] RX7 100->0 km/h braking distance: " << stopDistM
                  << " m (maxLat=" << maxBrakeLat << " m/s)\n";
    }

    // 2. Trail-braking 200 -> 60 km/h without spin-out
    {
        PhysicsWorld w;
        w.reset(straight, {rx7.spec}, 0);
        CarControlInput in{};
        in.autoTransmission = true;
        in.absEnabled = true;
        in.tcsEnabled = true;
        in.throttle = 1.0f;
        for (int step = 0; step < 1200; ++step) {
            w.step(kPhysicsDt, in);
            if (w.car(0).speedometerKmh >= 200.0f) {
                break;
            }
        }
        TVR_CHECK(w.car(0).speedometerKmh >= 198.0f);
        in.throttle = 0.0f;
        in.brake = 0.90f;
        in.steer = 0.35f;
        float maxLat = 0.0f;
        for (int step = 0; step < 300; ++step) {
            w.step(kPhysicsDt, in);
            checkCarFinite(w.car(0));
            maxLat = std::max(maxLat, std::abs(w.car(0).lateralSpeedMps));
            if (w.car(0).speedometerKmh <= 60.0f) {
                break;
            }
        }
        TVR_CHECK_MSG(w.car(0).speedometerKmh <= 62.0f,
                      std::to_string(w.car(0).speedometerKmh));
        TVR_CHECK_MSG(maxLat < 10.0f, "maxLat=" + std::to_string(maxLat));
        std::cout << "[INFO] RX7 200->60 km/h trail-brake OK: endKmh="
                  << w.car(0).speedometerKmh << ", maxLat=" << maxLat << " m/s\n";
    }

    // 3. Brake-hold-to-Reverse in AT mode + throttle back to 1st
    {
        PhysicsWorld w;
        w.reset(straight, {rx7.spec}, 0);
        CarControlInput in{};
        in.autoTransmission = true;
        in.brake = 0.85f;
        for (int step = 0; step < 120; ++step) {  // 2.0s brake hold at rest
            w.step(kPhysicsDt, in);
            checkCarFinite(w.car(0));
        }
        TVR_CHECK_MSG(w.car(0).gear == 0, "gear=" + std::to_string(w.car(0).gear));
        TVR_CHECK_MSG(w.car(0).forwardSpeedMps < -2.0f,
                      "fwd=" + std::to_string(w.car(0).forwardSpeedMps));

        in.brake = 0.0f;
        in.throttle = 0.85f;
        for (int step = 0; step < 120; ++step) {
            w.step(kPhysicsDt, in);
            checkCarFinite(w.car(0));
        }
        TVR_CHECK_MSG(w.car(0).gear >= 1, "gear=" + std::to_string(w.car(0).gear));
        TVR_CHECK_MSG(w.car(0).forwardSpeedMps > 2.0f,
                      "fwd=" + std::to_string(w.car(0).forwardSpeedMps));
        std::cout << "[INFO] Brake-hold Reverse -> 1st OK: fwd=" << w.car(0).forwardSpeedMps << " m/s\n";
    }

    // 4. 3-2-1-GO gridHold
    {
        CourseLoader courseLoader;
        CourseModel gv;
        TVR_REQUIRE(courseLoader.loadCourse(disc, 0, gv));
        std::vector<CarSpecInfo> specs(4, rx7.spec);
        PhysicsWorld w;
        w.reset(gv, specs, 0);

        std::array<Vec3, 4> startPos{};
        for (uint32_t i = 0; i < 4; ++i) {
            startPos[i] = w.car(i).chassisPose.position;
        }
        CarControlInput holdIn{};
        holdIn.throttle = 1.0f;
        holdIn.gridHold = true;
        for (int step = 0; step < 90; ++step) {  // 1.5s countdown hold
            w.step(kPhysicsDt, holdIn);
            for (uint32_t i = 0; i < 4; ++i) {
                checkCarFinite(w.car(i));
                const float moved = (w.car(i).chassisPose.position - startPos[i]).length();
                TVR_CHECK_MSG(moved < 0.05f, "moved=" + std::to_string(moved));
            }
        }
        TVR_CHECK_MSG(w.car(0).engineRpm > 2000.0f,
                      "revRpm=" + std::to_string(w.car(0).engineRpm));

        holdIn.gridHold = false;
        for (int step = 0; step < 120; ++step) {  // 2.0s after GO
            w.step(kPhysicsDt, holdIn);
        }
        TVR_CHECK(w.car(0).speedometerKmh > 40.0f);
        TVR_CHECK(w.car(1).speedometerKmh > 40.0f);
        std::cout << "[INFO] Grid Hold OK: revRpm=" << w.car(0).engineRpm
                  << ", post-GO P0=" << w.car(0).speedometerKmh << " km/h\n";
    }
}

void testV4GroundedTiresAndAsmCornering() {
    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));

    CarLoader carLoader;
    CarModel rx7;
    TVR_REQUIRE(carLoader.loadCar(disc, 1, 0, rx7, false));

    CourseModel flat = buildStraightFlatTestCourse(80.0f, 3000.0f);
    PhysicsWorld w;
    w.reset(flat, {rx7.spec}, 0);

    // 1. Grounded tires & bodyPose.position.y on flat Y=0 road
    CarControlInput in{};
    in.autoTransmission = true;
    in.stabilityControlEnabled = true;
    in.throttle = 1.0f;
    for (int step = 0; step < 30; ++step) {
        w.step(kPhysicsDt, in);
        checkCarFinite(w.car(0));
    }
    const auto& grounded = w.car(0);
    TVR_CHECK_MSG(std::abs(grounded.bodyPose.position.y - 0.0f) <= 0.08f,
                  "bodyY=" + std::to_string(grounded.bodyPose.position.y));
    for (int wi = 0; wi < 4; ++wi) {
        const float r = (wi < 2) ? rx7.spec.wheelRadiusF : rx7.spec.wheelRadiusR;
        const float wheelBottomY = grounded.wheels[wi].worldPose.position.y - r;
        TVR_CHECK_MSG(std::abs(wheelBottomY - 0.0f) <= 0.08f,
                      "wheelBottomY=" + std::to_string(wheelBottomY));
    }

    // 2. High-speed (~110 km/h) sweeping turn with ASM stability control enabled
    for (int step = 0; step < 300; ++step) {
        w.step(kPhysicsDt, in);
        if (w.car(0).speedometerKmh >= 110.0f) {
            break;
        }
    }
    TVR_CHECK(w.car(0).speedometerKmh >= 108.0f);
    const float startX = w.car(0).chassisPose.position.x;

    in.throttle = 0.85f;
    in.steer = 0.80f;
    float maxLatSpeed = 0.0f;
    for (int step = 0; step < 180; ++step) {  // 3.0s sweeping corner
        w.step(kPhysicsDt, in);
        const auto& s = w.car(0);
        checkCarFinite(s);
        maxLatSpeed = std::max(maxLatSpeed, std::abs(s.lateralSpeedMps));
    }
    const float latDisp = w.car(0).chassisPose.position.x - startX;
    TVR_CHECK_MSG(latDisp > 15.0f, "latDisp=" + std::to_string(latDisp));
    TVR_CHECK_MSG(maxLatSpeed < 8.0f, "maxLatSpeed=" + std::to_string(maxLatSpeed));
    TVR_CHECK(w.car(0).speedometerKmh > 80.0f);

    std::cout << "[INFO] v4 Grounded & ASM Sweeping Corner OK: bodyY="
              << grounded.bodyPose.position.y << "m, latDisp=" << latDisp
              << "m, maxLatSpeed=" << maxLatSpeed << "m/s, exitKmh="
              << w.car(0).speedometerKmh << "\n";
}

}  // namespace

int main() {
    testAccelerationShiftsAndBraking();
    testCorneringSymmetryAndWallCollision();
    testRealCourse10000Steps();
    testMultiCourseAiAndPlayerHandling();
    testV3BrakingReverseAndGridHold();
    testV4GroundedTiresAndAsmCornering();

    if (failureCount() != 0) {
        std::cerr << "test_physics FAILED with " << failureCount() << " failures\n";
        return 1;
    }
    std::cout << "test_physics PASSED\n";
    return 0;
}
