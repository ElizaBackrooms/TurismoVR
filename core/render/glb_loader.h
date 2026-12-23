#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "turismo/disc_reader.h"
#include "turismo/types.h"

namespace turismo::render_internal {

struct GlbVertex {
    Vec3 pos;
    Vec3 normal{0.0f, 1.0f, 0.0f};
    Vec4 tangent{1.0f, 0.0f, 0.0f, 1.0f};
    Vec2 uv{0.0f, 0.0f};
    ColorRgba8 color{255, 255, 255, 255};
};

struct GlbMaterial {
    std::string name;
    Vec4 baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    float normalScale = 1.0f;
    Vec3 emissiveFactor{0.0f, 0.0f, 0.0f};
    int baseColorImage = -1;
    int normalImage = -1;
    int ormImage = -1;
    int occlusionImage = -1;
    int emissiveImage = -1;
    bool doubleSided = false;
};

struct GlbPrimitive {
    std::vector<GlbVertex> vertices;
    std::vector<uint32_t> indices;
    int materialIndex = -1;
    Aabb bounds;
    bool uvTopIsZero = false;
};

struct GlbCockpitAsset {
    bool valid = false;
    std::vector<RgbaTexture> images;
    std::vector<GlbMaterial> materials;

    // Articulated cockpit parts (CockpitShell in glTF cockpit space; SteeringWheel local to hub)
    std::vector<GlbPrimitive> cockpitShell;
    std::vector<GlbPrimitive> steeringWheel;
    std::vector<GlbPrimitive> mirrorHousing;
    std::vector<GlbPrimitive> mirrorGlass;
    std::vector<GlbPrimitive> gaugeClusterBase;
    std::vector<GlbPrimitive> digitalLcd;

    Vec3 driverEyeAnchor{-0.33f, 1.06f, 0.22f};
    Vec3 steeringWheelHubPos{-0.33f, 0.79f, -0.22f};
    Vec3 steeringWheelSpinAxis{0.0f, 0.333f, 0.943f};
    float steeringWheelTiltRad = -0.34f;
    Aabb mirrorGlassBounds;
    Aabb gaugeClusterBounds;
    Aabb digitalLcdBounds;
    size_t totalTriangles = 0;
};

struct CustomPartMesh {
    std::string name;
    std::vector<GlbPrimitive> primitives;
    Aabb bounds;
    Vec3 spinAxis{0.0f, 0.0f, 1.0f};
    bool outerFaceIsPosX = true;
};

struct CustomPartsAsset {
    bool valid = false;
    std::vector<RgbaTexture> images;
    std::vector<GlbMaterial> materials;
    std::unordered_map<std::string, CustomPartMesh> parts;  // Keyed lowercase by node name
    size_t totalTriangles = 0;

    const CustomPartMesh* findPart(std::string_view name) const;
};

bool parseCockpitGlb(std::span<const uint8_t> glbBytes, GlbCockpitAsset& outAsset);
bool parseCockpitGlbFile(const std::string& path, GlbCockpitAsset& outAsset);

bool parseCustomPartsGlb(std::span<const uint8_t> glbBytes, CustomPartsAsset& outAsset);
bool parseCustomPartsGlbFile(const std::string& path, CustomPartsAsset& outAsset);

bool loadImageFileRgba(const std::string& path, RgbaTexture& outTex);

}  // namespace turismo::render_internal
