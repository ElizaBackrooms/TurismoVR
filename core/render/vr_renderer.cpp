#include "turismo/renderer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>

#include "glb_loader.h"
#include "render_internal.h"

#ifndef TURISMO_HOST_BUILD
#include <GLES3/gl32.h>
#include <android/log.h>
#define TURISMO_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "TurismoRender", __VA_ARGS__)
#define TURISMO_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TurismoRender", __VA_ARGS__)
#else
#define TURISMO_LOGE(...) ((void)0)
#define TURISMO_LOGI(...) ((void)0)
#endif

namespace turismo {

#ifdef TURISMO_HOST_BUILD

struct VrRenderer::Impl {
    bool initialized = false;
    int mirrorWidth = 512;
    int mirrorHeight = 192;
    size_t uploadedCourseBlocks = 0;
    size_t uploadedCarSubmeshes = 0;
    size_t uploadedCockpitVerts = 0;
    bool mirrorPassExecuted = false;
    render_internal::GlbCockpitAsset glbCockpit;
    render_internal::CustomPartsAsset customParts;
    RgbaTexture customDecalTex;
    int builtinDecalIndex = 0;
    int builtinDecalNumber = 77;
};

VrRenderer::VrRenderer() : impl_(std::make_unique<Impl>()) {}
VrRenderer::~VrRenderer() = default;
VrRenderer::VrRenderer(VrRenderer&&) noexcept = default;
VrRenderer& VrRenderer::operator=(VrRenderer&&) noexcept = default;

bool VrRenderer::initialize(int mirrorWidth, int mirrorHeight) {
    impl_->mirrorWidth = std::max(64, mirrorWidth);
    impl_->mirrorHeight = std::max(64, mirrorHeight);
    impl_->initialized = true;
    return true;
}

void VrRenderer::shutdown() {
    impl_->initialized = false;
    impl_->uploadedCourseBlocks = 0;
    impl_->uploadedCarSubmeshes = 0;
    impl_->uploadedCockpitVerts = 0;
    impl_->mirrorPassExecuted = false;
    impl_->glbCockpit = render_internal::GlbCockpitAsset{};
    impl_->customParts = render_internal::CustomPartsAsset{};
    impl_->customDecalTex = RgbaTexture{};
    impl_->builtinDecalIndex = 0;
    impl_->builtinDecalNumber = 77;
}

bool VrRenderer::loadCockpitGlb(std::span<const uint8_t> glbBytes) {
    render_internal::GlbCockpitAsset parsed;
    if (!render_internal::parseCockpitGlb(glbBytes, parsed)) {
        return false;
    }
    impl_->glbCockpit = std::move(parsed);
    return true;
}

bool VrRenderer::loadCockpitGlbFile(const std::string& path) {
    render_internal::GlbCockpitAsset parsed;
    if (!render_internal::parseCockpitGlbFile(path, parsed)) {
        return false;
    }
    impl_->glbCockpit = std::move(parsed);
    return true;
}

bool VrRenderer::loadCustomPartsGlb(std::span<const uint8_t> glbBytes) {
    render_internal::CustomPartsAsset parsed;
    if (!render_internal::parseCustomPartsGlb(glbBytes, parsed)) {
        return false;
    }
    impl_->customParts = std::move(parsed);
    return true;
}

bool VrRenderer::loadCustomPartsGlbFile(const std::string& path) {
    render_internal::CustomPartsAsset parsed;
    if (!render_internal::parseCustomPartsGlbFile(path, parsed)) {
        return false;
    }
    impl_->customParts = std::move(parsed);
    return true;
}

bool VrRenderer::setCustomDecalFile(const std::string& path) {
    RgbaTexture tex;
    if (!render_internal::loadImageFileRgba(path, tex)) {
        return false;
    }
    impl_->customDecalTex = std::move(tex);
    return true;
}

void VrRenderer::setBuiltinDecal(int index, int customNumber) {
    impl_->builtinDecalIndex = std::clamp(index, 0, 10);
    impl_->builtinDecalNumber = std::clamp(customNumber, 0, 99);
}

bool VrRenderer::uploadCourse(const CourseModel& course) {
    if (!impl_->initialized) {
        return false;
    }
    impl_->uploadedCourseBlocks = course.blocks.size();
    return true;
}

bool VrRenderer::uploadCar(const CarModel& car) {
    if (!impl_->initialized) {
        return false;
    }
    size_t count = 0;
    for (const auto& lod : car.bodyLods) {
        count += lod.submeshes.size();
    }
    count += car.wheelLods.size();
    impl_->uploadedCarSubmeshes = count;
    return true;
}

bool VrRenderer::uploadCockpit(const CockpitMeshSet& cockpit) {
    if (!impl_->initialized) {
        return false;
    }
    impl_->uploadedCockpitVerts =
        cockpit.interiorShell.vertices.size() +
        cockpit.steeringWheel.vertices.size() +
        cockpit.mirrorHousing.vertices.size() +
        cockpit.mirrorGlass.vertices.size() +
        cockpit.gaugeClusterBase.vertices.size() +
        cockpit.tachNeedle.vertices.size() +
        cockpit.speedNeedle.vertices.size();
    return true;
}

void VrRenderer::renderMirrorPass(const RenderFrameInput& frame) {
    if (!impl_->initialized || !frame.cockpitCfg) {
        return;
    }
    impl_->mirrorPassExecuted = true;
}

void VrRenderer::renderEye(const VrEyeView& eye, const RenderFrameInput& frame) {
    if (!impl_->initialized || eye.viewportWidth <= 0 || eye.viewportHeight <= 0) {
        return;
    }
    (void)frame;
}

#else  // Android OpenGL ES 3.2 implementation

namespace {

struct GpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei indexCount = 0;
    int textureIndex = -1;
    bool semiTransparent = false;
    bool envMapped = false;

    void destroy() {
        if (ebo) glDeleteBuffers(1, &ebo);
        if (vbo) glDeleteBuffers(1, &vbo);
        if (vao) glDeleteVertexArrays(1, &vao);
        vao = vbo = ebo = 0;
        indexCount = 0;
    }
};

struct GpuCourse {
    const CourseModel* sourcePtr = nullptr;
    uint16_t courseId = 0xFFFFu;
    size_t blockCount = 0;
    size_t textureCount = 0;
    struct Block {
        Aabb bounds;
        std::vector<GpuMesh> meshes;
    };
    std::vector<Block> blocks;
    std::vector<GpuMesh> objects;
    std::vector<GpuMesh> skyDomeMeshes;
    std::vector<GLuint> textures;
    std::vector<GLuint> skyTextures;
    GLuint envTexture = 0;

    void destroy() {
        for (auto& b : blocks) {
            for (auto& m : b.meshes) m.destroy();
        }
        blocks.clear();
        for (auto& m : objects) m.destroy();
        objects.clear();
        for (auto& m : skyDomeMeshes) m.destroy();
        skyDomeMeshes.clear();
        if (!textures.empty()) {
            glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
            textures.clear();
        }
        if (!skyTextures.empty()) {
            glDeleteTextures(static_cast<GLsizei>(skyTextures.size()), skyTextures.data());
            skyTextures.clear();
        }
        if (envTexture) {
            glDeleteTextures(1, &envTexture);
            envTexture = 0;
        }
    }
};

struct GpuCar {
    const CarModel* sourcePtr = nullptr;
    uint16_t carId = 0xFFFFu;
    uint8_t colorIndex = 0xFFu;
    size_t signatureVerts = 0;
    std::vector<std::vector<GpuMesh>> bodyLods;
    std::vector<GpuMesh> wheelLods;
    GpuMesh shadowMesh;
    std::vector<GLuint> textures;

    void destroy() {
        for (auto& lod : bodyLods) {
            for (auto& m : lod) m.destroy();
        }
        bodyLods.clear();
        for (auto& w : wheelLods) w.destroy();
        wheelLods.clear();
        shadowMesh.destroy();
        if (!textures.empty()) {
            glDeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
            textures.clear();
        }
    }
};

struct DigitalClusterKey {
    int8_t gear = -1;
    int speedInt = -1;
    int32_t currentLap = -1;
    int32_t totalLaps = -1;
    int32_t rank = -1;
    int32_t totalCars = -1;
    int lapTenths = -1;
    int bestTenths = -1;
    bool useMph = true;
    bool redlineFlash = false;

