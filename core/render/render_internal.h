#pragma once

#include <cstdint>
#include <vector>

#include "turismo/car_loader.h"
#include "turismo/cockpit.h"
#include "turismo/renderer.h"
#include "turismo/types.h"

namespace turismo::render_internal {

struct GaugeClusterLayout {
    Vec3 tachCenterLocal;
    Vec3 speedCenterLocal;
    Vec3 digitalCenterLocal;
    Vec3 shiftLightCenterLocal;
    float dialRadiusMeters = 0.044f;
    float gaugeTiltRad = 0.22f;
    Vec2 digitalSizeMeters{0.072f, 0.044f};
};

// Shared layout computation so cockpit mesh generation and live needle/LCD rendering match exactly.
GaugeClusterLayout computeGaugeClusterLayout(const CockpitConfig& cfg);

// Generates a tessellated curved cylinder-arc SubMesh in panel-local space
// (panel center at origin, concave toward +Z user side, u in [0,1] left->right, v in [0,1] bottom->top).
SubMesh buildCurvedPanelMesh(float radiusM,
                             float widthM,
                             float heightM,
                             int cols = 28,
                             int rows = 8);

// Generates procedural 2048x2048 RGBA8888 PBR interior material atlas:
//   Tile A (u:0.01..0.49, v:0.01..0.49): 2x2 Twill Carbon Fiber (1024x1024)
//   Tile B (u:0.51..0.99, v:0.01..0.49): Fine Satin Dash Leather + Narrow Bevel Stitch (1024x1024)
//   Tile C (u:0.01..0.49, v:0.51..0.74): Machined Brushed Billet Aluminum (1024x512)
//   Tile D (u:0.51..0.99, v:0.51..0.74): Dark Alcantara/Carpet & Speaker Grille (1024x512)
//   Tile E (u:0.01..0.49, v:0.76..0.99): Illuminated 90s JDM Center Stack (1024x512)
//   Tile F (u:0.51..0.99, v:0.76..0.99): Bucket Seat Suede, Crimson Bolster & Harness (1024x512)
RgbaTexture buildCockpitMaterialAtlasTexture();

// Generates procedural RGBA8888 texture for the analog tach + speedo cluster face (1024x512).
RgbaTexture buildGaugeClusterFaceTexture(float redlineRpm, float maxRpm, bool useMph);

// Generates procedural RGBA8888 texture for the digital center LCD (gear, speed, lap, timer, rank).
RgbaTexture buildDigitalClusterTexture(const CockpitTelemetry& telemetry);

// Generates procedural RGBA8888 texture for the curved 3D VR Menu UI panel (1024x640).
RgbaTexture buildMenuPanelTexture(const VrMenuPanelState& menu);

// Generates GT1-style equirectangular sky/horizon/sun reflection environment map (256x128).
RgbaTexture buildEnvironmentMapTexture(const ColorRgba8& skyColor, const ColorRgba8& groundColor);

// Generates sleek dark-studio softbox environment map for the Garage Showroom (256x128).
RgbaTexture buildShowroomEnvironmentMapTexture();

// Generates a 24x24m studio floor SubMesh, 64-slice circular turntable, and distant horizon terrain disc.
SubMesh buildShowroomStudioFloorMesh();
SubMesh buildShowroomTurntableMesh();
SubMesh buildHorizonGroundMesh();

// Generates built-in car decals (1..9 liveries + 10 = custom #00..#99 motorsport roundel).
RgbaTexture buildBuiltinDecalTexture(int index, int customNumber = 77);

// Generates a contoured 3D VR racing glove mesh (sideSign = -1.0f left, +1.0f right).
SubMesh buildDriverGloveMesh(float sideSign);
SubMesh buildDriverGloveMesh(float sideSign, GloveStyle style);

// Generates 3D HUD textures for RaceCountdown (stage = 3,2,1, or 0 for GO!) and First-Race Controls Strip.
RgbaTexture buildCountdownHudTexture(int stage);
RgbaTexture buildControlsHintHudTexture();

// Integrated motorsport cockpit HUD pods (Top-Left Timing, Lower-Right Course Minimap, Dash-Top Telemetry).
struct MinimapBakeData {
    RgbaTexture baseTex;
    float minX = 0.0f;
    float maxX = 1.0f;
    float minZ = 0.0f;
    float maxZ = 1.0f;
    float scale = 1.0f;
    float padX = 0.0f;
    float padY = 0.0f;
    bool valid = false;
};

RgbaTexture buildRaceTimingHudTexture(const CockpitTelemetry& telemetry);
MinimapBakeData bakeCourseMinimapBase(const CourseModel& course);
RgbaTexture compositeTrackMinimapTexture(const MinimapBakeData& base,
                                         const std::vector<MinimapCarDot>& cars);
RgbaTexture buildDashTelemetryHudTexture(const CockpitTelemetry& telemetry);

// Computes a standard symmetric perspective projection matrix (OpenGL conventions).
Mat4 makePerspectiveMatrix(float fovYRad, float aspect, float nearZ, float farZ);

// Computes a view matrix from a world-space camera pose (inverse of Mat4::fromPose).
Mat4 makeViewMatrixFromPose(const Pose& worldPose);

// Builds a translation * rotation * scale matrix.
Mat4 makeTranslateMatrix(const Vec3& t);
Mat4 makeRotateAxisAngleMatrix(const Vec3& axis, float radians);

}  // namespace turismo::render_internal
