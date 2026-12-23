#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "turismo/car_loader.h"
#include "turismo/disc_reader.h"
#include "turismo/types.h"

namespace turismo {

enum class SurfaceType : uint8_t {
    Asphalt = 0,
    Curb = 1,
    OffTrackDirt = 2,
    DeepGrass = 3,
    Sand = 4,
    OffTrackGravel = 5,
    OffTrackFlat = 6,
    Apron = 7
};

struct CourseSector {
    uint16_t index = 0;
    uint16_t prevIndex = 0;
    uint16_t nextIndex = 0;
    Vec3 origin;
    Vec3 normal;  // Forward unit normal in OpenXR space
    Vec3 center;
    float distanceMeters = 0.0f;
    float scaleHere = 1.0f;
    float scaleNext = 1.0f;
    bool isPitCorridor = false;
};

struct CourseSurfaceTri {
    Vec3 v0;
    Vec3 v1;
    Vec3 v2;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    SurfaceType surface = SurfaceType::Asphalt;
    uint8_t surfaceDetail = 0;
    bool isPitLane = false;
    uint16_t sectorIndex = 0;
};

struct CourseWallSegment {
    Vec2 a;  // (x, z) in OpenXR meters
    Vec2 b;
    Vec2 normal;  // Inward-pointing unit normal in XZ plane
    uint16_t sectorIndex = 0;
    bool isPitWall = false;
};

struct CourseBlock {
    Aabb bounds;
    std::vector<SubMesh> submeshes;
    std::vector<uint16_t> visibleBlockIndices;
};

struct RacingLineWaypoint {
    Vec3 pos;
    Vec3 tangent{0.0f, 0.0f, -1.0f};
    float distanceMeters = 0.0f;
    float bankingRad = 0.0f;
    float curvature = 0.0f;
    float targetSpeedMps = 35.0f;
};

struct CourseLightFlare {
    Vec3 pos;
    Vec3 dir{0.0f, 0.0f, -1.0f};
    ColorRgba8 color;
    float radiusMeters = 1.0f;
};

struct SkyboxData {
    ColorRgba8 skyColor{70, 120, 210, 255};
    ColorRgba8 groundColor{40, 45, 40, 255};
    std::vector<SubMesh> domeSubmeshes;
    std::vector<RgbaTexture> textures;
};

struct CourseSummary {
    uint16_t id = 0;
    std::string name;
    float lengthMeters = 0.0f;
    uint16_t sectorCount = 0;
    uint16_t blockCount = 0;
    uint8_t gridSlots = 6;
};

// All geometry & poses are in OpenXR world space (Y-up, meters, -Z forward, CCW).
struct CourseModel {
    CourseSummary summary;
    std::vector<CourseBlock> blocks;
    std::vector<SubMesh> objects;
    std::vector<CourseSector> sectors;
    std::vector<CourseSurfaceTri> collisionTris;
    std::vector<CourseWallSegment> walls;
    std::vector<std::vector<RacingLineWaypoint>> racingLines;  // 0..2 race, 3 pit lane, 4 pit box
    std::array<Pose, 16> gridPoses;
    uint8_t gridCount = 6;
    std::vector<float> gapDistancesMeters;
    float lapLengthMeters = 0.0f;
    SkyboxData skybox;
    std::vector<RgbaTexture> textures;
    std::vector<CourseLightFlare> flares;
};

class CourseLoader {
public:
    bool enumerateCourses(const DiscReader& disc, std::vector<CourseSummary>& outCourses) const;

    bool loadCourse(const DiscReader& disc,
                    uint16_t courseId,
                    CourseModel& outCourse) const;

    static bool exportObj(const CourseModel& course,
                          const std::string& objPath,
                          const std::string& ppmTexPath = {});
};

}  // namespace turismo