    bool operator==(const DigitalClusterKey&) const = default;
};

DigitalClusterKey makeDigitalKey(const CockpitTelemetry& t) {
    const float spd = t.useMph ? t.speedMph : t.speedKmh;
    const int lapT = (t.lapTimeSec > 0.0 && std::isfinite(t.lapTimeSec))
                             ? static_cast<int>(std::llround(t.lapTimeSec * 10.0))
                             : -1;
    const int bestT = (t.bestLapTimeSec > 0.0 && std::isfinite(t.bestLapTimeSec))
                              ? static_cast<int>(std::llround(t.bestLapTimeSec * 10.0))
                              : -1;
    return {
        t.gear,
        std::max(0, static_cast<int>(std::lround(spd))),
        t.currentLap,
        t.totalLaps,
        t.rank,
        t.totalCars,
        lapT,
        bestT,
        t.useMph,
        t.rpm >= t.redlineRpm * 0.96f
    };
}

uint64_t hashMixBytes(uint64_t h, const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

uint64_t hashString(uint64_t h, const std::string& s) {
    const uint64_t len = s.size();
    h = hashMixBytes(h, &len, sizeof(len));
    if (!s.empty()) {
        h = hashMixBytes(h, s.data(), s.size());
    }
    return h;
}

uint64_t computeMenuStateHash(const VrMenuPanelState& menu) {
    uint64_t h = 14695981039346656037ull;
    const uint8_t kindByte = static_cast<uint8_t>(menu.kind);
    h = hashMixBytes(h, &kindByte, sizeof(kindByte));
    h = hashString(h, menu.title);
    h = hashString(h, menu.subtitle);
    h = hashString(h, menu.statusBanner);
    const int progStep = static_cast<int>(std::lround(std::clamp(menu.loadingProgress, 0.0f, 1.0f) * 200.0f));
    h = hashMixBytes(h, &progStep, sizeof(progStep));
    h = hashString(h, menu.loadingDetail);
    const uint64_t infoCount = menu.infoLines.size();
    h = hashMixBytes(h, &infoCount, sizeof(infoCount));
    for (const auto& line : menu.infoLines) {
        h = hashString(h, line);
    }
    const bool hasSplash = (menu.splashArtwork != nullptr && menu.splashArtwork->valid());
    const int splashW = hasSplash ? menu.splashArtwork->width : 0;
    const int splashH = hasSplash ? menu.splashArtwork->height : 0;
    h = hashMixBytes(h, &hasSplash, sizeof(hasSplash));
    h = hashMixBytes(h, &splashW, sizeof(splashW));
    h = hashMixBytes(h, &splashH, sizeof(splashH));
    const bool hasBackdrop = (menu.backdropArtwork != nullptr && menu.backdropArtwork->valid());
    const int backdropW = hasBackdrop ? menu.backdropArtwork->width : 0;
    const int backdropH = hasBackdrop ? menu.backdropArtwork->height : 0;
    h = hashMixBytes(h, &hasBackdrop, sizeof(hasBackdrop));
    h = hashMixBytes(h, &backdropW, sizeof(backdropW));
    h = hashMixBytes(h, &backdropH, sizeof(backdropH));
    const bool hasTitleLogo = (menu.titleLogoArtwork != nullptr && menu.titleLogoArtwork->valid());
    const int titleLogoW = hasTitleLogo ? menu.titleLogoArtwork->width : 0;
    const int titleLogoH = hasTitleLogo ? menu.titleLogoArtwork->height : 0;
    h = hashMixBytes(h, &hasTitleLogo, sizeof(hasTitleLogo));
    h = hashMixBytes(h, &titleLogoW, sizeof(titleLogoW));
    h = hashMixBytes(h, &titleLogoH, sizeof(titleLogoH));
    const uint8_t winFlags =
        (menu.showWindowChrome ? 1u : 0u) |
        (menu.titleBarHovered ? 2u : 0u) |
        (menu.titleBarDragging ? 4u : 0u) |
        (menu.resizeHandleHovered ? 8u : 0u) |
        (menu.resizeDragging ? 16u : 0u) |
        (menu.showMiniMusicPlayer ? 32u : 0u) |
        (menu.miniMusicPaused ? 64u : 0u);
    const int rawPct = static_cast<int>(std::lround(std::clamp(menu.windowScale, 0.5f, 2.0f) * 100.0f));
    const int scalePct = (menu.resizeHandleHovered || menu.resizeDragging) ? (((rawPct + 2) / 5) * 5) : 0;
    h = hashMixBytes(h, &winFlags, sizeof(winFlags));
    h = hashMixBytes(h, &scalePct, sizeof(scalePct));
    h = hashMixBytes(h, &menu.miniMusicHoveredBtn, sizeof(menu.miniMusicHoveredBtn));
    h = hashString(h, menu.miniMusicTrackTitle);
    h = hashMixBytes(h, &menu.focusedIndex, sizeof(menu.focusedIndex));
    const uint64_t btnCount = menu.buttons.size();
    h = hashMixBytes(h, &btnCount, sizeof(btnCount));
    for (const auto& b : menu.buttons) {
        h = hashString(h, b.label);
        h = hashString(h, b.sublabel);
        const uint8_t flags = (b.selected ? 1u : 0u) | (b.hovered ? 2u : 0u) | (b.enabled ? 4u : 0u);
        h = hashMixBytes(h, &flags, sizeof(flags));
    }
    return h;
}

struct FrustumPlane {
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 0.0f;
    float d = 0.0f;
};

using Frustum6 = std::array<FrustumPlane, 6>;

Frustum6 extractFrustumPlanes(const Mat4& vp) {
    // Column-major Mat4: element (row, col) is vp.m[col * 4 + row].
    auto row = [&](int r, int c) { return vp.m[c * 4 + r]; };
    auto normPlane = [](float a, float b, float c, float d) -> FrustumPlane {
        const float len = std::sqrt(a * a + b * b + c * c);
        if (len <= 1e-6f) {
            return {0.0f, 0.0f, 0.0f, 1.0f};
        }
        const float inv = 1.0f / len;
        return {a * inv, b * inv, c * inv, d * inv};
    };

    return {
        normPlane(row(3, 0) + row(0, 0), row(3, 1) + row(0, 1), row(3, 2) + row(0, 2), row(3, 3) + row(0, 3)),  // Left
        normPlane(row(3, 0) - row(0, 0), row(3, 1) - row(0, 1), row(3, 2) - row(0, 2), row(3, 3) - row(0, 3)),  // Right
        normPlane(row(3, 0) + row(1, 0), row(3, 1) + row(1, 1), row(3, 2) + row(1, 2), row(3, 3) + row(1, 3)),  // Bottom
        normPlane(row(3, 0) - row(1, 0), row(3, 1) - row(1, 1), row(3, 2) - row(1, 2), row(3, 3) - row(1, 3)),  // Top
        normPlane(row(3, 0) + row(2, 0), row(3, 1) + row(2, 1), row(3, 2) + row(2, 2), row(3, 3) + row(2, 3)),  // Near
        normPlane(row(3, 0) - row(2, 0), row(3, 1) - row(2, 1), row(3, 2) - row(2, 2), row(3, 3) - row(2, 3)),  // Far
    };
}

bool aabbInFrustum(const Frustum6& frustum, const Aabb& box) {
    if (!box.valid()) {
        return true;
    }
    for (const auto& p : frustum) {
        const float px = (p.nx >= 0.0f) ? box.max.x : box.min.x;
        const float py = (p.ny >= 0.0f) ? box.max.y : box.min.y;
        const float pz = (p.nz >= 0.0f) ? box.max.z : box.min.z;
        if (p.nx * px + p.ny * py + p.nz * pz + p.d < 0.0f) {
            return false;
        }
    }
    return true;
}

struct GpuCockpit {
    GpuMesh interiorShell;
    GpuMesh steeringWheel;
    GpuMesh mirrorHousing;
    GpuMesh mirrorGlass;
    GpuMesh gaugeClusterBase;
    GpuMesh tachNeedle;
    GpuMesh speedNeedle;
    GpuMesh digitalQuad;
    GpuMesh sunstripQuad;
    GpuMesh leftGlove;
    GpuMesh rightGlove;
    GLuint materialAtlasTexture = 0;
    GLuint gaugeFaceTexture = 0;
    GLuint digitalTexture = 0;
    bool uploaded = false;
    bool lastUseMph = true;
    float lastRedlineRpm = 7000.0f;
    float lastMaxRpm = 8500.0f;
    DigitalClusterKey lastDigitalKey{};

    void destroy() {
        interiorShell.destroy();
        steeringWheel.destroy();
        mirrorHousing.destroy();
        mirrorGlass.destroy();
        gaugeClusterBase.destroy();
        tachNeedle.destroy();
        speedNeedle.destroy();
        digitalQuad.destroy();
        sunstripQuad.destroy();
        leftGlove.destroy();
        rightGlove.destroy();
        if (materialAtlasTexture) {
            glDeleteTextures(1, &materialAtlasTexture);
            materialAtlasTexture = 0;
        }
        if (gaugeFaceTexture) {
            glDeleteTextures(1, &gaugeFaceTexture);
            gaugeFaceTexture = 0;
        }
        if (digitalTexture) {
            glDeleteTextures(1, &digitalTexture);
            digitalTexture = 0;
        }
        uploaded = false;
        lastDigitalKey = DigitalClusterKey{};
    }
};

struct GpuGlbPrimitive {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLsizei indexCount = 0;
    int materialIndex = -1;
    bool uvTopIsZero = false;

    void destroy() {
        if (ebo) glDeleteBuffers(1, &ebo);
        if (vbo) glDeleteBuffers(1, &vbo);
        if (vao) glDeleteVertexArrays(1, &vao);
        vao = vbo = ebo = 0;
        indexCount = 0;
    }
};

struct GpuGlbMaterial {
    std::string name;
    Vec4 baseColorFactor{1.0f, 1.0f, 1.0f, 1.0f};
    float metallicFactor = 1.0f;
    float roughnessFactor = 1.0f;
    float normalScale = 1.0f;
    Vec3 emissiveFactor{0.0f, 0.0f, 0.0f};
    int baseColorImage = -1;
    int normalImage = -1;
    int ormImage = -1;
    int emissiveImage = -1;
    bool doubleSided = false;
    bool tintableRim = false;
};

struct GpuGlbCockpit {
    std::vector<GLuint> imageTextures;
    std::vector<GpuGlbMaterial> materials;
    std::vector<GpuGlbPrimitive> cockpitShell;
    std::vector<GpuGlbPrimitive> steeringWheel;
    std::vector<GpuGlbPrimitive> mirrorHousing;
    std::vector<GpuGlbPrimitive> mirrorGlass;
    std::vector<GpuGlbPrimitive> gaugeClusterBase;
    std::vector<GpuGlbPrimitive> digitalLcd;
    bool uploaded = false;

    void destroy() {
        for (auto& p : cockpitShell) p.destroy();
        for (auto& p : steeringWheel) p.destroy();
        for (auto& p : mirrorHousing) p.destroy();
        for (auto& p : mirrorGlass) p.destroy();
        for (auto& p : gaugeClusterBase) p.destroy();
        for (auto& p : digitalLcd) p.destroy();
        cockpitShell.clear();
        steeringWheel.clear();
        mirrorHousing.clear();
        mirrorGlass.clear();
        gaugeClusterBase.clear();
        digitalLcd.clear();
        for (GLuint tex : imageTextures) {
            if (tex) glDeleteTextures(1, &tex);
        }
        imageTextures.clear();
        materials.clear();
        uploaded = false;
    }
};

struct GpuCustomPart {
    std::vector<GpuGlbPrimitive> primitives;
    Vec3 spinAxis{0.0f, 0.0f, 1.0f};
    bool outerFaceIsPosX = true;

    void destroy() {
        for (auto& p : primitives) p.destroy();
        primitives.clear();
    }
};

struct GpuCustomParts {
    std::vector<GLuint> imageTextures;
    std::vector<GpuGlbMaterial> materials;
    std::unordered_map<std::string, GpuCustomPart> parts;
    bool uploaded = false;

    const GpuCustomPart* find(const char* key) const {
        if (!key) return nullptr;
        const auto it = parts.find(key);
        return (it != parts.end()) ? &it->second : nullptr;
    }

    void destroy() {
        for (auto& kv : parts) kv.second.destroy();
        parts.clear();
        for (GLuint tex : imageTextures) {
            if (tex) glDeleteTextures(1, &tex);
        }
        imageTextures.clear();
        materials.clear();
        uploaded = false;
    }
};

GLuint compileShader(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char logBuf[1024];
        glGetShaderInfoLog(sh, sizeof(logBuf), nullptr, logBuf);
        TURISMO_LOGE("Shader compile error: %s", logBuf);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}

GLuint linkProgram(const char* vsSrc, const char* fsSrc) {
    GLuint vs = compileShader(GL_VERTEX_SHADER, vsSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, fsSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char logBuf[1024];
        glGetProgramInfoLog(prog, sizeof(logBuf), nullptr, logBuf);
        TURISMO_LOGE("Program link error: %s", logBuf);
        glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

GpuMesh uploadSubMeshGpu(const SubMesh& sm) {
    GpuMesh gm{};
    gm.textureIndex = sm.textureIndex;
    gm.semiTransparent = sm.semiTransparent;
    gm.envMapped = sm.envMapped;
    if (sm.vertices.empty() || sm.indices.empty()) {
        return gm;
    }

    glGenVertexArrays(1, &gm.vao);
    glGenBuffers(1, &gm.vbo);
    glGenBuffers(1, &gm.ebo);

    glBindVertexArray(gm.vao);
    glBindBuffer(GL_ARRAY_BUFFER, gm.vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(sm.vertices.size() * sizeof(Vertex)),
                 sm.vertices.data(),
                 GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gm.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(sm.indices.size() * sizeof(uint32_t)),
                 sm.indices.data(),
                 GL_STATIC_DRAW);

    const GLsizei stride = static_cast<GLsizei>(sizeof(Vertex));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, normal)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<const void*>(offsetof(Vertex, color)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<const void*>(offsetof(Vertex, envWeight)));

    glBindVertexArray(0);
    gm.indexCount = static_cast<GLsizei>(sm.indices.size());
    return gm;
}

GpuGlbPrimitive uploadGlbPrimitiveGpu(const render_internal::GlbPrimitive& prim) {
    GpuGlbPrimitive gp{};
    gp.materialIndex = prim.materialIndex;
    gp.uvTopIsZero = prim.uvTopIsZero;
    if (prim.vertices.empty() || prim.indices.empty()) {
        return gp;
    }

    glGenVertexArrays(1, &gp.vao);
    glGenBuffers(1, &gp.vbo);
    glGenBuffers(1, &gp.ebo);

    glBindVertexArray(gp.vao);
    glBindBuffer(GL_ARRAY_BUFFER, gp.vbo);
    glBufferData(GL_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(prim.vertices.size() * sizeof(render_internal::GlbVertex)),
                 prim.vertices.data(),
                 GL_STATIC_DRAW);

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gp.ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                 static_cast<GLsizeiptr>(prim.indices.size() * sizeof(uint32_t)),
                 prim.indices.data(),
                 GL_STATIC_DRAW);

    const GLsizei stride = static_cast<GLsizei>(sizeof(render_internal::GlbVertex));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride,
                          reinterpret_cast<const void*>(offsetof(render_internal::GlbVertex, pos)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, stride,
                          reinterpret_cast<const void*>(offsetof(render_internal::GlbVertex, normal)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, stride,
                          reinterpret_cast<const void*>(offsetof(render_internal::GlbVertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride,
                          reinterpret_cast<const void*>(offsetof(render_internal::GlbVertex, color)));
    glDisableVertexAttribArray(4);
    glVertexAttrib1f(4, 0.5f);
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, stride,
                          reinterpret_cast<const void*>(offsetof(render_internal::GlbVertex, tangent)));

    glBindVertexArray(0);
    gp.indexCount = static_cast<GLsizei>(prim.indices.size());
    return gp;
}

GLuint uploadTextureGpu(const RgbaTexture& tex, bool repeatWrap, bool generateMips) {
    if (!tex.valid()) {
        return 0;
    }
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeatWrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, repeatWrap ? GL_REPEAT : GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    generateMips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tex.width, tex.height, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, tex.rgba.data());
    if (generateMips) {
        glGenerateMipmap(GL_TEXTURE_2D);
        const char* exts = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
        if (exts != nullptr && std::strstr(exts, "GL_EXT_texture_filter_anisotropic") != nullptr) {
            constexpr GLenum kMaxAnisoParam = 0x84FFu;  // GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT
            constexpr GLenum kAnisoParam = 0x84FEu;     // GL_TEXTURE_MAX_ANISOTROPY_EXT
            GLfloat maxAniso = 1.0f;
            glGetFloatv(kMaxAnisoParam, &maxAniso);
            if (maxAniso >= 2.0f) {
                glTexParameterf(GL_TEXTURE_2D, kAnisoParam, std::min(maxAniso, 8.0f));
            }
        }
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    return id;
}

void updateTextureGpu(GLuint id, const RgbaTexture& tex) {
    if (!id || !tex.valid()) {
        return;
    }
    glBindTexture(GL_TEXTURE_2D, id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tex.width, tex.height,
                    GL_RGBA, GL_UNSIGNED_BYTE, tex.rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

SubMesh buildSkyDomeSphere(float radiusM = 1.0f, int slices = 24, int stacks = 12) {
    SubMesh sm{};
    for (int i = 0; i <= stacks; ++i) {
        const float v = static_cast<float>(i) / static_cast<float>(stacks);
        const float phi = (v - 0.5f) * kPi;
        const float y = radiusM * std::sin(phi);
        const float r = radiusM * std::cos(phi);
        for (int j = 0; j <= slices; ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(slices);
            const float theta = u * 2.0f * kPi;
            const Vec3 p{r * std::cos(theta), y, r * std::sin(theta)};
            sm.vertices.push_back(Vertex{p, (-p).normalized(), {u, v}, {255, 255, 255, 255}, 0.0f});
        }
    }
    const int stride = slices + 1;
    for (int i = 0; i < stacks; ++i) {
        for (int j = 0; j < slices; ++j) {
            const uint32_t i00 = static_cast<uint32_t>(i * stride + j);
            const uint32_t i10 = i00 + 1;
            const uint32_t i01 = static_cast<uint32_t>((i + 1) * stride + j);
            const uint32_t i11 = i01 + 1;
            // Inward-facing winding (viewed from inside sphere)
            sm.indices.push_back(i00);
            sm.indices.push_back(i11);
            sm.indices.push_back(i10);
            sm.indices.push_back(i00);
            sm.indices.push_back(i01);
            sm.indices.push_back(i11);
        }
    }
    return sm;
}

SubMesh buildFlareUnitQuad() {
    SubMesh sm{};
    sm.vertices = {
        {{-0.5f, -0.5f, 0.0f}, {0, 0, 1}, {0.0f, 0.0f}, {255, 255, 255, 255}, 0.0f},
        {{ 0.5f, -0.5f, 0.0f}, {0, 0, 1}, {1.0f, 0.0f}, {255, 255, 255, 255}, 0.0f},
        {{ 0.5f,  0.5f, 0.0f}, {0, 0, 1}, {1.0f, 1.0f}, {255, 255, 255, 255}, 0.0f},
        {{-0.5f,  0.5f, 0.0f}, {0, 0, 1}, {0.0f, 1.0f}, {255, 255, 255, 255}, 0.0f},
    };
    sm.indices = {0, 1, 2, 0, 2, 3};
    return sm;
}

SubMesh buildDigitalLcdQuad(const CockpitConfig& cfg) {
    const auto glayout = render_internal::computeGaugeClusterLayout(cfg);
    const Quat gTilt = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, glayout.gaugeTiltRad);
    const Vec3 normal = gTilt.rotate({0.0f, 0.0f, 1.0f}).normalized();
    const float hw = glayout.digitalSizeMeters.x * 0.5f;
    const float hh = glayout.digitalSizeMeters.y * 0.5f;
    auto xf = [&](const Vec3& p) {
        return glayout.digitalCenterLocal + gTilt.rotate(p);
    };
    SubMesh sm{};
    sm.vertices = {
        {xf({-hw, -hh, 0.0f}), normal, {0.0f, 0.0f}, {255, 255, 255, 255}, 0.0f},
        {xf({ hw, -hh, 0.0f}), normal, {1.0f, 0.0f}, {255, 255, 255, 255}, 0.0f},
        {xf({ hw,  hh, 0.0f}), normal, {1.0f, 1.0f}, {255, 255, 255, 255}, 0.0f},
        {xf({-hw,  hh, 0.0f}), normal, {0.0f, 1.0f}, {255, 255, 255, 255}, 0.0f},
    };
    sm.indices = {0, 1, 2, 0, 2, 3};
    return sm;
}

SubMesh buildWindshieldSunstripQuad(const CockpitConfig& cfg) {
    const float cabinHalfW = std::max(0.78f, std::clamp(cfg.cabinBounds.size().x * 0.5f, 0.78f, 0.92f));
    const float roofHalfW = cabinHalfW - 0.10f;
    const float cowlZ = std::min(cfg.steeringWheelHubLocal.z - 0.24f, cfg.hoodBounds.max.z + 0.02f);
    const float cowlFrontZ = std::min(cowlZ - 0.06f, cfg.hoodBounds.max.z - 0.10f);
    const float dashTopY = std::min(cfg.driverEyeLocal.y - 0.23f, cfg.steeringWheelHubLocal.y + 0.055f);
    const float roofY = std::max(cfg.cabinBounds.max.y + 0.16f, cfg.driverEyeLocal.y + 0.30f);
    const float roofFrontZ = std::min(cfg.mirrorLocal.z - 0.06f, cfg.driverEyeLocal.z - 0.54f);

    const float tBot = 0.07f;  // Slim 7% top edge tint preserving panoramic windshield view
    const float topY = roofY - 0.014f;
    const float topZ = roofFrontZ + 0.01f;
    const float botY = topY + tBot * (dashTopY - topY);
    const float botZ = topZ + tBot * (cowlFrontZ + 0.04f - topZ);
    const float botHalfW = roofHalfW + tBot * ((cabinHalfW - 0.02f) - roofHalfW);

    const Vec3 n{0.0f, -0.35f, 0.94f};
    const ColorRgba8 topCol{10, 14, 20, 110};
    const ColorRgba8 botCol{10, 14, 20, 0};

    SubMesh sm{};
    sm.vertices = {
        {{-botHalfW, botY, botZ}, n, {0.0f, 0.0f}, botCol, 0.0f},
        {{ botHalfW, botY, botZ}, n, {1.0f, 0.0f}, botCol, 0.0f},
        {{ roofHalfW, topY, topZ}, n, {1.0f, 1.0f}, topCol, 0.0f},
        {{-roofHalfW, topY, topZ}, n, {0.0f, 1.0f}, topCol, 0.0f},
    };
    sm.indices = {0, 1, 2, 0, 2, 3};
    return sm;
}

SubMesh buildLaserBeamCylinder() {
    SubMesh sm{};
    // Unit cylinder along -Z from z=0 to z=-1, radius=0.0025m
    const int segs = 6;
    const float r = 0.0025f;
    for (int i = 0; i <= segs; ++i) {
        const float a = (static_cast<float>(i) / segs) * 2.0f * kPi;
        const float x = r * std::cos(a);
        const float y = r * std::sin(a);
        const Vec3 n{std::cos(a), std::sin(a), 0.0f};
        sm.vertices.push_back(Vertex{{x, y, 0.0f}, n, {0.0f, 0.0f}, {120, 235, 255, 220}, 0.0f});
        sm.vertices.push_back(Vertex{{x, y, -1.0f}, n, {1.0f, 1.0f}, {180, 250, 255, 160}, 0.0f});
    }
    for (int i = 0; i < segs; ++i) {
        const uint32_t b0 = static_cast<uint32_t>(i * 2);
        const uint32_t t0 = b0 + 1;
        const uint32_t b1 = b0 + 2;
        const uint32_t t1 = b0 + 3;
        sm.indices.push_back(b0);
        sm.indices.push_back(b1);
        sm.indices.push_back(t1);
        sm.indices.push_back(b0);
        sm.indices.push_back(t1);
        sm.indices.push_back(t0);
    }
    return sm;
}

const char* kWorldVs = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
layout(location = 4) in float aEnv;

uniform mat4 uMvp;
uniform mat4 uModel;

out vec3 vWorldPos;
out vec3 vNormal;
out vec2 vUv;
out vec4 vColor;

void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vNormal = mat3(uModel) * aNormal;
    vUv = aUv;
    vColor = aColor;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kWorldFs = R"(#version 320 es
precision highp float;

in vec3 vWorldPos;
in vec3 vNormal;
in vec2 vUv;
in vec4 vColor;

uniform sampler2D uTex;
uniform int uHasTex;
uniform int uSemiTransparent;
uniform vec3 uSunDir;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;
uniform vec3 uCamPos;

out vec4 fragColor;

void main() {
    vec4 texCol = (uHasTex == 1) ? texture(uTex, vUv) : vec4(1.0);
    if (uHasTex == 1 && uSemiTransparent == 0 && texCol.a < 0.15) {
        discard;
    }
    vec3 N = normalize(vNormal);
    float ndl = max(dot(N, uSunDir), 0.0);
    vec3 hemi = mix(uGroundColor * 0.85, uSkyColor * 0.95, 0.5 + 0.5 * N.y);
    vec3 lighting = hemi * 0.62 + vec3(1.0, 0.97, 0.92) * (0.60 * ndl);
    vec3 baseCol = texCol.rgb * clamp(vColor.rgb * 1.15, 0.0, 1.0) * lighting;

    float dist = length(uCamPos - vWorldPos);
    float fog = clamp((dist - 220.0) / 820.0, 0.0, 0.96);
    vec3 horizon = mix(uSkyColor, vec3(0.84, 0.90, 0.97), 0.65);
    vec3 finalRgb = mix(baseCol, horizon, fog);
    fragColor = vec4(finalRgb, texCol.a * vColor.a);
}
)";

const char* kCarVs = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
layout(location = 4) in float aEnv;

uniform mat4 uMvp;
uniform mat4 uModel;

out vec3 vWorldPos;
out vec3 vLocalPos;
out vec3 vLocalNormal;
out vec3 vNormal;
out vec2 vUv;
out vec4 vColor;
out float vEnvWeight;

void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    vLocalPos = aPos;
    vLocalNormal = aNormal;
    vNormal = mat3(uModel) * aNormal;
    vUv = aUv;
    vColor = aColor;
    vEnvWeight = aEnv;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kCarFs = R"(#version 320 es
precision highp float;

in vec3 vWorldPos;
in vec3 vLocalPos;
in vec3 vLocalNormal;
in vec3 vNormal;
in vec2 vUv;
in vec4 vColor;
in float vEnvWeight;

uniform sampler2D uTex;
uniform sampler2D uEnvTex;
uniform sampler2D uDecalTex;
uniform int uHasTex;
uniform float uReflectionIntensity;
uniform int uIsPlayerCockpit;
uniform float uCabinCutZ;
uniform float uHoodTopY;
uniform vec3 uCamPos;
uniform vec3 uSunDir;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;
uniform int uUseCustomPaint;
uniform vec3 uCustomPaintRgb;
uniform int uPaintFinish;
uniform int uHasDecal;
uniform int uDecalPlacement;
uniform float uDecalScale;
uniform vec3 uBodyMin;
uniform vec3 uBodyMax;

out vec4 fragColor;

void main() {
    if (uIsPlayerCockpit == 1 && vLocalPos.z > uCabinCutZ && vLocalPos.y > (uHoodTopY - 0.05)) {
        discard;
    }

    vec4 texCol = (uHasTex == 1) ? texture(uTex, vUv) : vec4(1.0);
    if (uHasTex == 1 && texCol.a < 0.10) {
        discard;
    }

    vec3 N = normalize(vNormal);
    vec3 LN = normalize(vLocalNormal);
    vec3 V = normalize(uCamPos - vWorldPos);
    vec3 R = reflect(-V, N);

    vec3 rawAlbedo = texCol.rgb * clamp(vColor.rgb * 1.15, 0.0, 1.0);
    float ndv = max(dot(N, V), 0.0);
    float paintMask = step(0.5, vEnvWeight);
    float lum = dot(rawAlbedo, vec3(0.299, 0.587, 0.114));

    vec3 albedo = rawAlbedo;
    float specPow = 36.0;
    float specBoost = 1.0;
    float reflBoost = 1.0;
    float metallicTint = 0.0;

    if (uUseCustomPaint == 1) {
        float bodyWeight = paintMask * smoothstep(0.08, 0.22, lum);
        float shade = mix(0.52, 1.16, clamp(lum * 1.32, 0.0, 1.0));
        vec3 paintCol = uCustomPaintRgb * shade;
        if (uPaintFinish == 4) {
            // Pearl finish: iridescent two-tone grazing shift
            vec3 pearlShift = clamp(vec3(uCustomPaintRgb.b * 0.65 + 0.35, uCustomPaintRgb.r * 0.45 + 0.35, uCustomPaintRgb.g * 0.65 + 0.35), 0.0, 1.0);
            paintCol = mix(paintCol, pearlShift * shade, pow(1.0 - ndv, 2.0) * 0.52);
        }
        albedo = mix(rawAlbedo, paintCol, bodyWeight);
    }

    if (uPaintFinish == 1) {
        specPow = 72.0; specBoost = 1.35; reflBoost = 1.25;
    } else if (uPaintFinish == 2) {
        specPow = 42.0; specBoost = 1.45; reflBoost = 1.15; metallicTint = 0.45;
    } else if (uPaintFinish == 3) {
        specPow = 10.0; specBoost = 0.22; reflBoost = 0.18;
    } else if (uPaintFinish == 4) {
        specPow = 64.0; specBoost = 1.40; reflBoost = 1.32; metallicTint = 0.20;
    }

    // Projected car decal (Hood, Doors, Roof, HoodAndDoors)
    if (uHasDecal == 1 && paintMask > 0.5 && texCol.a > 0.90) {
        float sc = max(uDecalScale, 0.25);
        vec3 bSize = max(uBodyMax - uBodyMin, vec3(1.0));
        vec3 bMid = 0.5 * (uBodyMin + uBodyMax);
        vec2 dUv = vec2(-1.0);
        bool onHood = (uDecalPlacement == 0 || uDecalPlacement == 3);
        bool onDoors = (uDecalPlacement == 1 || uDecalPlacement == 3);
        bool onRoof = (uDecalPlacement == 2);

        if (onHood && LN.y > 0.45 && vLocalPos.z < uCabinCutZ) {
            float hoodMidZ = 0.5 * (uBodyMin.z + uCabinCutZ);
            dUv.x = 0.5 + (vLocalPos.x - bMid.x) / (0.95 * sc);
            dUv.y = 0.5 - (vLocalPos.z - hoodMidZ) / (0.95 * sc);
        } else if (onDoors && abs(LN.x) > 0.52 && vLocalPos.y > (uBodyMin.y + 0.16) &&
                   vLocalPos.y < (uHoodTopY + 0.14) && abs(vLocalPos.z - bMid.z) < (bSize.z * 0.26)) {
            float sgnX = (LN.x >= 0.0) ? 1.0 : -1.0;
            dUv.x = 0.5 + sgnX * (vLocalPos.z - bMid.z) / (0.88 * sc);
            dUv.y = 0.5 + (vLocalPos.y - (uBodyMin.y + 0.46)) / (0.56 * sc);
        } else if (onRoof && LN.y > 0.62 && vLocalPos.y > (uHoodTopY + 0.16)) {
            float roofMidZ = bMid.z + 0.15;
            dUv.x = 0.5 + (vLocalPos.x - bMid.x) / (0.85 * sc);
            dUv.y = 0.5 - (vLocalPos.z - roofMidZ) / (0.85 * sc);
        }

        if (dUv.x >= 0.02 && dUv.x <= 0.98 && dUv.y >= 0.02 && dUv.y <= 0.98) {
            vec4 dSample = texture(uDecalTex, dUv);
            albedo = mix(albedo, dSample.rgb, dSample.a);
        }
    }

    float ndl = max(dot(N, uSunDir), 0.0);
    vec3 hemi = mix(uGroundColor * 0.80, uSkyColor * 0.95, 0.5 + 0.5 * N.y);
    vec3 baseCol = albedo * (hemi * 0.58 + vec3(1.0, 0.97, 0.92) * (0.65 * ndl));

    float uEnv = 0.5 + atan(R.x, -R.z) / 6.2831853;
    float vEnv = 0.5 + asin(clamp(R.y, -1.0, 1.0)) / 3.14159265;
    vec3 envSample = texture(uEnvTex, vec2(uEnv, vEnv)).rgb;

    float fresnel = mix(0.22, 0.82, pow(1.0 - ndv, 3.0));
    float reflAmt = clamp(max(vEnvWeight, 0.32) * uReflectionIntensity * fresnel * reflBoost, 0.0, 0.86);
    float spec = pow(max(dot(R, uSunDir), 0.0), specPow) * 0.45 * max(vEnvWeight, 0.25) * specBoost;
    vec3 specCol = mix(vec3(1.0, 0.96, 0.90), albedo, metallicTint * 0.65);

    vec3 finalRgb = mix(baseCol, envSample * mix(vec3(1.0), albedo, metallicTint * 0.5), reflAmt) + specCol * spec;
    fragColor = vec4(finalRgb, texCol.a * vColor.a);
}
)";

const char* kCockpitVs = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
layout(location = 4) in float aEnv;
layout(location = 5) in vec4 aTangent;

uniform mat4 uMvp;
uniform mat4 uModel;

out vec3 vWorldPos;
out vec3 vNormal;
out vec3 vTangent;
out float vTangentSign;
out vec2 vUv;
out vec4 vColor;
out float vEnvWeight;

void main() {
    vec4 wp = uModel * vec4(aPos, 1.0);
    vWorldPos = wp.xyz;
    mat3 normalMat = mat3(uModel);
    vNormal = normalMat * aNormal;
    vTangent = normalMat * aTangent.xyz;
    vTangentSign = aTangent.w;
    vUv = aUv;
    vColor = aColor;
    vEnvWeight = aEnv;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kCockpitFs = R"(#version 320 es
precision highp float;

in vec3 vWorldPos;
in vec3 vNormal;
in vec3 vTangent;
in float vTangentSign;
in vec2 vUv;
in vec4 vColor;
in float vEnvWeight;

uniform sampler2D uTex;
uniform sampler2D uEnvTex;
uniform int uHasTex;
uniform int uHasPbrMaps;
uniform sampler2D uAlbedoTex;
uniform sampler2D uNormalTex;
uniform sampler2D uOrmTex;
uniform sampler2D uEmissiveTex;
uniform int uHasAlbedoTex;
uniform int uHasNormalTex;
uniform int uHasOrmTex;
uniform int uHasEmissiveTex;
uniform vec4 uBaseColorFactor;
uniform float uMetallicFactor;
uniform float uRoughnessFactor;
uniform float uNormalScale;
uniform vec3 uEmissiveFactor;
uniform int uFlipV;
uniform vec3 uCamPos;
uniform vec3 uSunDir;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;
uniform float uEmissiveBoost;
uniform vec3 uHighlightColor;
uniform float uHighlightAmount;
uniform vec3 uTintColor;
uniform float uTintStrength;
uniform int uOverridePbr;
uniform float uOverrideMetal;
uniform float uOverrideRough;

out vec4 fragColor;

void main() {
    vec2 uv = vec2(vUv.x, (uFlipV == 1) ? (1.0 - vUv.y) : vUv.y);
    vec3 N = normalize(vNormal);
    vec3 V = normalize(uCamPos - vWorldPos);

    if (uHasPbrMaps == 1) {
        if (!gl_FrontFacing) {
            N = -N;
        }
        if (uHasNormalTex == 1) {
            float tLen = length(vTangent);
            if (tLen > 1e-4) {
                vec3 T = normalize(vTangent - N * dot(N, vTangent));
                vec3 B = cross(N, T) * ((vTangentSign >= 0.0) ? 1.0 : -1.0);
                vec3 nSample = texture(uNormalTex, uv).xyz * 2.0 - 1.0;
                nSample.xy *= uNormalScale;
                N = normalize(T * nSample.x + B * nSample.y + N * nSample.z);
            }
        }

        vec4 albedoSample = (uHasAlbedoTex == 1) ? texture(uAlbedoTex, uv) : vec4(1.0);
        albedoSample.rgb = pow(max(albedoSample.rgb, vec3(0.0)), vec3(2.2));
        vec4 baseColor = albedoSample * vColor * uBaseColorFactor;
        if (uTintStrength > 0.001) {
            vec3 linTint = pow(max(uTintColor, vec3(0.0)), vec3(2.2));
            baseColor.rgb = mix(baseColor.rgb, baseColor.rgb * linTint, clamp(uTintStrength, 0.0, 1.0));
        }
        if (baseColor.a < 0.04) {
            discard;
        }

        float ao = 1.0;
        float roughness = clamp(uRoughnessFactor, 0.045, 1.0);
        float metallic = clamp(uMetallicFactor, 0.0, 1.0);
        if (uHasOrmTex == 1) {
            vec3 orm = texture(uOrmTex, uv).rgb;
            ao = pow(clamp(orm.r, 0.06, 1.0), 1.35);
            roughness = clamp(orm.g * uRoughnessFactor, 0.045, 1.0);
            metallic = clamp(orm.b * uMetallicFactor, 0.0, 1.0);
        }
        if (uOverridePbr == 1) {
            metallic = clamp(uOverrideMetal, 0.0, 1.0);
            roughness = clamp(uOverrideRough, 0.045, 1.0);
        }

        vec3 L = normalize(uSunDir);
        vec3 H = normalize(V + L);
        vec3 R = reflect(-V, N);
        float NdotV = max(dot(N, V), 0.001);
        float NdotL = max(dot(N, L), 0.0);
        float NdotH = max(dot(N, H), 0.0);
        float VdotH = max(dot(V, H), 0.0);

        // Cook-Torrance GGX NDF + Smith Schlick-GGX + Schlick Fresnel
        float a = roughness * roughness;
        float a2 = a * a;
        float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
        float D = a2 / max(3.14159265 * denom * denom, 0.0001);

        float rPlus = roughness + 1.0;
        float k = (rPlus * rPlus) / 8.0;
        float gv = NdotV / (NdotV * (1.0 - k) + k);
        float gl = NdotL / (NdotL * (1.0 - k) + k);
        float G = gv * gl;

        vec3 F0 = mix(vec3(0.04), baseColor.rgb, metallic);
        vec3 F = F0 + (vec3(1.0) - F0) * pow(1.0 - VdotH, 5.0);
        vec3 spec = (D * G * F) / max(4.0 * NdotV * max(NdotL, 0.001), 0.001);
        vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);

        vec3 directLight = vec3(1.15, 1.11, 1.04) * NdotL;
        vec3 Lo = (kD * baseColor.rgb / 3.14159265 + spec) * directLight;

        // Ambient IBL + roughness-modulated equirectangular reflection + baked AO
        vec3 hemi = mix(max(uGroundColor, vec3(0.18)) * 0.65, max(uSkyColor, vec3(0.28)) * 0.85, 0.5 + 0.5 * N.y);
        float cabinBounce = 0.24 + 0.14 * max(-N.z, 0.0);
        vec3 diffuseIbl = kD * baseColor.rgb * (hemi * 0.65 + vec3(cabinBounce)) * ao;

        float uEnv = 0.5 + atan(R.x, -R.z) / 6.2831853;
        float vEnv = 0.5 + asin(clamp(R.y, -1.0, 1.0)) / 3.14159265;
        vec3 envSharp = pow(max(texture(uEnvTex, vec2(uEnv, vEnv)).rgb, vec3(0.0)), vec3(2.2));
        vec3 envDiff = hemi * 0.42;
        vec3 F_ibl = F0 + (max(vec3(1.0 - roughness), F0) - F0) * pow(1.0 - NdotV, 5.0);
        vec3 specIbl = mix(envSharp, envDiff, roughness * roughness) * F_ibl * (1.0 - roughness * 0.42) * ao;

        vec3 emissive = uEmissiveFactor * ((uHasEmissiveTex == 1) ? texture(uEmissiveTex, uv).rgb : vec3(1.0));
        emissive += baseColor.rgb * uEmissiveBoost;

        vec3 col = diffuseIbl * 0.55 + Lo + specIbl + emissive;
        col += uHighlightColor * clamp(uHighlightAmount, 0.0, 1.0) * pow(1.0 - NdotV, 3.5);
        fragColor = vec4(col, baseColor.a);
        return;
    }

    vec4 texCol = (uHasTex == 1) ? texture(uTex, uv) : vec4(1.0);
    vec3 L = normalize(uSunDir);
    vec3 R = reflect(-V, N);
    vec3 H = normalize(L + V);

    float ndl = max(dot(N, L), 0.0);
    float ndv = max(dot(N, V), 0.001);
    float ndh = max(dot(N, H), 0.0);
    float vdh = max(dot(V, H), 0.0);

    vec3 hemi = mix(max(uGroundColor, vec3(0.24)) * 0.95, max(uSkyColor, vec3(0.35)) * 1.10, 0.5 + 0.5 * N.y);
    float cabinBounce = 0.24 + 0.14 * max(-N.z, 0.0);
    vec3 diffuseLight = hemi * 0.72 + vec3(cabinBounce) + vec3(1.0, 0.97, 0.92) * (0.68 * ndl) + vec3(uEmissiveBoost);

    float specMask = clamp(vEnvWeight, 0.0, 1.0);
    float roughness = mix(0.84, 0.16, specMask);
    float a2 = roughness * roughness;
    float a4 = a2 * a2;
    float denom = ndh * ndh * (a4 - 1.0) + 1.0;
    float ggxD = a4 / max(3.14159265 * denom * denom, 0.001);
    float metallic = smoothstep(0.65, 0.95, specMask);
    vec3 F0 = mix(vec3(0.045), texCol.rgb * 0.88, metallic);
    vec3 F = F0 + (vec3(1.0) - F0) * pow(1.0 - vdh, 5.0);
    vec3 ggxSpec = (ggxD * F) / max(4.0 * ndv * max(ndl, 0.15), 0.12);
    ggxSpec = clamp(ggxSpec * (0.20 + 0.65 * specMask), 0.0, 1.4);

    float uEnv = 0.5 + atan(R.x, -R.z) / 6.2831853;
    float vEnv = 0.5 + asin(clamp(R.y, -1.0, 1.0)) / 3.14159265;
    vec3 envSample = texture(uEnvTex, vec2(uEnv, vEnv)).rgb;
    float envFresnel = mix(0.08, 0.68, pow(1.0 - ndv, 3.0));
    float reflAmt = clamp(specMask * envFresnel * 0.45, 0.0, 0.45);

    vec3 albedo = texCol.rgb * vColor.rgb;
    vec3 baseCol = albedo * diffuseLight * mix(1.0, 0.65, metallic * 0.5);
    vec3 col = mix(baseCol, envSample * mix(vec3(1.0), texCol.rgb, metallic), reflAmt) + ggxSpec * (0.35 + 0.65 * ndl);

    if (vColor.a < 0.98) {
        col += texCol.rgb * 1.05;
    }

    col = mix(col, uHighlightColor, clamp(uHighlightAmount, 0.0, 1.0));
    fragColor = vec4(col, texCol.a);
}
)";

const char* kSkyVs = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
layout(location = 4) in float aEnv;

uniform mat4 uMvp;
out vec3 vDir;
out vec2 vUv;
out vec4 vColor;

void main() {
    vDir = aPos;
    vUv = aUv;
    vColor = aColor;
    vec4 pos = uMvp * vec4(aPos, 1.0);
    gl_Position = vec4(pos.xy, pos.w * 0.999995, pos.w);
}
)";

const char* kSkyFs = R"(#version 320 es
precision highp float;

in vec3 vDir;
in vec2 vUv;
in vec4 vColor;

uniform sampler2D uTex;
uniform int uHasTex;
uniform int uUseVertexSky;
uniform vec3 uSkyColor;
uniform vec3 uGroundColor;
uniform vec3 uSunDir;

out vec4 fragColor;

void main() {
    if (uHasTex == 1) {
        vec4 tCol = texture(uTex, vUv) * vColor;
        if (tCol.a < 0.03) {
            discard;
        }
        fragColor = tCol;
        return;
    }
    if (uUseVertexSky == 1) {
        fragColor = vec4(vColor.rgb, 1.0);
        return;
    }
    vec3 d = normalize(vDir);
    float h = d.y;
    vec3 col;
    if (h >= 0.0) {
        float t = pow(1.0 - clamp(h, 0.0, 1.0), 2.5);
        vec3 horizon = mix(uSkyColor, vec3(0.84, 0.90, 0.97), 0.65);
        col = mix(uSkyColor, horizon, t);
    } else {
        float t = clamp(-h * 4.5, 0.0, 1.0);
        vec3 horizon = mix(uGroundColor, vec3(0.72, 0.76, 0.80), 0.45);
        col = mix(horizon, uGroundColor, t);
    }
    float sun = pow(max(dot(d, uSunDir), 0.0), 96.0);
    col += vec3(1.0, 0.94, 0.82) * sun;
    fragColor = vec4(col, 1.0);
}
)";

