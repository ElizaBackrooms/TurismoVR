#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "turismo/disc_reader.h"
#include "turismo/types.h"

namespace turismo {

struct Vertex {
    Vec3 pos;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec2 uv;
    ColorRgba8 color;
    float envWeight = 0.0f;
};

struct SubMesh {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;  // Triangles, CCW in OpenXR space
    int textureIndex = 0;
    bool semiTransparent = false;
    bool envMapped = false;
};

struct MeshLod {
    float switchDistanceMeters = 0.0f;
    std::vector<SubMesh> submeshes;
    Aabb bounds;
};

struct CarSpecInfo {
    uint16_t id = 0;
    std::string code;
    std::string name;
    std::string maker;
    uint8_t drivetrain = 0;   // 0=FR/MR, 1=FF, 2=4WD_VCD, 3=4WD_FIXED, 4=4WD_ACTIVE
    uint16_t massKg = 1200;
    uint16_t powerHp = 200;
    uint16_t torqueNm = 240;
    uint16_t idleRpm = 900;
    uint16_t redlineRpm = 7000;
    uint16_t maxRpm = 8000;
    float frontLenMeters = 2.1f;
    float rearLenMeters = 2.1f;
    float widthMeters = 1.75f;
    float heightMeters = 1.30f;
    float wheelRadiusF = 0.31f;
    float wheelRadiusR = 0.31f;
    float frontTorqueSplit = 0.0f;  // 0..1 for 4WD
    std::array<float, 8> gearRatios{
        -3.20f, 3.30f, 2.10f, 1.50f, 1.15f, 0.90f, 0.74f, 0.0f
    };  // [0]=Reverse, [1..6]=1st..6th
    uint8_t gearCount = 5;
    float finalDrive = 4.10f;
    float dragCoeff = 0.32f;
    float downforceFront = 0.0f;
    float downforceRear = 0.0f;
    // (rpm, torque_Nm) curve points
    std::vector<std::pair<float, float>> torqueCurve;
    float turboBoostBar = 0.0f;
    uint16_t engineBank0 = 0;
    uint16_t engineBank1 = 1;
    uint8_t numColors = 1;
    std::vector<ColorRgba8> paintColors;
    bool isTrophyProp = false;  // True for non-drivable trophy/sculpture entries (e.g. carId 0 GT ribbon)
};

// All geometry & local offsets are in OpenXR car-local space:
// right-handed, Y-up, meters, -Z forward, CCW winding.
struct CarModel {
    uint16_t carId = 0;
    uint8_t colorIndex = 0;
    CarSpecInfo spec;
    std::vector<MeshLod> bodyLods;     // Nearest/highest detail at index 0
    std::vector<SubMesh> wheelLods;    // Wheel mesh LODs
    std::array<Vec3, 4> wheelOffsets;  // 0=FL, 1=FR, 2=RL, 3=RR
    std::array<float, 4> wheelRadii{0.31f, 0.31f, 0.31f, 0.31f};
    std::array<float, 4> wheelWidths{0.22f, 0.22f, 0.22f, 0.22f};
    SubMesh shadowMesh;
    std::vector<RgbaTexture> textures;

    // VR Cockpit & hood bounds derived from real CAR.DAT geometry
    Aabb bodyBounds;
    Aabb hoodBounds;
    Aabb cabinBounds;
    Vec3 driverEyeLocal{-0.33f, 1.08f, 0.15f};
    Vec3 steeringWheelLocal{-0.33f, 0.88f, -0.25f};
    Vec3 mirrorLocal{0.0f, 1.24f, -0.35f};
};

class CarLoader {
public:
    bool enumerateCars(const DiscReader& disc, std::vector<CarSpecInfo>& outCars) const;

    bool loadCar(const DiscReader& disc,
                 uint16_t carId,
                 uint8_t colorIndex,
                 CarModel& outCar,
                 bool racingMod = false) const;

    bool loadCarTexture(const DiscReader& disc,
                        uint16_t carId,
                        uint8_t colorIndex,
                        RgbaTexture& outTex,
                        bool racingMod = false) const;

    static bool exportObj(const CarModel& car,
                          const std::string& objPath,
                          const std::string& ppmTexPath = {});
};

}  // namespace turismo