const char* kMirrorFs = R"(#version 320 es
precision highp float;

in vec3 vNormal;
in vec2 vUv;
in vec4 vColor;

uniform sampler2D uMirrorTex;
uniform int uFlipV;
out vec4 fragColor;

void main() {
    float vy = (uFlipV == 1) ? (1.0 - vUv.y) : vUv.y;
    // Flip U horizontally so rear-right objects appear on the right side of the mirror.
    vec2 mUv = vec2(1.0 - vUv.x, vy);
    vec3 refl = texture(uMirrorTex, mUv).rgb;
    float edgeX = smoothstep(0.0, 0.03, vUv.x) * smoothstep(1.0, 0.97, vUv.x);
    float edgeY = smoothstep(0.0, 0.06, vy) * smoothstep(1.0, 0.94, vy);
    vec3 glassCol = refl * vColor.rgb * mix(0.35, 1.0, edgeX * edgeY);
    fragColor = vec4(glassCol, 1.0);
}
)";

const char* kUiVs = R"(#version 320 es
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec3 aNormal;
layout(location = 2) in vec2 aUv;
layout(location = 3) in vec4 aColor;
layout(location = 4) in float aEnv;

uniform mat4 uMvp;
out vec2 vUv;
out vec4 vColor;

void main() {
    vUv = aUv;
    vColor = aColor;
    gl_Position = uMvp * vec4(aPos, 1.0);
}
)";

const char* kUiFs = R"(#version 320 es
precision highp float;

in vec2 vUv;
in vec4 vColor;

uniform sampler2D uTex;
uniform int uHasTex;
uniform vec4 uTint;
uniform vec2 uReticleUv;
uniform int uShowReticle;
uniform int uFlipV;

out vec4 fragColor;

void main() {
    vec2 uv = vec2(vUv.x, (uFlipV == 1) ? (1.0 - vUv.y) : vUv.y);
    vec4 texCol = (uHasTex == 1) ? texture(uTex, uv) : vec4(1.0);
    vec4 c = texCol * vColor * uTint;
    if (uShowReticle == 1) {
        vec2 d = (uv - uReticleUv) * vec2(1.5, 1.0);
        float dist = length(d);
        float innerDot = 1.0 - smoothstep(0.008, 0.013, dist);
        float outerRing = smoothstep(0.011, 0.014, dist) * (1.0 - smoothstep(0.017, 0.021, dist));
        c = mix(c, vec4(0.32, 0.92, 1.0, 0.96), innerDot);
        c = mix(c, vec4(1.0, 1.0, 1.0, 1.0), outerRing);
    }
    if (c.a < 0.02) {
        discard;
    }
    fragColor = c;
}
)";

const char* kVignetteVs = R"(#version 320 es
out vec2 vNdc;
void main() {
    vec2 pos = vec2((gl_VertexID == 1) ? 3.0 : -1.0,
                    (gl_VertexID == 2) ? 3.0 : -1.0);
    vNdc = pos;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";

const char* kVignetteFs = R"(#version 320 es
precision highp float;

in vec2 vNdc;
uniform float uIntensity;
out vec4 fragColor;

void main() {
    float r = length(vNdc);
    float innerR = mix(0.92, 0.38, clamp(uIntensity, 0.0, 1.0));
    float alpha = smoothstep(innerR, 1.32, r) * clamp(uIntensity, 0.0, 0.92);
    fragColor = vec4(0.0, 0.0, 0.0, alpha);
}
)";

Mat4 stripTranslation(const Mat4& view) {
    Mat4 out = view;
    out.m[12] = 0.0f;
    out.m[13] = 0.0f;
    out.m[14] = 0.0f;
    return out;
}

Vec3 extractCameraWorldPos(const Mat4& view, const Pose& eyePose) {
    if (eyePose.position.lengthSq() > 1e-8f || std::abs(eyePose.orientation.w - 1.0f) > 1e-6f) {
        return eyePose.position;
    }
    // Invert rigid view matrix translation: -R^T * t
    return {
        -(view.m[0] * view.m[12] + view.m[1] * view.m[13] + view.m[2] * view.m[14]),
        -(view.m[4] * view.m[12] + view.m[5] * view.m[13] + view.m[6] * view.m[14]),
        -(view.m[8] * view.m[12] + view.m[9] * view.m[13] + view.m[10] * view.m[14])
    };
}

}  // namespace

struct WorldProgram {
    GLuint id = 0;
    GLint uMvp = -1, uModel = -1, uTex = -1, uHasTex = -1, uSemiTransparent = -1;
    GLint uSunDir = -1, uSkyColor = -1, uGroundColor = -1, uCamPos = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uModel = glGetUniformLocation(id, "uModel");
        uTex = glGetUniformLocation(id, "uTex");
        uHasTex = glGetUniformLocation(id, "uHasTex");
        uSemiTransparent = glGetUniformLocation(id, "uSemiTransparent");
        uSunDir = glGetUniformLocation(id, "uSunDir");
        uSkyColor = glGetUniformLocation(id, "uSkyColor");
        uGroundColor = glGetUniformLocation(id, "uGroundColor");
        uCamPos = glGetUniformLocation(id, "uCamPos");
    }
};

struct CarProgram {
    GLuint id = 0;
    GLint uMvp = -1, uModel = -1, uTex = -1, uEnvTex = -1, uDecalTex = -1, uHasTex = -1;
    GLint uReflectionIntensity = -1, uIsPlayerCockpit = -1, uCabinCutZ = -1, uHoodTopY = -1;
    GLint uCamPos = -1, uSunDir = -1, uSkyColor = -1, uGroundColor = -1;
    GLint uUseCustomPaint = -1, uCustomPaintRgb = -1, uPaintFinish = -1;
    GLint uHasDecal = -1, uDecalPlacement = -1, uDecalScale = -1, uBodyMin = -1, uBodyMax = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uModel = glGetUniformLocation(id, "uModel");
        uTex = glGetUniformLocation(id, "uTex");
        uEnvTex = glGetUniformLocation(id, "uEnvTex");
        uDecalTex = glGetUniformLocation(id, "uDecalTex");
        uHasTex = glGetUniformLocation(id, "uHasTex");
        uReflectionIntensity = glGetUniformLocation(id, "uReflectionIntensity");
        uIsPlayerCockpit = glGetUniformLocation(id, "uIsPlayerCockpit");
        uCabinCutZ = glGetUniformLocation(id, "uCabinCutZ");
        uHoodTopY = glGetUniformLocation(id, "uHoodTopY");
        uCamPos = glGetUniformLocation(id, "uCamPos");
        uSunDir = glGetUniformLocation(id, "uSunDir");
        uSkyColor = glGetUniformLocation(id, "uSkyColor");
        uGroundColor = glGetUniformLocation(id, "uGroundColor");
        uUseCustomPaint = glGetUniformLocation(id, "uUseCustomPaint");
        uCustomPaintRgb = glGetUniformLocation(id, "uCustomPaintRgb");
        uPaintFinish = glGetUniformLocation(id, "uPaintFinish");
        uHasDecal = glGetUniformLocation(id, "uHasDecal");
        uDecalPlacement = glGetUniformLocation(id, "uDecalPlacement");
        uDecalScale = glGetUniformLocation(id, "uDecalScale");
        uBodyMin = glGetUniformLocation(id, "uBodyMin");
        uBodyMax = glGetUniformLocation(id, "uBodyMax");
    }
};

struct CockpitProgram {
    GLuint id = 0;
    GLint uMvp = -1, uModel = -1, uTex = -1, uEnvTex = -1, uHasTex = -1;
    GLint uHasPbrMaps = -1, uAlbedoTex = -1, uNormalTex = -1, uOrmTex = -1, uEmissiveTex = -1;
    GLint uHasAlbedoTex = -1, uHasNormalTex = -1, uHasOrmTex = -1, uHasEmissiveTex = -1;
    GLint uBaseColorFactor = -1, uMetallicFactor = -1, uRoughnessFactor = -1, uNormalScale = -1;
    GLint uEmissiveFactor = -1, uFlipV = -1;
    GLint uCamPos = -1, uSunDir = -1, uSkyColor = -1, uGroundColor = -1;
    GLint uEmissiveBoost = -1, uHighlightColor = -1, uHighlightAmount = -1;
    GLint uTintColor = -1, uTintStrength = -1, uOverridePbr = -1, uOverrideMetal = -1, uOverrideRough = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uModel = glGetUniformLocation(id, "uModel");
        uTex = glGetUniformLocation(id, "uTex");
        uEnvTex = glGetUniformLocation(id, "uEnvTex");
        uHasTex = glGetUniformLocation(id, "uHasTex");
        uHasPbrMaps = glGetUniformLocation(id, "uHasPbrMaps");
        uAlbedoTex = glGetUniformLocation(id, "uAlbedoTex");
        uNormalTex = glGetUniformLocation(id, "uNormalTex");
        uOrmTex = glGetUniformLocation(id, "uOrmTex");
        uEmissiveTex = glGetUniformLocation(id, "uEmissiveTex");
        uHasAlbedoTex = glGetUniformLocation(id, "uHasAlbedoTex");
        uHasNormalTex = glGetUniformLocation(id, "uHasNormalTex");
        uHasOrmTex = glGetUniformLocation(id, "uHasOrmTex");
        uHasEmissiveTex = glGetUniformLocation(id, "uHasEmissiveTex");
        uBaseColorFactor = glGetUniformLocation(id, "uBaseColorFactor");
        uMetallicFactor = glGetUniformLocation(id, "uMetallicFactor");
        uRoughnessFactor = glGetUniformLocation(id, "uRoughnessFactor");
        uNormalScale = glGetUniformLocation(id, "uNormalScale");
        uEmissiveFactor = glGetUniformLocation(id, "uEmissiveFactor");
        uFlipV = glGetUniformLocation(id, "uFlipV");
        uCamPos = glGetUniformLocation(id, "uCamPos");
        uSunDir = glGetUniformLocation(id, "uSunDir");
        uSkyColor = glGetUniformLocation(id, "uSkyColor");
        uGroundColor = glGetUniformLocation(id, "uGroundColor");
        uEmissiveBoost = glGetUniformLocation(id, "uEmissiveBoost");
        uHighlightColor = glGetUniformLocation(id, "uHighlightColor");
        uHighlightAmount = glGetUniformLocation(id, "uHighlightAmount");
        uTintColor = glGetUniformLocation(id, "uTintColor");
        uTintStrength = glGetUniformLocation(id, "uTintStrength");
        uOverridePbr = glGetUniformLocation(id, "uOverridePbr");
        uOverrideMetal = glGetUniformLocation(id, "uOverrideMetal");
        uOverrideRough = glGetUniformLocation(id, "uOverrideRough");
    }
};

struct SkyProgram {
    GLuint id = 0;
    GLint uMvp = -1, uTex = -1, uHasTex = -1, uUseVertexSky = -1, uSkyColor = -1, uGroundColor = -1, uSunDir = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uTex = glGetUniformLocation(id, "uTex");
        uHasTex = glGetUniformLocation(id, "uHasTex");
        uUseVertexSky = glGetUniformLocation(id, "uUseVertexSky");
        uSkyColor = glGetUniformLocation(id, "uSkyColor");
        uGroundColor = glGetUniformLocation(id, "uGroundColor");
        uSunDir = glGetUniformLocation(id, "uSunDir");
    }
};

struct MirrorProgram {
    GLuint id = 0;
    GLint uMvp = -1, uModel = -1, uMirrorTex = -1, uFlipV = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uModel = glGetUniformLocation(id, "uModel");
        uMirrorTex = glGetUniformLocation(id, "uMirrorTex");
        uFlipV = glGetUniformLocation(id, "uFlipV");
    }
};

struct UiProgram {
    GLuint id = 0;
    GLint uMvp = -1, uTex = -1, uHasTex = -1, uTint = -1, uReticleUv = -1, uShowReticle = -1, uFlipV = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uMvp = glGetUniformLocation(id, "uMvp");
        uTex = glGetUniformLocation(id, "uTex");
        uHasTex = glGetUniformLocation(id, "uHasTex");
        uTint = glGetUniformLocation(id, "uTint");
        uReticleUv = glGetUniformLocation(id, "uReticleUv");
        uShowReticle = glGetUniformLocation(id, "uShowReticle");
        uFlipV = glGetUniformLocation(id, "uFlipV");
    }
};

struct VignetteProgram {
    GLuint id = 0;
    GLint uIntensity = -1;
    void resolve(GLuint prog) {
        id = prog;
        if (!id) return;
        uIntensity = glGetUniformLocation(id, "uIntensity");
    }
};

struct VrRenderer::Impl {
    bool initialized = false;
    int mirrorWidth = 512;
    int mirrorHeight = 192;

    WorldProgram worldProg;
    CarProgram carProg;
    CockpitProgram cockpitProg;
    SkyProgram skyProg;
    MirrorProgram mirrorProg;
    UiProgram uiProg;
    VignetteProgram vignetteProg;

    GLuint mirrorFbo = 0;
    GLuint mirrorColorTex = 0;
    GLuint mirrorDepthRb = 0;

    GLuint emptyVao = 0;
    GpuMesh skySphere;
    GpuMesh flareQuad;
    GpuMesh laserBeam;
    GLuint defaultEnvTex = 0;

    GpuCourse course;
    std::unordered_map<const CarModel*, GpuCar> cars;
    GpuCockpit cockpit;
    std::vector<size_t> visibleBlocks;

    // Blender GLB PBR Cockpit & Custom Parts GPU assets
    bool hasGlbAsset = false;
    render_internal::GlbCockpitAsset glbAsset;
    GpuGlbCockpit glbGpu;
    bool hasCustomParts = false;
    render_internal::CustomPartsAsset customPartsAsset;
    GpuCustomParts customPartsGpu;

    // Car decals & glove customization caches
    RgbaTexture pendingCustomDecal;
    std::string loadedCustomDecalPath;
    GLuint customDecalTex = 0;
    int builtinDecalIndex = 0;
    int builtinDecalNumber = 77;
    int uploadedBuiltinDecalIdx = 0;
    int uploadedBuiltinDecalNum = -1;
    GLuint builtinDecalTex = 0;
    GloveStyle cachedGloveStyle = GloveStyle::ClassicRedBlack;

    // 3D Garage Showroom & VR Race HUD caches
    GpuMesh horizonGround;
    GpuMesh showroomFloor;
    GpuMesh showroomTurntable;
    GLuint showroomEnvTex = 0;
    GLuint countdownTex = 0;
    int cachedCountdownStage = -999;
    GLuint controlsHintTex = 0;
    bool sawCountdown = false;
    std::chrono::steady_clock::time_point goBannerEnd{};
    render_internal::MinimapBakeData minimapBase{};
    GLuint timingHudTex = 0;
    GLuint minimapHudTex = 0;
    GLuint dashHudTex = 0;
    std::chrono::steady_clock::time_point lastRaceHudUpload{};

    // Curved VR Menu UI GPU cache
    GpuMesh menuPanelMesh;
    float menuRadius = -1.0f;
    float menuWidth = -1.0f;
    float menuHeight = -1.0f;
    GLuint menuTextures[2] = {0, 0};
    int activeMenuTex = 0;
    uint64_t menuStateHash = 0;
    bool menuTextureValid = false;

    static void convertGlbMaterials(const std::vector<render_internal::GlbMaterial>& src,
                                    std::vector<GpuGlbMaterial>& dst) {
        dst.reserve(src.size());
        for (const auto& m : src) {
            GpuGlbMaterial gm{};
            gm.name = m.name;
            gm.baseColorFactor = m.baseColorFactor;
            gm.metallicFactor = m.metallicFactor;
            gm.roughnessFactor = m.roughnessFactor;
            gm.normalScale = m.normalScale;
            gm.emissiveFactor = m.emissiveFactor;
            gm.baseColorImage = m.baseColorImage;
            gm.normalImage = m.normalImage;
            gm.ormImage = m.ormImage;
            gm.emissiveImage = m.emissiveImage;
            gm.doubleSided = m.doubleSided;
            std::string lowerName = m.name;
            for (char& ch : lowerName) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }
            const bool isRimPart = (lowerName.find("spoke") != std::string::npos) ||
                                   (lowerName.find("lip") != std::string::npos) ||
                                   (lowerName.find("barrel") != std::string::npos);
            const bool isNonRim = (lowerName.find("rotor") != std::string::npos) ||
                                  (lowerName.find("brake") != std::string::npos) ||
                                  (lowerName.find("caliper") != std::string::npos) ||
                                  (lowerName.find("chrome") != std::string::npos);
            gm.tintableRim = isRimPart && !isNonRim;
            dst.push_back(std::move(gm));
        }
    }

    void uploadGlbCockpitToGpu() {
        glbGpu.destroy();
        if (!hasGlbAsset || !glbAsset.valid) {
            return;
        }
        glbGpu.imageTextures.reserve(glbAsset.images.size());
        for (const auto& img : glbAsset.images) {
            glbGpu.imageTextures.push_back(uploadTextureGpu(img, true, true));
        }
        convertGlbMaterials(glbAsset.materials, glbGpu.materials);
        auto uploadVec = [&](const std::vector<render_internal::GlbPrimitive>& src,
                             std::vector<GpuGlbPrimitive>& dst) {
            dst.reserve(src.size());
            for (const auto& p : src) {
                dst.push_back(uploadGlbPrimitiveGpu(p));
            }
        };
        uploadVec(glbAsset.cockpitShell, glbGpu.cockpitShell);
        uploadVec(glbAsset.steeringWheel, glbGpu.steeringWheel);
        uploadVec(glbAsset.mirrorHousing, glbGpu.mirrorHousing);
        uploadVec(glbAsset.mirrorGlass, glbGpu.mirrorGlass);
        uploadVec(glbAsset.gaugeClusterBase, glbGpu.gaugeClusterBase);
        uploadVec(glbAsset.digitalLcd, glbGpu.digitalLcd);
        glbGpu.uploaded = true;
    }

    void uploadCustomPartsToGpu() {
        customPartsGpu.destroy();
        if (!hasCustomParts || !customPartsAsset.valid) {
            return;
        }
        customPartsGpu.imageTextures.reserve(customPartsAsset.images.size());
        for (const auto& img : customPartsAsset.images) {
            customPartsGpu.imageTextures.push_back(uploadTextureGpu(img, true, true));
        }
        convertGlbMaterials(customPartsAsset.materials, customPartsGpu.materials);
        for (const auto& kv : customPartsAsset.parts) {
            GpuCustomPart gp{};
            gp.spinAxis = kv.second.spinAxis;
            gp.outerFaceIsPosX = kv.second.outerFaceIsPosX;
            gp.primitives.reserve(kv.second.primitives.size());
            for (const auto& prim : kv.second.primitives) {
                gp.primitives.push_back(uploadGlbPrimitiveGpu(prim));
            }
            customPartsGpu.parts.emplace(kv.first, std::move(gp));
        }
        customPartsGpu.uploaded = true;
    }

    void drawGlbPrimitives(const std::vector<GpuGlbPrimitive>& prims,
                           const std::vector<GpuGlbMaterial>& mats,
                           const std::vector<GLuint>& texList,
                           const Mat4& modelMat,
                           const Mat4& vp,
                           const Vec3& camPos,
                           const Vec3& sunDir,
                           const Vec3& skyCol,
                           const Vec3& groundCol,
                           GLuint envTex,
                           float emissiveBoost,
                           const Vec3& hiColor,
                           float hiAmt,
                           GLuint overrideTexIfUnmapped,
                           const Vec3& tintColor,
                           float tintStrength,
                           bool tintRimsOnly,
                           bool overridePbr,
                           float overrideMetal,
                           float overrideRough) {
        if (prims.empty()) return;
        const Mat4 mvp = vp * modelMat;
        glUseProgram(cockpitProg.id);
        glUniformMatrix4fv(cockpitProg.uMvp, 1, GL_FALSE, mvp.m.data());
        glUniformMatrix4fv(cockpitProg.uModel, 1, GL_FALSE, modelMat.m.data());
        glUniform3f(cockpitProg.uCamPos, camPos.x, camPos.y, camPos.z);
        glUniform3f(cockpitProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
        glUniform3f(cockpitProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
        glUniform3f(cockpitProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
        glUniform1f(cockpitProg.uEmissiveBoost, emissiveBoost);
        glUniform3f(cockpitProg.uHighlightColor, hiColor.x, hiColor.y, hiColor.z);
        glUniform1f(cockpitProg.uHighlightAmount, hiAmt);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, envTex);
        glUniform1i(cockpitProg.uEnvTex, 1);

        for (const auto& gp : prims) {
            if (!gp.vao || gp.indexCount == 0) continue;
            const GpuGlbMaterial* mat =
                (gp.materialIndex >= 0 && static_cast<size_t>(gp.materialIndex) < mats.size())
                    ? &mats[static_cast<size_t>(gp.materialIndex)]
                    : nullptr;
            auto resolveTex = [&](int idx) -> GLuint {
                if (idx >= 0 && static_cast<size_t>(idx) < texList.size()) {
                    return texList[static_cast<size_t>(idx)];
                }
                return 0;
            };
            const GLuint albedoId = mat ? resolveTex(mat->baseColorImage) : 0;
            const GLuint normalId = mat ? resolveTex(mat->normalImage) : 0;
            const GLuint ormId = mat ? resolveTex(mat->ormImage) : 0;
            const GLuint emisId = mat ? resolveTex(mat->emissiveImage) : 0;

            if (mat && mat->doubleSided) {
                glDisable(GL_CULL_FACE);
            }

            const bool applyTint = (!tintRimsOnly || (mat && mat->tintableRim));
            glUniform3f(cockpitProg.uTintColor, tintColor.x, tintColor.y, tintColor.z);
            glUniform1f(cockpitProg.uTintStrength, applyTint ? tintStrength : 0.0f);
            glUniform1i(cockpitProg.uOverridePbr, (overridePbr && applyTint) ? 1 : 0);
            glUniform1f(cockpitProg.uOverrideMetal, overrideMetal);
            glUniform1f(cockpitProg.uOverrideRough, overrideRough);

            if (overrideTexIfUnmapped != 0 && albedoId == 0) {
                glUniform1i(cockpitProg.uHasPbrMaps, 0);
                glUniform1i(cockpitProg.uFlipV, gp.uvTopIsZero ? 1 : 0);
                glUniform1i(cockpitProg.uHasTex, 1);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, overrideTexIfUnmapped);
                glUniform1i(cockpitProg.uTex, 0);
            } else {
                glUniform1i(cockpitProg.uHasPbrMaps, 1);
                glUniform1i(cockpitProg.uFlipV, 0);
                glUniform1i(cockpitProg.uHasTex, 0);
                glUniform4f(cockpitProg.uBaseColorFactor,
                            mat ? mat->baseColorFactor.x : 1.0f,
                            mat ? mat->baseColorFactor.y : 1.0f,
                            mat ? mat->baseColorFactor.z : 1.0f,
                            mat ? mat->baseColorFactor.w : 1.0f);
                glUniform1f(cockpitProg.uMetallicFactor, mat ? mat->metallicFactor : 0.0f);
                glUniform1f(cockpitProg.uRoughnessFactor, mat ? mat->roughnessFactor : 0.7f);
                glUniform1f(cockpitProg.uNormalScale, mat ? mat->normalScale : 1.0f);
                glUniform3f(cockpitProg.uEmissiveFactor,
                            mat ? mat->emissiveFactor.x : 0.0f,
                            mat ? mat->emissiveFactor.y : 0.0f,
                            mat ? mat->emissiveFactor.z : 0.0f);
                glUniform1i(cockpitProg.uHasAlbedoTex, albedoId != 0 ? 1 : 0);
                if (albedoId != 0) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, albedoId);
                    glUniform1i(cockpitProg.uAlbedoTex, 0);
                }
                glUniform1i(cockpitProg.uHasNormalTex, normalId != 0 ? 1 : 0);
                if (normalId != 0) {
                    glActiveTexture(GL_TEXTURE2);
                    glBindTexture(GL_TEXTURE_2D, normalId);
                    glUniform1i(cockpitProg.uNormalTex, 2);
                }
                glUniform1i(cockpitProg.uHasOrmTex, ormId != 0 ? 1 : 0);
                if (ormId != 0) {
                    glActiveTexture(GL_TEXTURE3);
                    glBindTexture(GL_TEXTURE_2D, ormId);
                    glUniform1i(cockpitProg.uOrmTex, 3);
                }
                glUniform1i(cockpitProg.uHasEmissiveTex, emisId != 0 ? 1 : 0);
                if (emisId != 0) {
                    glActiveTexture(GL_TEXTURE4);
                    glBindTexture(GL_TEXTURE_2D, emisId);
                    glUniform1i(cockpitProg.uEmissiveTex, 4);
                }
            }

            glBindVertexArray(gp.vao);
            glDrawElements(GL_TRIANGLES, gp.indexCount, GL_UNSIGNED_INT, nullptr);

            if (mat && mat->doubleSided) {
                glEnable(GL_CULL_FACE);
            }
        }
    }

    void ensureCourseUploaded(const CourseModel& c) {
        if (course.sourcePtr == &c &&
            course.courseId == c.summary.id &&
            course.blockCount == c.blocks.size() &&
            course.textureCount == c.textures.size()) {
            return;
        }
        uploadCourse(c);
    }

    bool uploadCourse(const CourseModel& c) {
        course.destroy();
        course.sourcePtr = &c;
        course.courseId = c.summary.id;
        course.blockCount = c.blocks.size();
        course.textureCount = c.textures.size();
        minimapBase = render_internal::bakeCourseMinimapBase(c);
        lastRaceHudUpload = {};

        course.textures.reserve(c.textures.size());
        for (const auto& tex : c.textures) {
            course.textures.push_back(uploadTextureGpu(tex, true, true));
        }

        course.blocks.reserve(c.blocks.size());
        for (const auto& blk : c.blocks) {
            GpuCourse::Block gb{};
            gb.bounds = blk.bounds;
            gb.meshes.reserve(blk.submeshes.size());
            for (const auto& sm : blk.submeshes) {
                gb.meshes.push_back(uploadSubMeshGpu(sm));
            }
            course.blocks.push_back(std::move(gb));
        }

        course.objects.reserve(c.objects.size());
        for (const auto& obj : c.objects) {
            course.objects.push_back(uploadSubMeshGpu(obj));
        }

        course.skyTextures.reserve(c.skybox.textures.size());
        for (const auto& tex : c.skybox.textures) {
            course.skyTextures.push_back(uploadTextureGpu(tex, true, false));
        }
        course.skyDomeMeshes.reserve(c.skybox.domeSubmeshes.size());
        for (const auto& sm : c.skybox.domeSubmeshes) {
            course.skyDomeMeshes.push_back(uploadSubMeshGpu(sm));
        }

        const auto envTex = render_internal::buildEnvironmentMapTexture(
            c.skybox.skyColor, c.skybox.groundColor);
        course.envTexture = uploadTextureGpu(envTex, true, false);
        return true;
    }

    const GpuCar& ensureCarUploaded(const CarModel& c) {
        auto it = cars.find(&c);
        size_t sig = 0;
        if (!c.bodyLods.empty() && !c.bodyLods[0].submeshes.empty()) {
            sig = c.bodyLods[0].submeshes[0].vertices.size();
        }
        if (it != cars.end() &&
            it->second.carId == c.carId &&
            it->second.colorIndex == c.colorIndex &&
            it->second.signatureVerts == sig) {
            return it->second;
        }
        uploadCar(c);
        return cars[&c];
    }

    bool uploadCar(const CarModel& c) {
        auto& gc = cars[&c];
        gc.destroy();
        gc.sourcePtr = &c;
        gc.carId = c.carId;
        gc.colorIndex = c.colorIndex;
        gc.signatureVerts = (!c.bodyLods.empty() && !c.bodyLods[0].submeshes.empty())
                                ? c.bodyLods[0].submeshes[0].vertices.size()
                                : 0;

        gc.textures.reserve(c.textures.size());
        for (const auto& tex : c.textures) {
            gc.textures.push_back(uploadTextureGpu(tex, true, true));
        }

        gc.bodyLods.resize(c.bodyLods.size());
        for (size_t i = 0; i < c.bodyLods.size(); ++i) {
            gc.bodyLods[i].reserve(c.bodyLods[i].submeshes.size());
            for (const auto& sm : c.bodyLods[i].submeshes) {
                gc.bodyLods[i].push_back(uploadSubMeshGpu(sm));
            }
        }

        gc.wheelLods.reserve(c.wheelLods.size());
        for (const auto& w : c.wheelLods) {
            gc.wheelLods.push_back(uploadSubMeshGpu(w));
        }
        gc.shadowMesh = uploadSubMeshGpu(c.shadowMesh);
        return true;
    }

    bool uploadCockpit(const CockpitMeshSet& cm, const CockpitConfig* cfg = nullptr) {
        cockpit.destroy();
        cockpit.interiorShell = uploadSubMeshGpu(cm.interiorShell);
        cockpit.steeringWheel = uploadSubMeshGpu(cm.steeringWheel);
        cockpit.mirrorHousing = uploadSubMeshGpu(cm.mirrorHousing);
        cockpit.mirrorGlass = uploadSubMeshGpu(cm.mirrorGlass);
        cockpit.gaugeClusterBase = uploadSubMeshGpu(cm.gaugeClusterBase);
        cockpit.tachNeedle = uploadSubMeshGpu(cm.tachNeedle);
        cockpit.speedNeedle = uploadSubMeshGpu(cm.speedNeedle);

        if (cfg != nullptr) {
            cockpit.digitalQuad = uploadSubMeshGpu(buildDigitalLcdQuad(*cfg));
            cockpit.sunstripQuad = uploadSubMeshGpu(buildWindshieldSunstripQuad(*cfg));
        }
        const auto atlasTex = render_internal::buildCockpitMaterialAtlasTexture();
        cockpit.materialAtlasTexture = uploadTextureGpu(atlasTex, false, true);

        const auto faceTex = render_internal::buildGaugeClusterFaceTexture(
            cockpit.lastRedlineRpm, cockpit.lastMaxRpm, cockpit.lastUseMph);
        cockpit.gaugeFaceTexture = uploadTextureGpu(faceTex, false, false);

        const auto digTex = render_internal::buildDigitalClusterTexture(CockpitTelemetry{});
        cockpit.digitalTexture = uploadTextureGpu(digTex, false, false);
        cockpit.uploaded = true;
        return true;
    }

    void renderWorldScene(const Mat4& proj,
                          const Mat4& view,
                          const Vec3& camPos,
                          const RenderFrameInput& frame,
                          bool isMirrorPass) {
        const Vec3 sunDir = Vec3{0.45f, 0.72f, -0.52f}.normalized();
        Vec3 skyCol{0.27f, 0.47f, 0.82f};
        Vec3 groundCol{0.16f, 0.18f, 0.16f};

        const bool isGarageCab = (frame.course == nullptr && frame.cockpitCfg != nullptr);
        const bool isStudioBay = (frame.showShowroomTurntable || isGarageCab) && (frame.course == nullptr);

        if (isStudioBay) {
            skyCol = {0.06f, 0.085f, 0.135f};
            groundCol = {0.025f, 0.032f, 0.048f};
        } else if (frame.course != nullptr) {
            ensureCourseUploaded(*frame.course);
            skyCol = {
                frame.course->skybox.skyColor.r / 255.0f,
                frame.course->skybox.skyColor.g / 255.0f,
                frame.course->skybox.skyColor.b / 255.0f
            };
            groundCol = {
                frame.course->skybox.groundColor.r / 255.0f,
                frame.course->skybox.groundColor.g / 255.0f,
                frame.course->skybox.groundColor.b / 255.0f
            };
        }

        // 1. Skybox backdrop & dome (infinite distance, depth-write disabled)
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glUseProgram(skyProg.id);
        const Mat4 skyMvp = proj * stripTranslation(view);
        glUniformMatrix4fv(skyProg.uMvp, 1, GL_FALSE, skyMvp.m.data());
        glUniform3f(skyProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
        glUniform3f(skyProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
        glUniform3f(skyProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
        glUniform1i(skyProg.uHasTex, 0);
        glUniform1i(skyProg.uUseVertexSky, 0);
        if (skySphere.vao && skySphere.indexCount > 0) {
            glBindVertexArray(skySphere.vao);
            glDrawElements(GL_TRIANGLES, skySphere.indexCount, GL_UNSIGNED_INT, nullptr);
        }
        if (frame.course != nullptr) {
            // Pass A: untextured Gouraud sky dome first (never clobbers clouds)
            for (const auto& sm : course.skyDomeMeshes) {
                if (!sm.vao || sm.indexCount == 0 || sm.textureIndex >= 0) continue;
                glUniform1i(skyProg.uHasTex, 0);
                glUniform1i(skyProg.uUseVertexSky, 1);
                glBindVertexArray(sm.vao);
                glDrawElements(GL_TRIANGLES, sm.indexCount, GL_UNSIGNED_INT, nullptr);
            }
            // Pass B: textured cloud & horizon strips with alpha blending + transparent discard
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            for (const auto& sm : course.skyDomeMeshes) {
                if (!sm.vao || sm.indexCount == 0 || sm.textureIndex < 0) continue;
                const bool hasTex = (static_cast<size_t>(sm.textureIndex) < course.skyTextures.size() &&
                                     course.skyTextures[sm.textureIndex] != 0);
                if (!hasTex) continue;
                glUniform1i(skyProg.uHasTex, 1);
                glUniform1i(skyProg.uUseVertexSky, 0);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, course.skyTextures[sm.textureIndex]);
                glUniform1i(skyProg.uTex, 0);
                glBindVertexArray(sm.vao);
                glDrawElements(GL_TRIANGLES, sm.indexCount, GL_UNSIGNED_INT, nullptr);
            }
            glDisable(GL_BLEND);
        }
        glDepthMask(GL_TRUE);
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(GL_CCW);

        // 2. Course blocks & trackside objects (6-plane frustum + long-range distance culling)
        const Mat4 vp = proj * view;
        if (frame.course != nullptr) {
            if (!horizonGround.vao) {
                horizonGround = uploadSubMeshGpu(render_internal::buildHorizonGroundMesh());
            }
            const Frustum6 frustum = extractFrustumPlanes(vp);
            const float maxCourseDistSq = isMirrorPass ? (240.0f * 240.0f) : (1150.0f * 1150.0f);
            visibleBlocks.clear();
            visibleBlocks.reserve(course.blocks.size());
            for (size_t i = 0; i < course.blocks.size(); ++i) {
                const auto& blk = course.blocks[i];
                if (blk.bounds.valid()) {
                    const Vec3 c = blk.bounds.center();
                    const float halfDiag = blk.bounds.size().length() * 0.5f;
                    const float distSq = (c - camPos).lengthSq();
                    if (distSq > (maxCourseDistSq + halfDiag * halfDiag)) {
                        continue;
                    }
                    if (!aabbInFrustum(frustum, blk.bounds)) {
                        continue;
                    }
                }
                visibleBlocks.push_back(i);
            }

            glUseProgram(worldProg.id);
            const Mat4 ident = Mat4::identity();
            glUniformMatrix4fv(worldProg.uMvp, 1, GL_FALSE, vp.m.data());
            glUniformMatrix4fv(worldProg.uModel, 1, GL_FALSE, ident.m.data());
            glUniform3f(worldProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
            glUniform3f(worldProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
            glUniform3f(worldProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
            glUniform3f(worldProg.uCamPos, camPos.x, camPos.y, camPos.z);

            // Distant horizon terrain floor centered below camera XZ so terrain never drops into void
            if (!isMirrorPass && horizonGround.vao && horizonGround.indexCount > 0) {
                const Mat4 hModel = render_internal::makeTranslateMatrix({camPos.x, 0.0f, camPos.z});
                const Mat4 hMvp = vp * hModel;
                glUniformMatrix4fv(worldProg.uMvp, 1, GL_FALSE, hMvp.m.data());
                glUniformMatrix4fv(worldProg.uModel, 1, GL_FALSE, hModel.m.data());
                glUniform1i(worldProg.uHasTex, 0);
                glUniform1i(worldProg.uSemiTransparent, 0);
                glBindVertexArray(horizonGround.vao);
                glDrawElements(GL_TRIANGLES, horizonGround.indexCount, GL_UNSIGNED_INT, nullptr);
                glUniformMatrix4fv(worldProg.uMvp, 1, GL_FALSE, vp.m.data());
                glUniformMatrix4fv(worldProg.uModel, 1, GL_FALSE, ident.m.data());
            }

            auto drawCourseMesh = [&](const GpuMesh& m, bool semiPass) {
                if (!m.vao || m.indexCount == 0 || m.semiTransparent != semiPass) return;
                const bool hasTex = (m.textureIndex >= 0 &&
                                     static_cast<size_t>(m.textureIndex) < course.textures.size() &&
                                     course.textures[m.textureIndex] != 0);
                glUniform1i(worldProg.uHasTex, hasTex ? 1 : 0);
                glUniform1i(worldProg.uSemiTransparent, semiPass ? 1 : 0);
                if (hasTex) {
                    glActiveTexture(GL_TEXTURE0);
                    glBindTexture(GL_TEXTURE_2D, course.textures[m.textureIndex]);
                    glUniform1i(worldProg.uTex, 0);
                }
                glBindVertexArray(m.vao);
                glDrawElements(GL_TRIANGLES, m.indexCount, GL_UNSIGNED_INT, nullptr);
            };

            for (size_t idx : visibleBlocks) {
                for (const auto& m : course.blocks[idx].meshes) drawCourseMesh(m, false);
            }
            for (const auto& obj : course.objects) drawCourseMesh(obj, false);

            // Semi-transparent course pass (same frustum + distance culled blocks)
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            for (size_t idx : visibleBlocks) {
                for (const auto& m : course.blocks[idx].meshes) drawCourseMesh(m, true);
            }
            for (const auto& obj : course.objects) drawCourseMesh(obj, true);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);

            // Additive light flares (main eye pass)
            if (!isMirrorPass && !frame.course->flares.empty() && flareQuad.vao) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE);
                glDepthMask(GL_FALSE);
                glUseProgram(uiProg.id);
                glUniform1i(uiProg.uHasTex, 0);
                glUniform1i(uiProg.uShowReticle, 0);
                glUniform1i(uiProg.uFlipV, 0);
                glBindVertexArray(flareQuad.vao);

                // Extract camera right/up vectors from view matrix rows
                const Vec3 camRight{view.m[0], view.m[4], view.m[8]};
                const Vec3 camUp{view.m[1], view.m[5], view.m[9]};

                for (const auto& fl : frame.course->flares) {
                    const Vec3 toCam = (camPos - fl.pos);
                    const float d2 = toCam.lengthSq();
                    if (d2 > 350.0f * 350.0f || d2 < 1.0f) continue;
                    const Vec3 toCamDir = toCam / std::sqrt(d2);
                    const float facing = toCamDir.dot(fl.dir.normalized());
                    if (facing <= 0.1f) continue;

                    const float s = std::clamp(fl.radiusMeters, 0.35f, 3.0f);
                    Mat4 bill = Mat4::identity();
                    bill.m[0] = camRight.x * s; bill.m[1] = camRight.y * s; bill.m[2] = camRight.z * s;
                    bill.m[4] = camUp.x * s;    bill.m[5] = camUp.y * s;    bill.m[6] = camUp.z * s;
                    bill.m[8] = toCamDir.x;     bill.m[9] = toCamDir.y;     bill.m[10] = toCamDir.z;
                    bill.m[12] = fl.pos.x;      bill.m[13] = fl.pos.y;      bill.m[14] = fl.pos.z;

                    const Mat4 mvp = vp * bill;
                    glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, mvp.m.data());
                    glUniform4f(uiProg.uTint,
                                fl.color.r / 255.0f, fl.color.g / 255.0f, fl.color.b / 255.0f,
                                0.45f * facing);
                    glDrawElements(GL_TRIANGLES, flareQuad.indexCount, GL_UNSIGNED_INT, nullptr);
                }
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
            }
        }

        // 3. Showroom Studio Floor & Turntable (Title / Showroom / CarSelect / Live In-Cab Garage)
        const GLuint envTex = isStudioBay
                                  ? ((showroomEnvTex != 0) ? showroomEnvTex : defaultEnvTex)
                                  : ((course.envTexture != 0) ? course.envTexture : defaultEnvTex);

        if ((frame.showShowroomTurntable && !isMirrorPass) || isGarageCab) {
            if (!showroomFloor.vao) {
                showroomFloor = uploadSubMeshGpu(render_internal::buildShowroomStudioFloorMesh());
            }
            if (frame.showShowroomTurntable && !showroomTurntable.vao) {
                showroomTurntable = uploadSubMeshGpu(render_internal::buildShowroomTurntableMesh());
            }

            auto drawShowroomMesh = [&](const GpuMesh& m, const Mat4& modelMat, float emissiveBoost) {
                if (!m.vao || m.indexCount == 0) return;
                const Mat4 mvp = vp * modelMat;
                glUseProgram(cockpitProg.id);
                glVertexAttrib4f(5, 1.0f, 0.0f, 0.0f, 1.0f);
                glUniformMatrix4fv(cockpitProg.uMvp, 1, GL_FALSE, mvp.m.data());
                glUniformMatrix4fv(cockpitProg.uModel, 1, GL_FALSE, modelMat.m.data());
                glUniform3f(cockpitProg.uCamPos, camPos.x, camPos.y, camPos.z);
                glUniform3f(cockpitProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
                glUniform3f(cockpitProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
                glUniform3f(cockpitProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
                glUniform1f(cockpitProg.uEmissiveBoost, emissiveBoost);
                glUniform3f(cockpitProg.uHighlightColor, 0.0f, 0.0f, 0.0f);
                glUniform1f(cockpitProg.uHighlightAmount, 0.0f);
                glUniform1i(cockpitProg.uHasPbrMaps, 0);
                glUniform1i(cockpitProg.uHasTex, 0);
                glUniform1i(cockpitProg.uFlipV, 0);
                glUniform3f(cockpitProg.uTintColor, 1.0f, 1.0f, 1.0f);
                glUniform1f(cockpitProg.uTintStrength, 0.0f);
                glUniform1i(cockpitProg.uOverridePbr, 0);
                glActiveTexture(GL_TEXTURE1);
                glBindTexture(GL_TEXTURE_2D, envTex);
                glUniform1i(cockpitProg.uEnvTex, 1);
                glBindVertexArray(m.vao);
                glDrawElements(GL_TRIANGLES, m.indexCount, GL_UNSIGNED_INT, nullptr);
            };

            const Mat4 floorMat = isGarageCab
                                      ? render_internal::makeTranslateMatrix(
                                            {frame.playerCarBodyPose.position.x, 0.0f, frame.playerCarBodyPose.position.z})
                                      : Mat4::identity();
            drawShowroomMesh(showroomFloor, floorMat, 0.02f);
            if (frame.showShowroomTurntable && !isMirrorPass) {
                const Vec3 ttCenter = !frame.cars.empty()
                                          ? Vec3{frame.cars[0].bodyPose.position.x, 0.0f, frame.cars[0].bodyPose.position.z}
                                          : Vec3{0.0f, 0.0f, -2.65f};
                const Mat4 turntableMat =
                    render_internal::makeTranslateMatrix(ttCenter) *
                    render_internal::makeRotateAxisAngleMatrix({0.0f, 1.0f, 0.0f}, frame.showroomTurntableYawRad);
                drawShowroomMesh(showroomTurntable, turntableMat, 0.08f);
            }
        }

        // 4. Cars (body + 4 spinning/steered wheels + under-car shadow)

        for (const auto& inst : frame.cars) {
            if (inst.model == nullptr) continue;
            if (isMirrorPass && inst.isPlayerCockpitCar) {
                continue;  // Skip player car inside rear-view mirror so interior doesn't block view
            }

            const GpuCar& gc = ensureCarUploaded(*inst.model);
            const Mat4 bodyModel = Mat4::fromPose(inst.bodyPose);
            const Mat4 bodyMvp = vp * bodyModel;

            // Select LOD based on distance
            const float dist = (inst.bodyPose.position - camPos).length();
            size_t lodIdx = 0;
            if (isMirrorPass && gc.bodyLods.size() > 1) {
                lodIdx = std::min<size_t>(2, gc.bodyLods.size() - 1);
            } else {
                for (size_t l = 1; l < inst.model->bodyLods.size() && l < gc.bodyLods.size(); ++l) {
                    if (dist >= inst.model->bodyLods[l].switchDistanceMeters &&
                        inst.model->bodyLods[l].switchDistanceMeters > 0.0f) {
                        lodIdx = l;
                    }
                }
            }

            glUseProgram(carProg.id);
            glUniformMatrix4fv(carProg.uMvp, 1, GL_FALSE, bodyMvp.m.data());
            glUniformMatrix4fv(carProg.uModel, 1, GL_FALSE, bodyModel.m.data());
            glUniform1f(carProg.uReflectionIntensity, inst.reflectionIntensity);
            glUniform1i(carProg.uIsPlayerCockpit, inst.isPlayerCockpitCar ? 1 : 0);

            float cutZ = -0.50f;
            float hoodTopY = 0.85f;
            if (frame.cockpitCfg != nullptr) {
                cutZ = frame.cockpitCfg->hoodBounds.max.z + 0.02f;
                hoodTopY = frame.cockpitCfg->hoodBounds.max.y;
            } else if (inst.model->hoodBounds.valid()) {
                cutZ = inst.model->hoodBounds.max.z + 0.02f;
                hoodTopY = inst.model->hoodBounds.max.y;
            }
            glUniform1f(carProg.uCabinCutZ, cutZ);
            glUniform1f(carProg.uHoodTopY, hoodTopY);
            const CarCustomization& carCust =
                (inst.isPlayerCockpitCar || frame.showShowroomTurntable)
                    ? ((inst.customization.useCustomPaint ||
                        inst.customization.paintFinish != PaintFinish::Stock ||
                        inst.customization.rimStyle != RimStyle::Stock ||
                        inst.customization.builtinDecalIndex > 0 ||
                        !inst.customization.decalPath.empty())
                           ? inst.customization
                           : frame.playerCarCustom)
                    : inst.customization;

            glUniform3f(carProg.uCamPos, camPos.x, camPos.y, camPos.z);
            glUniform3f(carProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
            glUniform3f(carProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
            glUniform3f(carProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
            glUniform1i(carProg.uUseCustomPaint, carCust.useCustomPaint ? 1 : 0);
            glUniform3f(carProg.uCustomPaintRgb, carCust.paintRgb.x, carCust.paintRgb.y, carCust.paintRgb.z);
            glUniform1i(carProg.uPaintFinish, static_cast<int>(carCust.paintFinish));

            GLuint activeDecalTex = 0;
            if (!isMirrorPass && (inst.isPlayerCockpitCar || frame.showShowroomTurntable)) {
                if (!carCust.decalPath.empty()) {
                    if (carCust.decalPath != loadedCustomDecalPath) {
                        RgbaTexture loaded;
                        if (render_internal::loadImageFileRgba(carCust.decalPath, loaded)) {
                            if (customDecalTex) glDeleteTextures(1, &customDecalTex);
                            customDecalTex = uploadTextureGpu(loaded, false, false);
                            loadedCustomDecalPath = carCust.decalPath;
                        }
                    }
                    activeDecalTex = customDecalTex;
                } else if (carCust.builtinDecalIndex > 0 || builtinDecalIndex > 0) {
                    const int useIdx = std::clamp(
                        (carCust.builtinDecalIndex > 0) ? carCust.builtinDecalIndex : builtinDecalIndex, 1, 10);
                    const int useNum = std::clamp(
                        (carCust.builtinDecalIndex > 0) ? carCust.customDecalNumber : builtinDecalNumber, 0, 99);
                    if (useIdx != uploadedBuiltinDecalIdx ||
                        (useIdx == 10 && useNum != uploadedBuiltinDecalNum) ||
                        builtinDecalTex == 0) {
                        if (builtinDecalTex) glDeleteTextures(1, &builtinDecalTex);
                        builtinDecalTex = uploadTextureGpu(
                            render_internal::buildBuiltinDecalTexture(useIdx, useNum), false, false);
                        uploadedBuiltinDecalIdx = useIdx;
                        uploadedBuiltinDecalNum = useNum;
                    }
                    activeDecalTex = builtinDecalTex;
                }
            }
            glUniform1i(carProg.uHasDecal, activeDecalTex != 0 ? 1 : 0);
            glUniform1i(carProg.uDecalPlacement, static_cast<int>(carCust.decalPlacement));
            glUniform1f(carProg.uDecalScale, carCust.decalScale);
            const Vec3 bMin = inst.model->bodyBounds.valid() ? inst.model->bodyBounds.min : Vec3{-0.9f, 0.0f, -2.1f};
            const Vec3 bMax = inst.model->bodyBounds.valid() ? inst.model->bodyBounds.max : Vec3{0.9f, 1.3f, 2.1f};
            glUniform3f(carProg.uBodyMin, bMin.x, bMin.y, bMin.z);
            glUniform3f(carProg.uBodyMax, bMax.x, bMax.y, bMax.z);
            if (activeDecalTex != 0) {
                glActiveTexture(GL_TEXTURE2);
                glBindTexture(GL_TEXTURE_2D, activeDecalTex);
                glUniform1i(carProg.uDecalTex, 2);
            }

            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, envTex);
            glUniform1i(carProg.uEnvTex, 1);

            if (lodIdx < gc.bodyLods.size()) {
                for (const auto& sm : gc.bodyLods[lodIdx]) {
                    if (!sm.vao || sm.indexCount == 0) continue;
                    const bool hasTex = (sm.textureIndex >= 0 &&
                                         static_cast<size_t>(sm.textureIndex) < gc.textures.size() &&
                                         gc.textures[sm.textureIndex] != 0);
                    glUniform1i(carProg.uHasTex, hasTex ? 1 : 0);
                    if (hasTex) {
                        glActiveTexture(GL_TEXTURE0);
                        glBindTexture(GL_TEXTURE_2D, gc.textures[sm.textureIndex]);
                        glUniform1i(carProg.uTex, 0);
                    }
                    glBindVertexArray(sm.vao);
                    glDrawElements(GL_TRIANGLES, sm.indexCount, GL_UNSIGNED_INT, nullptr);
                }
            }

            // 4 Wheels (stock tire/wheel + optional custom 3D GLB rims; skipped for wheel-free trophy/logo props)
            if (inst.renderWheels && !gc.wheelLods.empty()) {
                const size_t wLod = std::min<size_t>(
                    (dist > 45.0f && gc.wheelLods.size() > 1) ? 1 : 0, gc.wheelLods.size() - 1);
                const GpuMesh& wm = gc.wheelLods[wLod];
                if (wm.vao && wm.indexCount > 0) {
                    glUniform1i(carProg.uIsPlayerCockpit, 0);
                    glUniform1i(carProg.uUseCustomPaint, 0);
                    glUniform1i(carProg.uHasDecal, 0);
                    glUniform1f(carProg.uReflectionIntensity, inst.reflectionIntensity * 0.35f);
                    const bool hasTex = (wm.textureIndex >= 0 &&
                                         static_cast<size_t>(wm.textureIndex) < gc.textures.size() &&
                                         gc.textures[wm.textureIndex] != 0);
                    glUniform1i(carProg.uHasTex, hasTex ? 1 : 0);
                    if (hasTex) {
                        glActiveTexture(GL_TEXTURE0);
                        glBindTexture(GL_TEXTURE_2D, gc.textures[wm.textureIndex]);
                        glUniform1i(carProg.uTex, 0);
                    }
                    glBindVertexArray(wm.vao);
                    for (int w = 0; w < 4; ++w) {
                        const Mat4 wModel = Mat4::fromPose(inst.wheelPoses[w]);
                        const Mat4 wMvp = vp * wModel;
                        glUniformMatrix4fv(carProg.uMvp, 1, GL_FALSE, wMvp.m.data());
                        glUniformMatrix4fv(carProg.uModel, 1, GL_FALSE, wModel.m.data());
                        glDrawElements(GL_TRIANGLES, wm.indexCount, GL_UNSIGNED_INT, nullptr);
                    }
                }
            }

            // Custom 3D Wheel Rims from custom_parts.glb
            if (inst.renderWheels && !isMirrorPass && !inst.isPlayerCockpitCar &&
                carCust.rimStyle != RimStyle::Stock && customPartsGpu.uploaded) {
                const char* rimKey = nullptr;
                switch (carCust.rimStyle) {
                    case RimStyle::Te37_6Spoke:    rimKey = "rim_te37_6spoke"; break;
                    case RimStyle::Star_5Spoke:    rimKey = "rim_star_5spoke"; break;
                    case RimStyle::BbsMesh:        rimKey = "rim_bbs_mesh"; break;
                    case RimStyle::Watanabe_8Spoke:rimKey = "rim_watanabe_8spoke"; break;
                    case RimStyle::AeroTurbine:    rimKey = "rim_aero_turbine"; break;
                    case RimStyle::Track_10Spoke:  rimKey = "rim_track_10spoke"; break;
                    case RimStyle::Stock:
                    default: break;
                }
                const GpuCustomPart* rimPart = customPartsGpu.find(rimKey);
                if (rimPart && !rimPart->primitives.empty()) {
                    Vec3 rimRgb{0.84f, 0.86f, 0.90f};
                    float rimMetal = 0.88f, rimRough = 0.24f;
                    switch (carCust.rimFinish) {
                        case RimFinish::Bronze:     rimRgb = {0.64f, 0.45f, 0.25f}; rimMetal = 0.85f; rimRough = 0.30f; break;
                        case RimFinish::Gold:       rimRgb = {0.88f, 0.72f, 0.24f}; rimMetal = 0.90f; rimRough = 0.22f; break;
                        case RimFinish::Gunmetal:   rimRgb = {0.28f, 0.31f, 0.35f}; rimMetal = 0.82f; rimRough = 0.28f; break;
                        case RimFinish::GlossBlack: rimRgb = {0.08f, 0.085f, 0.095f}; rimMetal = 0.15f; rimRough = 0.14f; break;
                        case RimFinish::White:      rimRgb = {0.94f, 0.95f, 0.97f}; rimMetal = 0.10f; rimRough = 0.20f; break;
                        case RimFinish::RacingRed:  rimRgb = {0.86f, 0.14f, 0.14f}; rimMetal = 0.35f; rimRough = 0.22f; break;
                        case RimFinish::Silver:
                        default: break;
                    }
                    for (int w = 0; w < 4; ++w) {
                        const float tireR = std::max(0.20f, inst.model->wheelRadii[static_cast<size_t>(w)]);
                        const float halfW = std::max(0.06f, inst.model->wheelWidths[static_cast<size_t>(w)] * 0.52f);
                        const float rimR = tireR * 0.675f;
                        const bool isLeftWheel = (inst.model->wheelOffsets[static_cast<size_t>(w)].x < 0.0f);
                        const bool flipSide = (isLeftWheel == rimPart->outerFaceIsPosX);
                        Mat4 rimScale = Mat4::identity();
                        rimScale.m[0] = halfW / 0.40f;
                        rimScale.m[5] = rimR;
                        rimScale.m[10] = rimR;
                        const Mat4 sideRot = flipSide
                                                 ? render_internal::makeRotateAxisAngleMatrix({0.0f, 1.0f, 0.0f}, kPi)
                                                 : Mat4::identity();
                        const Mat4 rimModel = Mat4::fromPose(inst.wheelPoses[w]) * sideRot * rimScale;
                        drawGlbPrimitives(rimPart->primitives, customPartsGpu.materials, customPartsGpu.imageTextures,
                                          rimModel, vp, camPos, sunDir, skyCol, groundCol, envTex,
                                          0.01f, {}, 0.0f, 0, rimRgb, 1.0f, true, true, rimMetal, rimRough);
                    }
                }
            }

            // Under-car shadow (locked +0.008m above grounded car bottom plane to prevent z-fighting)
            if (!isMirrorPass && !inst.isPlayerCockpitCar && gc.shadowMesh.vao && gc.shadowMesh.indexCount > 0) {
                const float meshShadowY = inst.model->bodyBounds.valid()
                                              ? (inst.model->bodyBounds.min.y + 0.015f)
                                              : 0.015f;
                const float deltaY = 0.008f - meshShadowY;
                const Mat4 shadowModel = bodyModel * render_internal::makeTranslateMatrix({0.0f, deltaY, 0.0f});
                const Mat4 shadowMvp = vp * shadowModel;
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glDepthMask(GL_FALSE);
                glUseProgram(uiProg.id);
                glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, shadowMvp.m.data());
                glUniform1i(uiProg.uHasTex, 0);
                glUniform1i(uiProg.uShowReticle, 0);
                glUniform1i(uiProg.uFlipV, 0);
                glUniform4f(uiProg.uTint, 0.04f, 0.04f, 0.05f, 0.55f);
                glBindVertexArray(gc.shadowMesh.vao);
                glDrawElements(GL_TRIANGLES, gc.shadowMesh.indexCount, GL_UNSIGNED_INT, nullptr);
                glDepthMask(GL_TRUE);
                glDisable(GL_BLEND);
            }
        }
    }

    void renderCockpit(const Mat4& proj,
                       const Mat4& view,
                       const Vec3& camPos,
                       const RenderFrameInput& frame) {
        if (frame.cockpitCfg == nullptr) {
            return;
        }
        const CockpitConfig& cfg = *frame.cockpitCfg;
        if (!cockpit.uploaded) {
            const CockpitMeshSet generated = buildCockpitMeshes(cfg);
            uploadCockpit(generated, &cfg);
        } else {
            if (!cockpit.digitalQuad.vao) {
                cockpit.digitalQuad = uploadSubMeshGpu(buildDigitalLcdQuad(cfg));
            }
            if (!cockpit.sunstripQuad.vao) {
                cockpit.sunstripQuad = uploadSubMeshGpu(buildWindshieldSunstripQuad(cfg));
            }
        }
        if (!cockpit.leftGlove.vao || !cockpit.rightGlove.vao ||
            frame.cockpitCustom.gloveStyle != cachedGloveStyle) {
            cockpit.leftGlove.destroy();
            cockpit.rightGlove.destroy();
            cachedGloveStyle = frame.cockpitCustom.gloveStyle;
            cockpit.leftGlove = uploadSubMeshGpu(render_internal::buildDriverGloveMesh(-1.0f, cachedGloveStyle));
            cockpit.rightGlove = uploadSubMeshGpu(render_internal::buildDriverGloveMesh(1.0f, cachedGloveStyle));
        }

        const CockpitTelemetry tele = (frame.cockpitTelemetry != nullptr)
                                          ? *frame.cockpitTelemetry
                                          : CockpitTelemetry{};

        // Refresh static gauge face if redline/maxRpm/units changed
        if (cockpit.lastUseMph != tele.useMph ||
            std::abs(cockpit.lastRedlineRpm - tele.redlineRpm) > 50.0f ||
            std::abs(cockpit.lastMaxRpm - tele.maxRpm) > 50.0f) {
            cockpit.lastUseMph = tele.useMph;
            cockpit.lastRedlineRpm = tele.redlineRpm;
            cockpit.lastMaxRpm = tele.maxRpm;
            const auto faceTex = render_internal::buildGaugeClusterFaceTexture(
                tele.redlineRpm, tele.maxRpm, tele.useMph);
            updateTextureGpu(cockpit.gaugeFaceTexture, faceTex);
        }

        // Update live digital cluster LCD texture ONLY when displayed telemetry changes
        const DigitalClusterKey digKey = makeDigitalKey(tele);
        if (!(digKey == cockpit.lastDigitalKey)) {
            cockpit.lastDigitalKey = digKey;
            const auto digTex = render_internal::buildDigitalClusterTexture(tele);
            updateTextureGpu(cockpit.digitalTexture, digTex);
        }

        const Mat4 carModel = Mat4::fromPose(frame.playerCarBodyPose);
        const Mat4 vp = proj * view;
        const Vec3 sunDir = Vec3{0.45f, 0.72f, -0.52f}.normalized();
        Vec3 skyCol{0.27f, 0.47f, 0.82f};
        Vec3 groundCol{0.16f, 0.18f, 0.16f};
        if (frame.course != nullptr) {
            skyCol = {
                frame.course->skybox.skyColor.r / 255.0f,
                frame.course->skybox.skyColor.g / 255.0f,
                frame.course->skybox.skyColor.b / 255.0f
            };
            groundCol = {
                frame.course->skybox.groundColor.r / 255.0f,
                frame.course->skybox.groundColor.g / 255.0f,
                frame.course->skybox.groundColor.b / 255.0f
            };
        } else {
            skyCol = {0.06f, 0.085f, 0.135f};
            groundCol = {0.025f, 0.032f, 0.048f};
        }
        const GLuint envTex = (frame.course == nullptr)
                                  ? ((showroomEnvTex != 0) ? showroomEnvTex : defaultEnvTex)
                                  : ((course.envTexture != 0) ? course.envTexture : defaultEnvTex);

        auto drawCockpitMesh = [&](const GpuMesh& m,
                                   const Mat4& localTransform,
                                   GLuint texId,
                                   float emissive,
                                   Vec3 hiColor,
                                   float hiAmt,
                                   int flipV) {
            if (!m.vao || m.indexCount == 0) return;
            const Mat4 model = carModel * localTransform;
            const Mat4 mvp = vp * model;
            glUseProgram(cockpitProg.id);
            glVertexAttrib4f(5, 1.0f, 0.0f, 0.0f, 1.0f);
            glUniformMatrix4fv(cockpitProg.uMvp, 1, GL_FALSE, mvp.m.data());
            glUniformMatrix4fv(cockpitProg.uModel, 1, GL_FALSE, model.m.data());
            glUniform3f(cockpitProg.uCamPos, camPos.x, camPos.y, camPos.z);
            glUniform3f(cockpitProg.uSunDir, sunDir.x, sunDir.y, sunDir.z);
            glUniform3f(cockpitProg.uSkyColor, skyCol.x, skyCol.y, skyCol.z);
            glUniform3f(cockpitProg.uGroundColor, groundCol.x, groundCol.y, groundCol.z);
            glUniform1f(cockpitProg.uEmissiveBoost, emissive);
            glUniform3f(cockpitProg.uHighlightColor, hiColor.x, hiColor.y, hiColor.z);
            glUniform1f(cockpitProg.uHighlightAmount, hiAmt);
            glUniform1i(cockpitProg.uHasPbrMaps, 0);
            glUniform1i(cockpitProg.uFlipV, flipV);
            glUniform3f(cockpitProg.uTintColor, 1.0f, 1.0f, 1.0f);
            glUniform1f(cockpitProg.uTintStrength, 0.0f);
            glUniform1i(cockpitProg.uOverridePbr, 0);
            glUniform1i(cockpitProg.uHasTex, texId != 0 ? 1 : 0);
            if (texId != 0) {
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texId);
                glUniform1i(cockpitProg.uTex, 0);
            }
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, envTex);
            glUniform1i(cockpitProg.uEnvTex, 1);
            glBindVertexArray(m.vao);
            glDrawElements(GL_TRIANGLES, m.indexCount, GL_UNSIGNED_INT, nullptr);
        };

        auto drawGlbPrimList = [&](const std::vector<GpuGlbPrimitive>& prims,
                                   const Mat4& localTransform,
                                   float emissive,
                                   Vec3 hiColor,
                                   float hiAmt,
                                   GLuint overrideTexIfUnmapped,
                                   Vec3 tintCol = {1.0f, 1.0f, 1.0f},
                                   float tintAmt = 0.0f) {
            drawGlbPrimitives(prims, glbGpu.materials, glbGpu.imageTextures,
                              carModel * localTransform, vp, camPos, sunDir, skyCol, groundCol,
                              envTex, emissive, hiColor, hiAmt, overrideTexIfUnmapped,
                              tintCol, tintAmt, false, false, 0.0f, 0.7f);
        };

        auto drawCustomCockpitPart = [&](const char* partKey,
                                         const Mat4& localTransform,
                                         float emissive,
                                         Vec3 hiColor,
                                         float hiAmt) {
            if (!customPartsGpu.uploaded || !partKey) return;
            const GpuCustomPart* part = customPartsGpu.find(partKey);
            if (!part || part->primitives.empty()) return;
            drawGlbPrimitives(part->primitives, customPartsGpu.materials, customPartsGpu.imageTextures,
                              carModel * localTransform, vp, camPos, sunDir, skyCol, groundCol,
                              envTex, emissive, hiColor, hiAmt, 0,
                              {1.0f, 1.0f, 1.0f}, 0.0f, false, false, 0.0f, 0.7f);
        };

        auto makePivotRot = [](const Vec3& pivot, const Vec3& axis, float rad) {
            return render_internal::makeTranslateMatrix(pivot) *
                   render_internal::makeRotateAxisAngleMatrix(axis, rad) *
                   render_internal::makeTranslateMatrix(-pivot);
        };

        const auto glayout = render_internal::computeGaugeClusterLayout(cfg);
        const Quat gTiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, glayout.gaugeTiltRad);
        const Vec3 gaugeAxis = gTiltQ.rotate({0.0f, 0.0f, 1.0f}).normalized();
        const float tachAng = computeTachNeedleAngleRad(tele.rpm, tele.maxRpm);
        const float spdVal = tele.useMph ? tele.speedMph : tele.speedKmh;
        const float spdAng = computeSpeedNeedleAngleRad(spdVal, 280.0f);
        const Vec3 hiCol = Vec3{1.0f, 0.82f, 0.30f};
        const float hiAmt = (!tele.wheelGrabbed && tele.wheelHighlighted) ? 0.16f : 0.0f;

        auto drawDriverGloves = [&](const Vec3& hubPos, float wheelTiltRad, float rimRadius) {
            const Quat tiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, wheelTiltRad);
            auto drawOneGlove = [&](const GpuMesh& gMesh,
                                    bool visible,
                                    bool grabbed,
                                    const Vec3& handLocal,
                                    float grabRelAng) {
                if (!gMesh.vao || gMesh.indexCount == 0) return;
                if (grabbed) {
                    const float ang = tele.steeringWheelAngleRad + grabRelAng;
                    const Vec3 rimPos = hubPos + tiltQ.rotate({
                        rimRadius * std::sin(ang),
                        rimRadius * std::cos(ang),
                        0.012f
                    });
                    const Quat wristQ = tiltQ * Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, -ang * 0.38f);
                    drawCockpitMesh(gMesh, Mat4::fromPose(Pose{wristQ, rimPos}),
                                    cockpit.materialAtlasTexture, 0.02f, {}, 0.0f, 0);
                } else if (visible && (handLocal - hubPos).length() < 0.58f) {
                    drawCockpitMesh(gMesh, Mat4::fromPose(Pose{tiltQ, handLocal}),
                                    cockpit.materialAtlasTexture, 0.02f, {}, 0.0f, 0);
                }
            };
            drawOneGlove(cockpit.leftGlove, tele.leftHandVisible, tele.leftHandGrabbed,
                         tele.leftHandCarLocal, tele.leftGrabRelAngle);
            drawOneGlove(cockpit.rightGlove, tele.rightHandVisible, tele.rightHandGrabbed,
                         tele.rightHandCarLocal, tele.rightGrabRelAngle);
        };

        auto drawShiftLeds = [&](const Vec3& stripCenter, const Quat& stripTiltQ) {
            if (!flareQuad.vao || flareQuad.indexCount == 0) return;
            const float safeRedline = std::max(tele.redlineRpm, 3000.0f);
            const float rpmFrac = tele.rpm / safeRedline;
            glUseProgram(uiProg.id);
            glUniform1i(uiProg.uHasTex, 0);
            glUniform1i(uiProg.uShowReticle, 0);
            glUniform1i(uiProg.uFlipV, 0);
            glBindVertexArray(flareQuad.vao);

            const Mat4 tiltRot = Mat4::fromPose(Pose{stripTiltQ, {}});
            for (int led = 0; led < 7; ++led) {
                const float thresh = 0.70f + static_cast<float>(led) * (0.28f / 6.0f);
                const bool lit = (rpmFrac >= thresh);
                const float lx = (static_cast<float>(led) - 3.0f) * 0.015f;
                const Vec3 ledPos = stripCenter + Vec3{lx, 0.0f, 0.0f};
                Mat4 ledLocal = render_internal::makeTranslateMatrix(ledPos) * tiltRot;
                ledLocal.m[0] *= 0.009f; ledLocal.m[1] *= 0.009f; ledLocal.m[2] *= 0.009f;
                ledLocal.m[4] *= 0.005f; ledLocal.m[5] *= 0.005f; ledLocal.m[6] *= 0.005f;
                const Mat4 ledMvp = vp * (carModel * ledLocal);
                glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, ledMvp.m.data());

                Vec3 col{0.10f, 0.12f, 0.15f};
                if (lit) {
                    if (led <= 2) {
                        col = {0.15f, 0.95f, 0.30f};
                    } else if (led <= 4) {
                        col = {1.00f, 0.72f, 0.12f};
                    } else {
                        col = {1.00f, 0.18f, 0.15f};
                    }
                }
                glUniform4f(uiProg.uTint, col.x, col.y, col.z, 1.0f);
                glDrawElements(GL_TRIANGLES, flareQuad.indexCount, GL_UNSIGNED_INT, nullptr);
            }
        };

        if (glbGpu.uploaded) {
            const Vec3 alignOffset = cfg.driverEyeLocal - glbAsset.driverEyeAnchor;
            const Mat4 alignMat = render_internal::makeTranslateMatrix(alignOffset);
            const auto& cust = frame.cockpitCustom;

            Vec3 trimTint{1.0f, 1.0f, 1.0f};
            float trimStrength = 0.0f;
            switch (cust.dashTrimStyle) {
                case DashTrimStyle::CarbonFiber:  trimTint = {0.72f, 0.76f, 0.84f}; trimStrength = 0.35f; break;
                case DashTrimStyle::AlcantaraRed: trimTint = {1.00f, 0.54f, 0.52f}; trimStrength = 0.38f; break;
                case DashTrimStyle::BrushedAlu:   trimTint = {1.12f, 1.16f, 1.22f}; trimStrength = 0.32f; break;
                case DashTrimStyle::ClassicWood:  trimTint = {1.05f, 0.74f, 0.46f}; trimStrength = 0.42f; break;
                case DashTrimStyle::Stock:
                default: break;
            }

            drawGlbPrimList(glbGpu.cockpitShell, alignMat, 0.004f, {}, 0.0f, 0, trimTint, trimStrength);
            drawGlbPrimList(glbGpu.mirrorHousing, alignMat, 0.004f, {}, 0.0f, 0);
            drawGlbPrimList(glbGpu.gaugeClusterBase, alignMat, 0.65f, {}, 0.0f, cockpit.gaugeFaceTexture);

            // Optional custom switch panel, shift knob, and cabin accessories from custom_parts.glb
            if (customPartsGpu.uploaded) {
                const char* switchKey = nullptr;
                switch (cust.switchStyle) {
                    case SwitchPanelStyle::CarbonToggle: switchKey = "switch_carbon_toggle"; break;
                    case SwitchPanelStyle::RallyBreaker: switchKey = "switch_rally_breaker"; break;
                    case SwitchPanelStyle::NeonCyber:    switchKey = "switch_neon_cyber"; break;
                    case SwitchPanelStyle::Stock:
                    default: break;
                }
                if (switchKey) drawCustomCockpitPart(switchKey, alignMat, 0.02f, {}, 0.0f);

                const char* knobKey = nullptr;
                switch (cust.shiftKnobStyle) {
                    case ShiftKnobStyle::TitaniumBall: knobKey = "knob_titanium_ball"; break;
                    case ShiftKnobStyle::KatanaHilt:   knobKey = "knob_katana_hilt"; break;
                    case ShiftKnobStyle::CarbonPistol: knobKey = "knob_carbon_pistol"; break;
                    case ShiftKnobStyle::Stock:
                    default: break;
                }
                if (knobKey) drawCustomCockpitPart(knobKey, alignMat, 0.01f, {}, 0.0f);

                if (cust.mirrorCharm != MirrorCharmStyle::None) {
                    const int charmIdx = std::clamp(static_cast<int>(cust.mirrorCharm), 1, 20);
                    char charmKey[24];
                    std::snprintf(charmKey, sizeof(charmKey), "charm_%02d", charmIdx);
                    const Vec3 charmMount = Vec3{0.0f, 1.215f, -0.24f} + alignOffset;
                    const Quat swingQ =
                        Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, tele.charmSwingPitchRad) *
                        Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, tele.charmSwingRollRad);
                    const Mat4 charmLocal = Mat4::fromPose(Pose{swingQ, charmMount});
                    if (customPartsGpu.find(charmKey) != nullptr) {
                        drawCustomCockpitPart(charmKey, charmLocal, 0.01f, {}, 0.0f);
                    } else {
                        drawCustomCockpitPart("acc_mirror_charm", alignMat, 0.01f, {}, 0.0f);
                    }
                }
                if (cust.accDashMascot)  drawCustomCockpitPart("acc_dash_mascot", alignMat, 0.01f, {}, 0.0f);
                if (cust.accBoostPod)    drawCustomCockpitPart("acc_boost_pod", alignMat, 0.08f, {}, 0.0f);
                if (cust.accTurboTimer)  drawCustomCockpitPart("acc_turbo_timer", alignMat, 0.14f, {}, 0.0f);
            }

            // GLB Digital LCD quad
            if (!glbGpu.digitalLcd.empty() && cockpit.digitalTexture != 0) {
                const Mat4 model = carModel * alignMat;
                const Mat4 mvp = vp * model;
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                glUseProgram(uiProg.id);
                glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, mvp.m.data());
                glUniform1i(uiProg.uHasTex, 1);
                glUniform1i(uiProg.uShowReticle, 0);
                glUniform4f(uiProg.uTint, 1.0f, 1.0f, 1.0f, 1.0f);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, cockpit.digitalTexture);
                glUniform1i(uiProg.uTex, 0);
                for (const auto& gp : glbGpu.digitalLcd) {
                    if (!gp.vao || gp.indexCount == 0) continue;
                    glUniform1i(uiProg.uFlipV, gp.uvTopIsZero ? 1 : 0);
                    glBindVertexArray(gp.vao);
                    glDrawElements(GL_TRIANGLES, gp.indexCount, GL_UNSIGNED_INT, nullptr);
                }
                glDisable(GL_BLEND);
            }

            // Live Needles & Shift Lights aligned to GLB gauge cluster bounds
            if (glbAsset.gaugeClusterBounds.valid()) {
                const Aabb gb = glbAsset.gaugeClusterBounds;
                const float gw = gb.size().x;
                const float cy = (gb.min.y + gb.max.y) * 0.5f + alignOffset.y;
                const float cz = gb.max.z + 0.002f + alignOffset.z;
                const Vec3 glbTach{gb.min.x + gw * 0.23f + alignOffset.x, cy, cz};
                const Vec3 glbSpeed{gb.min.x + gw * 0.77f + alignOffset.x, cy, cz};
                const Mat4 tachMat = render_internal::makeTranslateMatrix(glbTach - glayout.tachCenterLocal);
                const Mat4 speedMat = render_internal::makeTranslateMatrix(glbSpeed - glayout.speedCenterLocal);
                drawCockpitMesh(cockpit.tachNeedle,
                                tachMat * makePivotRot(glayout.tachCenterLocal, gaugeAxis, -tachAng),
                                cockpit.materialAtlasTexture, 0.85f, {1.0f, 0.30f, 0.12f}, 0.28f, 0);
                drawCockpitMesh(cockpit.speedNeedle,
                                speedMat * makePivotRot(glayout.speedCenterLocal, gaugeAxis, -spdAng),
                                cockpit.materialAtlasTexture, 0.85f, {1.0f, 0.30f, 0.12f}, 0.28f, 0);
                drawShiftLeds({(gb.min.x + gb.max.x) * 0.5f + alignOffset.x,
                               gb.max.y + 0.011f + alignOffset.y,
                               cz + 0.002f},
                              gTiltQ);
            } else {
                drawShiftLeds(glayout.shiftLightCenterLocal, gTiltQ);
            }

            // GLB Steering Wheel (Stock or Custom Wheel from custom_parts.glb)
            const Vec3 glbHub = glbAsset.steeringWheelHubPos + alignOffset;
            Mat4 wheelBase = render_internal::makeTranslateMatrix(glbHub);
            if (tele.wheelGrabbed || tele.wheelHighlighted) {
                const float extraTilt = tele.wheelGrabbed ? 0.045f : 0.02f;
                wheelBase = wheelBase * render_internal::makeRotateAxisAngleMatrix({1.0f, 0.0f, 0.0f}, extraTilt);
            }
            const char* customWheelKey = nullptr;
            switch (cust.wheelStyle) {
                case SteeringWheelStyle::DeepDish3Spoke: customWheelKey = "wheel_jdm_3spoke"; break;
                case SteeringWheelStyle::CarbonGt3:      customWheelKey = "wheel_carbon_gt3"; break;
                case SteeringWheelStyle::VintageWood:    customWheelKey = "wheel_vintage_wood"; break;
                case SteeringWheelStyle::DriftSuede:     customWheelKey = "wheel_drift_suede"; break;
                case SteeringWheelStyle::GtYoke:         customWheelKey = "wheel_f1_yoke"; break;
                case SteeringWheelStyle::StockJdm:
                default: break;
            }
            if (customWheelKey != nullptr && customPartsGpu.find(customWheelKey) != nullptr) {
                const Mat4 customWheelLocal =
                    wheelBase *
                    render_internal::makeRotateAxisAngleMatrix({1.0f, 0.0f, 0.0f}, glbAsset.steeringWheelTiltRad) *
                    render_internal::makeRotateAxisAngleMatrix({0.0f, 0.0f, 1.0f}, -tele.steeringWheelAngleRad);
                drawCustomCockpitPart(customWheelKey, customWheelLocal, 0.004f, hiCol, hiAmt);
            } else {
                const Mat4 stockWheelLocal =
                    wheelBase *
                    render_internal::makeRotateAxisAngleMatrix(glbAsset.steeringWheelSpinAxis,
                                                               -tele.steeringWheelAngleRad);
                drawGlbPrimList(glbGpu.steeringWheel, stockWheelLocal, 0.004f, hiCol, hiAmt, 0);
            }
            drawDriverGloves(glbHub, cfg.steeringWheelTiltRad, 0.160f);

            // GLB Mirror Glass with live FBO texture
            if (!glbGpu.mirrorGlass.empty() && mirrorColorTex != 0) {
                const Mat4 mvp = vp * (carModel * alignMat);
                glUseProgram(mirrorProg.id);
                glUniformMatrix4fv(mirrorProg.uMvp, 1, GL_FALSE, mvp.m.data());
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, mirrorColorTex);
                glUniform1i(mirrorProg.uMirrorTex, 0);
                for (const auto& gp : glbGpu.mirrorGlass) {
                    if (!gp.vao || gp.indexCount == 0) continue;
                    glUniform1i(mirrorProg.uFlipV, gp.uvTopIsZero ? 1 : 0);
                    glBindVertexArray(gp.vao);
                    glDrawElements(GL_TRIANGLES, gp.indexCount, GL_UNSIGNED_INT, nullptr);
                }
            }
            return;
        }

        const Mat4 ident = Mat4::identity();
        drawCockpitMesh(cockpit.interiorShell, ident, cockpit.materialAtlasTexture, 0.06f, {}, 0.0f, 0);
        drawCockpitMesh(cockpit.mirrorHousing, ident, cockpit.materialAtlasTexture, 0.05f, {}, 0.0f, 0);
        drawCockpitMesh(cockpit.gaugeClusterBase, ident, cockpit.gaugeFaceTexture, 0.65f, {}, 0.0f, 0);

        // Live Digital LCD overlay
        if (cockpit.digitalQuad.vao && cockpit.digitalTexture != 0) {
            const Mat4 model = carModel;
            const Mat4 mvp = vp * model;
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glUseProgram(uiProg.id);
            glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, mvp.m.data());
            glUniform1i(uiProg.uHasTex, 1);
            glUniform1i(uiProg.uShowReticle, 0);
            glUniform1i(uiProg.uFlipV, 0);
            glUniform4f(uiProg.uTint, 1.0f, 1.0f, 1.0f, 1.0f);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, cockpit.digitalTexture);
            glUniform1i(uiProg.uTex, 0);
            glBindVertexArray(cockpit.digitalQuad.vao);
            glDrawElements(GL_TRIANGLES, cockpit.digitalQuad.indexCount, GL_UNSIGNED_INT, nullptr);
            glDisable(GL_BLEND);
        }

        drawCockpitMesh(cockpit.tachNeedle, makePivotRot(glayout.tachCenterLocal, gaugeAxis, -tachAng),
                        cockpit.materialAtlasTexture, 0.85f, {1.0f, 0.30f, 0.12f}, 0.28f, 0);
        drawCockpitMesh(cockpit.speedNeedle, makePivotRot(glayout.speedCenterLocal, gaugeAxis, -spdAng),
                        cockpit.materialAtlasTexture, 0.85f, {1.0f, 0.30f, 0.12f}, 0.28f, 0);

        // Live 7-LED RPM Shift-Light Strip along top lip of gauge binnacle (70%..98% redline)
        drawShiftLeds(glayout.shiftLightCenterLocal, gTiltQ);

        // Animated Interactive 3D Steering Wheel (rotates + tilts/highlights when grabbed in 6DoF VR)
        const Quat wheelTiltQ = Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, cfg.steeringWheelTiltRad);
        const Vec3 wheelAxis = wheelTiltQ.rotate({0.0f, 0.0f, 1.0f}).normalized();
        Mat4 wheelLocal = makePivotRot(cfg.steeringWheelHubLocal, wheelAxis, -tele.steeringWheelAngleRad);
        if (tele.wheelGrabbed || tele.wheelHighlighted) {
            const float extraTilt = tele.wheelGrabbed ? 0.045f : 0.02f;
            wheelLocal = render_internal::makeTranslateMatrix(cfg.steeringWheelHubLocal) *
                         render_internal::makeRotateAxisAngleMatrix({1.0f, 0.0f, 0.0f}, extraTilt) *
                         render_internal::makeTranslateMatrix(-cfg.steeringWheelHubLocal) *
                         wheelLocal;
        }
        drawCockpitMesh(cockpit.steeringWheel, wheelLocal, cockpit.materialAtlasTexture, 0.06f, hiCol, hiAmt, 0);
        drawDriverGloves(cfg.steeringWheelHubLocal, cfg.steeringWheelTiltRad, cfg.steeringWheelRadius * 0.96f);

        if (customPartsGpu.uploaded && frame.cockpitCustom.mirrorCharm != MirrorCharmStyle::None) {
            const int charmIdx = std::clamp(static_cast<int>(frame.cockpitCustom.mirrorCharm), 1, 20);
            char charmKey[24];
            std::snprintf(charmKey, sizeof(charmKey), "charm_%02d", charmIdx);
            if (customPartsGpu.find(charmKey) != nullptr) {
                const Vec3 charmMount = cfg.mirrorLocal + Vec3{0.0f, -0.025f, 0.0f};
                const Quat swingQ =
                    Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, tele.charmSwingPitchRad) *
                    Quat::fromAxisAngle({0.0f, 0.0f, 1.0f}, tele.charmSwingRollRad);
                drawCustomCockpitPart(charmKey, Mat4::fromPose(Pose{swingQ, charmMount}), 0.01f, {}, 0.0f);
            }
        }

        // Live Rear-View Mirror Glass displaying offscreen FBO texture
        if (cockpit.mirrorGlass.vao && cockpit.mirrorGlass.indexCount > 0 && mirrorColorTex != 0) {
            const Mat4 mvp = vp * carModel;
            glUseProgram(mirrorProg.id);
            glUniformMatrix4fv(mirrorProg.uMvp, 1, GL_FALSE, mvp.m.data());
            glUniform1i(mirrorProg.uFlipV, 0);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, mirrorColorTex);
            glUniform1i(mirrorProg.uMirrorTex, 0);
            glBindVertexArray(cockpit.mirrorGlass.vao);
            glDrawElements(GL_TRIANGLES, cockpit.mirrorGlass.indexCount, GL_UNSIGNED_INT, nullptr);
        }

        // Subtle dark gradient windshield top sunstrip (~7% top edge)
        if (cockpit.sunstripQuad.vao && cockpit.sunstripQuad.indexCount > 0) {
            const Mat4 mvp = vp * carModel;
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glDepthMask(GL_FALSE);
            glDisable(GL_CULL_FACE);
            glUseProgram(uiProg.id);
            glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, mvp.m.data());
            glUniform1i(uiProg.uHasTex, 0);
            glUniform1i(uiProg.uShowReticle, 0);
            glUniform1i(uiProg.uFlipV, 0);
            glUniform4f(uiProg.uTint, 1.0f, 1.0f, 1.0f, 1.0f);
            glBindVertexArray(cockpit.sunstripQuad.vao);
            glDrawElements(GL_TRIANGLES, cockpit.sunstripQuad.indexCount, GL_UNSIGNED_INT, nullptr);
            glEnable(GL_CULL_FACE);
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
        }
    }

    void renderMenuUi(const Mat4& proj, const Mat4& view, const VrMenuPanelState& menu) {
        if (!menu.visible) {
            return;
        }
        if (!menuPanelMesh.vao ||
            std::abs(menuRadius - menu.panelRadiusMeters) > 1e-3f ||
            std::abs(menuWidth - menu.panelWidthMeters) > 1e-3f ||
            std::abs(menuHeight - menu.panelHeightMeters) > 1e-3f) {
            menuPanelMesh.destroy();
            menuPanelMesh = uploadSubMeshGpu(render_internal::buildCurvedPanelMesh(
                menu.panelRadiusMeters, menu.panelWidthMeters, menu.panelHeightMeters));
            menuRadius = menu.panelRadiusMeters;
            menuWidth = menu.panelWidthMeters;
            menuHeight = menu.panelHeightMeters;
        }

        // Only rebuild & upload menu texture when content/focus changes (0 uploads for laser motion!)
        const uint64_t newHash = computeMenuStateHash(menu);
        if (!menuTextureValid || menuTextures[activeMenuTex] == 0 || newHash != menuStateHash) {
            const auto tex = render_internal::buildMenuPanelTexture(menu);
            if (menuTextures[activeMenuTex] != 0) {
                activeMenuTex ^= 1;
            }
            if (menuTextures[activeMenuTex] == 0) {
                menuTextures[activeMenuTex] = uploadTextureGpu(tex, false, false);
            } else {
                updateTextureGpu(menuTextures[activeMenuTex], tex);
            }
            menuStateHash = newHash;
            menuTextureValid = (menuTextures[activeMenuTex] != 0);
        }

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_CULL_FACE);

        const Mat4 vp = proj * view;
        const Mat4 panelModel = Mat4::fromPose(menu.panelPose);
        const Mat4 panelMvp = vp * panelModel;

        glUseProgram(uiProg.id);
        glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, panelMvp.m.data());
        glUniform1i(uiProg.uHasTex, 1);
        glUniform1i(uiProg.uFlipV, 0);
        glUniform4f(uiProg.uTint, 1.0f, 1.0f, 1.0f, 1.0f);
        glUniform2f(uiProg.uReticleUv, menu.hitPanelUv.x, menu.hitPanelUv.y);
        glUniform1i(uiProg.uShowReticle, (menu.hasPointerRay && menu.hitPanel) ? 1 : 0);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, menuTextures[activeMenuTex]);
        glUniform1i(uiProg.uTex, 0);
        if (menuPanelMesh.vao && menuPanelMesh.indexCount > 0) {
            glBindVertexArray(menuPanelMesh.vao);
            glDrawElements(GL_TRIANGLES, menuPanelMesh.indexCount, GL_UNSIGNED_INT, nullptr);
        }

        // Controller laser pointer ray
        if (menu.hasPointerRay && laserBeam.vao && laserBeam.indexCount > 0) {
            const Vec3 fwd = menu.rayDir.normalized();
            Vec3 up{0.0f, 1.0f, 0.0f};
            if (std::abs(fwd.dot(up)) > 0.95f) {
                up = {1.0f, 0.0f, 0.0f};
            }
            const Vec3 right = fwd.cross(up).normalized();
            const Vec3 trueUp = right.cross(fwd).normalized();
            const float rayLen = menu.hitPanel
                                     ? std::max(0.5f, (menu.panelPose.position - menu.rayOrigin).length() + menu.panelRadiusMeters)
                                     : 2.5f;

            Mat4 rayModel = Mat4::identity();
            rayModel.m[0] = right.x;  rayModel.m[1] = right.y;  rayModel.m[2] = right.z;
            rayModel.m[4] = trueUp.x; rayModel.m[5] = trueUp.y; rayModel.m[6] = trueUp.z;
            rayModel.m[8] = -fwd.x * rayLen; rayModel.m[9] = -fwd.y * rayLen; rayModel.m[10] = -fwd.z * rayLen;
            rayModel.m[12] = menu.rayOrigin.x;
            rayModel.m[13] = menu.rayOrigin.y;
            rayModel.m[14] = menu.rayOrigin.z;

            const Mat4 rayMvp = vp * rayModel;
            glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, rayMvp.m.data());
            glUniform1i(uiProg.uHasTex, 0);
            glUniform1i(uiProg.uShowReticle, 0);
            if (menu.hitPanel) {
                glUniform4f(uiProg.uTint, 0.30f, 0.92f, 1.0f, 0.90f);
            } else {
                glUniform4f(uiProg.uTint, 0.65f, 0.78f, 0.95f, 0.55f);
            }
            glBindVertexArray(laserBeam.vao);
            glDrawElements(GL_TRIANGLES, laserBeam.indexCount, GL_UNSIGNED_INT, nullptr);
        }

        glEnable(GL_CULL_FACE);
        glDisable(GL_BLEND);
    }

    void renderHudOverlays(const Mat4& proj, const Mat4& view, const RenderFrameInput& frame) {
        if (!flareQuad.vao || flareQuad.indexCount == 0 || frame.cockpitCfg == nullptr) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        int countdownStage = -1;
        if (frame.countdownSec > 0.0f) {
            countdownStage = std::clamp(static_cast<int>(std::ceil(frame.countdownSec)), 1, 3);
            sawCountdown = true;
            goBannerEnd = now + std::chrono::milliseconds(900);
        } else if (sawCountdown) {
            if (now < goBannerEnd) {
                countdownStage = 0;  // "GO!"
            } else {
                sawCountdown = false;
            }
        }

        const bool drawHint = frame.showControlsHintOverlay && (frame.controlsHintAlpha > 0.01f);
        const bool drawRacePods =
            frame.showRaceHud && (frame.cockpitTelemetry != nullptr) && (frame.menuPanel == nullptr);
        if (countdownStage < 0 && !drawHint && !drawRacePods) {
            return;
        }

        const Mat4 vp = proj * view;
        const Mat4 carModel = Mat4::fromPose(frame.playerCarBodyPose);
        const float eyeX = frame.cockpitCfg->driverEyeLocal.x;
        const float eyeY = frame.cockpitCfg->driverEyeLocal.y;

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glUseProgram(uiProg.id);
        glUniform1i(uiProg.uHasTex, 1);
        glUniform1i(uiProg.uShowReticle, 0);
        glUniform1i(uiProg.uFlipV, 0);
        glBindVertexArray(flareQuad.vao);

        auto drawHudPanel = [&](GLuint texId, const Vec3& localPos, float yawRad, float pitchRad, float w, float h,
                                float alpha) {
            if (!texId) return;
            Mat4 scale = Mat4::identity();
            scale.m[0] = w;
            scale.m[5] = h;
            const Mat4 local = render_internal::makeTranslateMatrix(localPos) *
                               render_internal::makeRotateAxisAngleMatrix({0.0f, 1.0f, 0.0f}, yawRad) *
                               render_internal::makeRotateAxisAngleMatrix({1.0f, 0.0f, 0.0f}, pitchRad) *
                               scale;
            const Mat4 mvp = vp * (carModel * local);
            glUniformMatrix4fv(uiProg.uMvp, 1, GL_FALSE, mvp.m.data());
            glUniform4f(uiProg.uTint, 1.0f, 1.0f, 1.0f, std::clamp(alpha, 0.0f, 1.0f));
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texId);
            glUniform1i(uiProg.uTex, 0);
            glDrawElements(GL_TRIANGLES, flareQuad.indexCount, GL_UNSIGNED_INT, nullptr);
        };

        if (drawRacePods) {
            const bool needFirstUpload = (timingHudTex == 0 || minimapHudTex == 0 || dashHudTex == 0);
            const auto elapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(now - lastRaceHudUpload).count();
            if (needFirstUpload || elapsedMs >= 66) {
                const auto timingImg = render_internal::buildRaceTimingHudTexture(*frame.cockpitTelemetry);
                if (timingHudTex == 0) {
                    timingHudTex = uploadTextureGpu(timingImg, false, false);
                } else {
                    updateTextureGpu(timingHudTex, timingImg);
                }

                const auto minimapImg =
                    render_internal::compositeTrackMinimapTexture(minimapBase, frame.minimapCars);
                if (minimapHudTex == 0) {
                    minimapHudTex = uploadTextureGpu(minimapImg, false, false);
                } else {
                    updateTextureGpu(minimapHudTex, minimapImg);
                }

                const auto dashImg = render_internal::buildDashTelemetryHudTexture(*frame.cockpitTelemetry);
                if (dashHudTex == 0) {
                    dashHudTex = uploadTextureGpu(dashImg, false, false);
                } else {
                    updateTextureGpu(dashHudTex, dashImg);
                }

                lastRaceHudUpload = now;
            }

            // 1. Top-left windshield Timing / Position / Lap Pod
            drawHudPanel(timingHudTex, {eyeX - 0.34f, eyeY + 0.17f, -1.16f}, 0.20f, -0.06f, 0.40f, 0.125f, 0.94f);
            // 2. Lower-right dash/windshield Course Minimap Pod
            drawHudPanel(minimapHudTex, {eyeX + 0.43f, eyeY - 0.11f, -1.10f}, -0.24f, 0.06f, 0.24f, 0.24f, 0.92f);
            // 3. Dash-top digital Speed / Gear / RPM / GAS+BRK strip
            drawHudPanel(dashHudTex, {eyeX, eyeY - 0.19f, -1.06f}, 0.0f, 0.12f, 0.36f, 0.090f, 0.94f);
        }

        if (countdownStage >= 0) {
            if (countdownStage != cachedCountdownStage || countdownTex == 0) {
                const auto hudTex = render_internal::buildCountdownHudTexture(countdownStage);
                if (countdownTex == 0) {
                    countdownTex = uploadTextureGpu(hudTex, false, false);
                } else {
                    updateTextureGpu(countdownTex, hudTex);
                }
                cachedCountdownStage = countdownStage;
            }
            drawHudPanel(countdownTex, {0.0f, eyeY + 0.14f, -2.55f}, 0.0f, 0.0f, 1.06f, 0.40f, 1.0f);
        }

        if (drawHint) {
            if (controlsHintTex == 0) {
                controlsHintTex = uploadTextureGpu(render_internal::buildControlsHintHudTexture(), false, false);
            }
            drawHudPanel(controlsHintTex, {0.0f, eyeY - 0.16f, -1.75f}, 0.0f, 0.0f, 1.18f, 0.105f,
                         frame.controlsHintAlpha);
        }

        glEnable(GL_CULL_FACE);
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
    }

    void renderComfortVignette(float intensity) {
        if (intensity <= 0.002f || !vignetteProg.id || !emptyVao) {
            return;
        }
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
        glDisable(GL_CULL_FACE);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

        glUseProgram(vignetteProg.id);
        glUniform1f(vignetteProg.uIntensity, intensity);
        glBindVertexArray(emptyVao);
        glDrawArrays(GL_TRIANGLES, 0, 3);

        glDisable(GL_BLEND);
        glEnable(GL_CULL_FACE);
        glDepthMask(GL_TRUE);
        glEnable(GL_DEPTH_TEST);
    }
};

VrRenderer::VrRenderer() : impl_(std::make_unique<Impl>()) {}
VrRenderer::~VrRenderer() {
    shutdown();
}
VrRenderer::VrRenderer(VrRenderer&&) noexcept = default;
VrRenderer& VrRenderer::operator=(VrRenderer&&) noexcept = default;

bool VrRenderer::initialize(int mirrorWidth, int mirrorHeight) {
    shutdown();
    impl_->mirrorWidth = std::max(64, mirrorWidth);
    impl_->mirrorHeight = std::max(64, mirrorHeight);

    impl_->worldProg.resolve(linkProgram(kWorldVs, kWorldFs));
    impl_->carProg.resolve(linkProgram(kCarVs, kCarFs));
    impl_->cockpitProg.resolve(linkProgram(kCockpitVs, kCockpitFs));
    impl_->skyProg.resolve(linkProgram(kSkyVs, kSkyFs));
    impl_->mirrorProg.resolve(linkProgram(kCockpitVs, kMirrorFs));
    impl_->uiProg.resolve(linkProgram(kUiVs, kUiFs));
    impl_->vignetteProg.resolve(linkProgram(kVignetteVs, kVignetteFs));

    if (!impl_->worldProg.id || !impl_->carProg.id || !impl_->cockpitProg.id ||
        !impl_->skyProg.id || !impl_->mirrorProg.id || !impl_->uiProg.id || !impl_->vignetteProg.id) {
        shutdown();
        return false;
    }

    glGenVertexArrays(1, &impl_->emptyVao);
    impl_->skySphere = uploadSubMeshGpu(buildSkyDomeSphere());
    impl_->flareQuad = uploadSubMeshGpu(buildFlareUnitQuad());
    impl_->laserBeam = uploadSubMeshGpu(buildLaserBeamCylinder());

    const auto defEnv = render_internal::buildEnvironmentMapTexture({70, 120, 210, 255}, {40, 45, 40, 255});
    impl_->defaultEnvTex = uploadTextureGpu(defEnv, true, false);
    impl_->showroomEnvTex = uploadTextureGpu(render_internal::buildShowroomEnvironmentMapTexture(), true, false);

    if (impl_->hasGlbAsset) {
        impl_->uploadGlbCockpitToGpu();
    }
    if (impl_->hasCustomParts) {
        impl_->uploadCustomPartsToGpu();
    }
    if (impl_->pendingCustomDecal.valid()) {
        if (impl_->customDecalTex) glDeleteTextures(1, &impl_->customDecalTex);
        impl_->customDecalTex = uploadTextureGpu(impl_->pendingCustomDecal, false, false);
    }

    // Offscreen FBO for live Rear-View Mirror
    glGenFramebuffers(1, &impl_->mirrorFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, impl_->mirrorFbo);

    glGenTextures(1, &impl_->mirrorColorTex);
    glBindTexture(GL_TEXTURE_2D, impl_->mirrorColorTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, impl_->mirrorWidth, impl_->mirrorHeight,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                           impl_->mirrorColorTex, 0);

    glGenRenderbuffers(1, &impl_->mirrorDepthRb);
    glBindRenderbuffer(GL_RENDERBUFFER, impl_->mirrorDepthRb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24,
                          impl_->mirrorWidth, impl_->mirrorHeight);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                              impl_->mirrorDepthRb);

    const GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        TURISMO_LOGE("Mirror FBO incomplete: 0x%x", status);
        shutdown();
        return false;
    }

    impl_->initialized = true;
    TURISMO_LOGI("VrRenderer GLES 3.2 initialized (mirror %dx%d)",
                 impl_->mirrorWidth, impl_->mirrorHeight);
    return true;
}

void VrRenderer::shutdown() {
    if (!impl_) return;

    impl_->course.destroy();
    for (auto& kv : impl_->cars) {
        kv.second.destroy();
    }
    impl_->cars.clear();
    impl_->cockpit.destroy();
    impl_->glbGpu.destroy();
    impl_->customPartsGpu.destroy();
    impl_->horizonGround.destroy();
    impl_->showroomFloor.destroy();
    impl_->showroomTurntable.destroy();
    if (impl_->customDecalTex) {
        glDeleteTextures(1, &impl_->customDecalTex);
        impl_->customDecalTex = 0;
    }
    if (impl_->builtinDecalTex) {
        glDeleteTextures(1, &impl_->builtinDecalTex);
        impl_->builtinDecalTex = 0;
    }
    impl_->uploadedBuiltinDecalIdx = 0;
    impl_->uploadedBuiltinDecalNum = -1;
    impl_->loadedCustomDecalPath.clear();

    impl_->skySphere.destroy();
    impl_->flareQuad.destroy();
    impl_->laserBeam.destroy();
    impl_->menuPanelMesh.destroy();

    for (int i = 0; i < 2; ++i) {
        if (impl_->menuTextures[i]) {
            glDeleteTextures(1, &impl_->menuTextures[i]);
            impl_->menuTextures[i] = 0;
        }
    }
    impl_->activeMenuTex = 0;
    impl_->menuTextureValid = false;
    impl_->menuStateHash = 0;
    if (impl_->countdownTex) {
        glDeleteTextures(1, &impl_->countdownTex);
        impl_->countdownTex = 0;
    }
    impl_->cachedCountdownStage = -999;
    if (impl_->controlsHintTex) {
        glDeleteTextures(1, &impl_->controlsHintTex);
        impl_->controlsHintTex = 0;
    }
    if (impl_->timingHudTex) {
        glDeleteTextures(1, &impl_->timingHudTex);
        impl_->timingHudTex = 0;
    }
    if (impl_->minimapHudTex) {
        glDeleteTextures(1, &impl_->minimapHudTex);
        impl_->minimapHudTex = 0;
    }
    if (impl_->dashHudTex) {
        glDeleteTextures(1, &impl_->dashHudTex);
        impl_->dashHudTex = 0;
    }
    impl_->lastRaceHudUpload = {};
    impl_->minimapBase = {};
    impl_->sawCountdown = false;
    if (impl_->showroomEnvTex) {
        glDeleteTextures(1, &impl_->showroomEnvTex);
        impl_->showroomEnvTex = 0;
    }
    if (impl_->defaultEnvTex) {
        glDeleteTextures(1, &impl_->defaultEnvTex);
        impl_->defaultEnvTex = 0;
    }
    if (impl_->mirrorDepthRb) {
        glDeleteRenderbuffers(1, &impl_->mirrorDepthRb);
        impl_->mirrorDepthRb = 0;
    }
    if (impl_->mirrorColorTex) {
        glDeleteTextures(1, &impl_->mirrorColorTex);
        impl_->mirrorColorTex = 0;
    }
    if (impl_->mirrorFbo) {
        glDeleteFramebuffers(1, &impl_->mirrorFbo);
        impl_->mirrorFbo = 0;
    }
    if (impl_->emptyVao) {
        glDeleteVertexArrays(1, &impl_->emptyVao);
        impl_->emptyVao = 0;
    }

    auto delProg = [](GLuint& p) {
        if (p) {
            glDeleteProgram(p);
            p = 0;
        }
    };
    delProg(impl_->worldProg.id);
    delProg(impl_->carProg.id);
    delProg(impl_->cockpitProg.id);
    delProg(impl_->skyProg.id);
    delProg(impl_->mirrorProg.id);
    delProg(impl_->uiProg.id);
    delProg(impl_->vignetteProg.id);

    impl_->initialized = false;
}

bool VrRenderer::uploadCourse(const CourseModel& course) {
    if (!impl_->initialized) return false;
    return impl_->uploadCourse(course);
}

bool VrRenderer::uploadCar(const CarModel& car) {
    if (!impl_->initialized) return false;
    return impl_->uploadCar(car);
}

bool VrRenderer::uploadCockpit(const CockpitMeshSet& cockpit) {
    if (!impl_->initialized) return false;
    return impl_->uploadCockpit(cockpit, nullptr);
}

bool VrRenderer::loadCockpitGlb(std::span<const uint8_t> glbBytes) {
    render_internal::GlbCockpitAsset parsed;
    if (!render_internal::parseCockpitGlb(glbBytes, parsed)) {
        TURISMO_LOGE("loadCockpitGlb: invalid GLB payload (%zu bytes)", glbBytes.size());
        return false;
    }
    impl_->glbAsset = std::move(parsed);
    impl_->hasGlbAsset = true;
    if (impl_->initialized) {
        impl_->uploadGlbCockpitToGpu();
    }
    TURISMO_LOGI("loadCockpitGlb: loaded %zu tris, %zu images, %zu materials",
                 impl_->glbAsset.totalTriangles,
                 impl_->glbAsset.images.size(),
                 impl_->glbAsset.materials.size());
    return true;
}

bool VrRenderer::loadCockpitGlbFile(const std::string& path) {
    render_internal::GlbCockpitAsset parsed;
    if (!render_internal::parseCockpitGlbFile(path, parsed)) {
        TURISMO_LOGE("loadCockpitGlbFile: failed to load '%s'", path.c_str());
        return false;
    }
    impl_->glbAsset = std::move(parsed);
    impl_->hasGlbAsset = true;
    if (impl_->initialized) {
        impl_->uploadGlbCockpitToGpu();
    }
    TURISMO_LOGI("loadCockpitGlbFile: loaded '%s' (%zu tris, %zu images)",
                 path.c_str(), impl_->glbAsset.totalTriangles, impl_->glbAsset.images.size());
    return true;
}

bool VrRenderer::loadCustomPartsGlb(std::span<const uint8_t> glbBytes) {
    render_internal::CustomPartsAsset parsed;
    if (!render_internal::parseCustomPartsGlb(glbBytes, parsed)) {
        TURISMO_LOGE("loadCustomPartsGlb: invalid GLB payload (%zu bytes)", glbBytes.size());
        return false;
    }
    impl_->customPartsAsset = std::move(parsed);
    impl_->hasCustomParts = true;
    if (impl_->initialized) {
        impl_->uploadCustomPartsToGpu();
    }
    TURISMO_LOGI("loadCustomPartsGlb: loaded %zu parts (%zu tris)",
                 impl_->customPartsAsset.parts.size(), impl_->customPartsAsset.totalTriangles);
    return true;
}

bool VrRenderer::loadCustomPartsGlbFile(const std::string& path) {
    render_internal::CustomPartsAsset parsed;
    if (!render_internal::parseCustomPartsGlbFile(path, parsed)) {
        TURISMO_LOGE("loadCustomPartsGlbFile: failed to load '%s'", path.c_str());
        return false;
    }
    impl_->customPartsAsset = std::move(parsed);
    impl_->hasCustomParts = true;
    if (impl_->initialized) {
        impl_->uploadCustomPartsToGpu();
    }
    TURISMO_LOGI("loadCustomPartsGlbFile: loaded '%s' (%zu parts, %zu tris)",
                 path.c_str(), impl_->customPartsAsset.parts.size(), impl_->customPartsAsset.totalTriangles);
    return true;
}

bool VrRenderer::setCustomDecalFile(const std::string& path) {
    RgbaTexture loaded;
    if (!render_internal::loadImageFileRgba(path, loaded)) {
        TURISMO_LOGE("setCustomDecalFile: failed to load '%s'", path.c_str());
        return false;
    }
    impl_->pendingCustomDecal = std::move(loaded);
    impl_->loadedCustomDecalPath = path;
    if (impl_->initialized) {
        if (impl_->customDecalTex) {
            glDeleteTextures(1, &impl_->customDecalTex);
            impl_->customDecalTex = 0;
        }
        impl_->customDecalTex = uploadTextureGpu(impl_->pendingCustomDecal, false, false);
    }
    return true;
}

void VrRenderer::setBuiltinDecal(int index, int customNumber) {
    impl_->builtinDecalIndex = std::clamp(index, 0, 10);
    impl_->builtinDecalNumber = std::clamp(customNumber, 0, 99);
    if (impl_->initialized) {
        if (impl_->builtinDecalTex) {
            glDeleteTextures(1, &impl_->builtinDecalTex);
            impl_->builtinDecalTex = 0;
        }
        if (impl_->builtinDecalIndex > 0) {
            impl_->builtinDecalTex = uploadTextureGpu(
                render_internal::buildBuiltinDecalTexture(impl_->builtinDecalIndex, impl_->builtinDecalNumber),
                false, false);
        }
        impl_->uploadedBuiltinDecalIdx = impl_->builtinDecalIndex;
        impl_->uploadedBuiltinDecalNum = impl_->builtinDecalNumber;
    }
}

void VrRenderer::renderMirrorPass(const RenderFrameInput& frame) {
    if (!impl_->initialized || !impl_->mirrorFbo || frame.cockpitCfg == nullptr) {
        return;
    }

    GLint prevFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevFbo);
    GLint prevVp[4]{0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, prevVp);

    glBindFramebuffer(GL_FRAMEBUFFER, impl_->mirrorFbo);
    glViewport(0, 0, impl_->mirrorWidth, impl_->mirrorHeight);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    if (frame.course == nullptr) {
        glClearColor(0.04f, 0.055f, 0.085f, 1.0f);
    } else {
        glClearColor(0.15f, 0.25f, 0.40f, 1.0f);
    }
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    const Pose rearCamWorld = frame.playerCarBodyPose * Pose{
        Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, kPi),
        frame.cockpitCfg->mirrorLocal
    };
    const Mat4 view = render_internal::makeViewMatrixFromPose(rearCamWorld);
    const float aspect = static_cast<float>(impl_->mirrorWidth) / static_cast<float>(impl_->mirrorHeight);
    const Mat4 proj = render_internal::makePerspectiveMatrix(0.75f, aspect, 0.15f, 220.0f);

    impl_->renderWorldScene(proj, view, rearCamWorld.position, frame, true);

    const GLenum disc = GL_DEPTH_ATTACHMENT;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &disc);

    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prevFbo));
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
}

void VrRenderer::renderEye(const VrEyeView& eye, const RenderFrameInput& frame) {
    if (!impl_->initialized || eye.viewportWidth <= 0 || eye.viewportHeight <= 0) {
        return;
    }

    glBindFramebuffer(GL_FRAMEBUFFER, eye.framebufferId);
    glViewport(eye.viewportX, eye.viewportY, eye.viewportWidth, eye.viewportHeight);
    glEnable(GL_SCISSOR_TEST);
    glScissor(eye.viewportX, eye.viewportY, eye.viewportWidth, eye.viewportHeight);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glClearColor(0.06f, 0.09f, 0.14f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);

    const Vec3 camPos = extractCameraWorldPos(eye.viewMatrix, eye.eyePoseWorld);
    impl_->renderWorldScene(eye.projMatrix, eye.viewMatrix, camPos, frame, false);
    impl_->renderCockpit(eye.projMatrix, eye.viewMatrix, camPos, frame);

    if (frame.menuPanel != nullptr && frame.menuPanel->visible) {
        if (frame.course != nullptr || frame.cockpitCfg != nullptr) {
            // Clear depth inside cockpit (both Race & live Garage CustomizeCockpit) so menus never clip behind wheel/dash.
            glClear(GL_DEPTH_BUFFER_BIT);
        }
        impl_->renderMenuUi(eye.projMatrix, eye.viewMatrix, *frame.menuPanel);
    }

    impl_->renderHudOverlays(eye.projMatrix, eye.viewMatrix, frame);

    if (frame.vignetteIntensity > 0.002f) {
        impl_->renderComfortVignette(frame.vignetteIntensity);
    }
}

#endif  // TURISMO_HOST_BUILD

}  // namespace turismo
