#include "turismo/car_loader.h"
#include "disc_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <unordered_map>

namespace turismo {

namespace {

std::string makerFromCode(std::string_view code, int8_t dealerCode) {
    if (!code.empty()) {
        switch (code.front()) {
            case 't': return "Toyota";
            case 'n': return "Nissan";
            case 'h': return "Honda";
            case 'm': return "Mitsubishi";
            case 'a': return "Mazda";
            case 's': return "Subaru";
            case 'z': return "Suzuki";
            case 'c': return "Chevrolet";
            case 'd': return "Dodge";
            case 'f': return "Ford";
            case 'v': return "TVR";
            case 'l': return "Aston Martin";
            default: break;
        }
    }
    switch (dealerCode) {
        case 0: return "Toyota";
        case 1: return "Nissan";
        case 2: return "Honda";
        case 3: return "Mazda";
        case 4: return "Mitsubishi";
        case 5: return "Subaru";
        case 6: return "Aston Martin";
        case 7: return "Chevrolet";
        case 8: return "Dodge";
        case 9: return "TVR";
        default: return "Gran Turismo";
    }
}

uint8_t mapDrivetrain(uint8_t carDbDt) {
    // car_db.h: 0=FR, 1=FF, 2=4WD, 3=MR, 4=RR
    // CarSpecInfo: 0=FR/MR, 1=FF, 2=4WD_VCD
    switch (carDbDt) {
        case 1: return 1;
        case 2: return 2;
        default: return 0;
    }
}

void buildTorqueCurve(uint16_t idleRpm,
                      uint16_t torqueRpm,
                      float peakTorqueNm,
                      uint16_t powerRpm,
                      uint16_t powerHp,
                      uint16_t maxRpm,
                      std::vector<std::pair<float, float>>& outCurve) {
    outCurve.clear();
    const float trqRpm = std::max(2500.0f, static_cast<float>(torqueRpm));
    const float pwrRpm = std::max(trqRpm + 500.0f, static_cast<float>(powerRpm));
    const float redMax = std::max(pwrRpm + 800.0f, static_cast<float>(maxRpm));
    const float pwrNm = (static_cast<float>(powerHp) * 7127.0f) / pwrRpm;
    const float peakNm = std::max(peakTorqueNm, pwrNm * 1.05f);

    const std::array<float, 7> rpms = {
        static_cast<float>(idleRpm),
        0.5f * (static_cast<float>(idleRpm) + trqRpm),
        trqRpm * 0.85f,
        trqRpm,
        0.5f * (trqRpm + pwrRpm),
        pwrRpm,
        redMax
    };
    const std::array<float, 7> vals = {
        peakNm * 0.62f,
        peakNm * 0.80f,
        peakNm * 0.94f,
        peakNm,
        0.5f * (peakNm + pwrNm),
        pwrNm,
        pwrNm * 0.82f
    };

    for (size_t i = 0; i < rpms.size(); ++i) {
        outCurve.emplace_back(rpms[i], std::max(30.0f, vals[i]));
    }
}

const disc_internal::CarInfEntry* findCarInfMatch(
    const std::string& carCode,
    const std::vector<disc_internal::CarInfEntry>& entries) {
    if (entries.empty() || carCode.empty()) {
        return nullptr;
    }
    for (const auto& e : entries) {
        if (e.code == carCode) {
            return &e;
        }
    }
    if (carCode.size() >= 4) {
        const std::string_view prefix4(carCode.data(), 4);
        for (const auto& e : entries) {
            if (e.code.size() >= 4 && std::string_view(e.code.data(), 4) == prefix4) {
                return &e;
            }
        }
    }
    if (carCode.size() >= 3) {
        const std::string_view prefix3(carCode.data(), 3);
        for (const auto& e : entries) {
            if (e.code.size() >= 3 && std::string_view(e.code.data(), 3) == prefix3) {
                return &e;
            }
        }
    }
    return nullptr;
}

// Retail GT1 SYSTEM.DAT carcode table contains 5 non-drivable trophy/award/logo meshes
// (verified on USA Rev 1 disc): 0 "0logn" GRAN TURISMO LOGO, 119 "lcupn" TROFFY,
// 124 "lplan" LISENCE A, 125 "lplbn" LISENCE B, 126 "lplin" LISENCE IA.
bool isTrophyPropCode(std::string_view code) {
    if (code.empty()) {
        return false;
    }
    if (code.front() == '0') {
        return true;  // "0logn" GT ribbon sculpture
    }
    if (code.rfind("lcup", 0) == 0) {
        return true;  // championship trophy cup
    }
    if (code.rfind("lpl", 0) == 0) {
        return true;  // license award plates
    }
    return false;
}

void fillCarSpecFromDb(uint16_t carId,
                       const disc_internal::SystemCarCodeEntry& sysCar,
                       const disc_internal::CarInfEntry* inf,
                       bool racingMod,
                       CarSpecInfo& spec) {
    spec = CarSpecInfo{};
    spec.id = carId;
    spec.code = sysCar.code;
    spec.name = sysCar.displayName.empty() ? sysCar.code : sysCar.displayName;
    spec.numColors = static_cast<uint8_t>(std::max<size_t>(1, sysCar.colorIds.size()));
    spec.isTrophyProp = isTrophyPropCode(sysCar.code);
    if (spec.isTrophyProp) {
        inf = nullptr;  // never inherit a prefix-matched real car's specs
    }

    if (inf != nullptr) {
        if (sysCar.displayName.empty() && !inf->modelName.empty()) {
            spec.name = inf->suffixName.empty()
                ? inf->modelName
                : (inf->modelName + " " + inf->suffixName);
        }
        spec.maker = makerFromCode(sysCar.code, inf->dealerCode);
        spec.drivetrain = mapDrivetrain(inf->drivetrain);
        spec.massKg = std::max<uint16_t>(550, inf->massKg);
        spec.powerHp = std::max<uint16_t>(40, inf->powerPs);
        const float nm = static_cast<float>(inf->torqueRaw) * 0.0980665f;
        spec.torqueNm = static_cast<uint16_t>(std::clamp(nm, 50.0f, 1500.0f));
        const uint16_t pwrRpm = std::max<uint16_t>(3500, inf->powerRpm);
        spec.redlineRpm = static_cast<uint16_t>(std::min<uint32_t>(10500, pwrRpm + 700));
        spec.maxRpm = static_cast<uint16_t>(spec.redlineRpm + 900);
        const float lenM = std::clamp(static_cast<float>(inf->lengthMm) / 1000.0f, 2.8f, 5.6f);
        spec.frontLenMeters = lenM * 0.5f;
        spec.rearLenMeters = lenM * 0.5f;
        spec.turboBoostBar = (inf->aspiration == 1) ? 0.85f : 0.0f;
        buildTorqueCurve(spec.idleRpm, inf->torqueRpm, static_cast<float>(spec.torqueNm),
                         pwrRpm, spec.powerHp, spec.maxRpm, spec.torqueCurve);
    } else {
        spec.maker = spec.isTrophyProp ? "Gran Turismo" : makerFromCode(sysCar.code, -1);
        buildTorqueCurve(spec.idleRpm, 4500, static_cast<float>(spec.torqueNm),
                         6200, spec.powerHp, spec.maxRpm, spec.torqueCurve);
    }

    if (racingMod && !spec.isTrophyProp) {
        spec.massKg = static_cast<uint16_t>(std::max(520, static_cast<int>(spec.massKg * 0.88f)));
        spec.downforceFront = std::max(spec.downforceFront, 0.25f);
        spec.downforceRear = std::max(spec.downforceRear, 0.40f);
    }
}

ColorRgba8 decodeUnlitRgb(uint32_t word, bool isTextured) {
    uint8_t r = static_cast<uint8_t>(word & 0xFFu);
    uint8_t g = static_cast<uint8_t>((word >> 8) & 0xFFu);
    uint8_t b = static_cast<uint8_t>((word >> 16) & 0xFFu);
    if (isTextured) {
        // PS1 modulated texture colors use 0x80 as neutral 1.0x and 0xFF as bright/unmodulated.
        if (!(r == 255 && g == 255 && b == 255)) {
            r = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(r) * 2));
            g = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(g) * 2));
            b = static_cast<uint8_t>(std::min<int>(255, static_cast<int>(b) * 2));
        }
    }
    return {r, g, b, 255};
}

Vec2 decodeCarAtlasUv(uint32_t uvWord, uint16_t subClutHi) {
    const uint32_t u = uvWord & 0xFFu;
    const uint32_t v = (uvWord >> 8) & 0xFFu;
    const uint32_t col = subClutHi & 0x03u;
    const uint32_t row = (subClutHi >> 6) & 0x03u;
    return {
        (static_cast<float>(col * 256u + u) + 0.5f) / 1024.0f,
        (static_cast<float>(row * 256u + v) + 0.5f) / 1024.0f
    };
}

// Builds a procedural GT1-style wheel SubMesh matching the car's wheel radius and width.
SubMesh buildWheelSubMesh(float radius, float width, int radialSegments) {
    SubMesh mesh;
    mesh.textureIndex = -1;
    const float halfW = std::max(0.06f, width * 0.5f);
    const float tireR = std::max(0.20f, radius);
    const float rimR = tireR * 0.64f;

    const ColorRgba8 treadCol{30, 32, 36, 255};
    const ColorRgba8 sidewallCol{42, 44, 48, 255};
    const ColorRgba8 rimCol{195, 200, 210, 255};
    const ColorRgba8 hubCol{90, 95, 105, 255};

    auto pushTri = [&](const Vec3& a, const Vec3& b, const Vec3& c,
                       const Vec3& n, ColorRgba8 col) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back(Vertex{a, n, {0.0f, 0.0f}, col, 0.0f});
        mesh.vertices.push_back(Vertex{b, n, {1.0f, 0.0f}, col, 0.0f});
        mesh.vertices.push_back(Vertex{c, n, {0.5f, 1.0f}, col, 0.0f});
        mesh.indices.push_back(base + 0);
        mesh.indices.push_back(base + 1);
        mesh.indices.push_back(base + 2);
    };

    for (int i = 0; i < radialSegments; ++i) {
        const float a0 = (static_cast<float>(i) / radialSegments) * 2.0f * kPi;
        const float a1 = (static_cast<float>(i + 1) / radialSegments) * 2.0f * kPi;
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        const Vec3 o0{-halfW, c0 * tireR, s0 * tireR};
        const Vec3 o1{-halfW, c1 * tireR, s1 * tireR};
        const Vec3 o2{ halfW, c1 * tireR, s1 * tireR};
        const Vec3 o3{ halfW, c0 * tireR, s0 * tireR};
        const Vec3 tn = Vec3{0.0f, (c0 + c1) * 0.5f, (s0 + s1) * 0.5f}.normalized();
        pushTri(o0, o1, o2, tn, treadCol);
        pushTri(o0, o2, o3, tn, treadCol);

        const Vec3 l0{-halfW, c0 * rimR, s0 * rimR};
        const Vec3 l1{-halfW, c1 * rimR, s1 * rimR};
        const Vec3 r0{ halfW, c0 * rimR, s0 * rimR};
        const Vec3 r1{ halfW, c1 * rimR, s1 * rimR};

        // Sidewalls
        pushTri(l0, l1, o1, {-1.0f, 0.0f, 0.0f}, sidewallCol);
        pushTri(l0, o1, o0, {-1.0f, 0.0f, 0.0f}, sidewallCol);
        pushTri(r0, o3, o2, { 1.0f, 0.0f, 0.0f}, sidewallCol);
        pushTri(r0, o2, r1, { 1.0f, 0.0f, 0.0f}, sidewallCol);

        // Alloy rim caps (alternating spoke shading)
        const ColorRgba8 spokeCol = ((i % 2) == 0) ? rimCol : hubCol;
        pushTri({-halfW * 0.92f, 0.0f, 0.0f}, l0, l1, {-1.0f, 0.0f, 0.0f}, spokeCol);
        pushTri({ halfW * 0.92f, 0.0f, 0.0f}, r1, r0, { 1.0f, 0.0f, 0.0f}, spokeCol);
    }
    return mesh;
}

SubMesh buildShadowSubMesh(const Aabb& bodyBounds) {
    SubMesh sm;
    sm.textureIndex = -1;
    sm.semiTransparent = true;
    const float hx = bodyBounds.valid() ? std::max(0.75f, bodyBounds.size().x * 0.48f) : 0.88f;
    const float minZ = bodyBounds.valid() ? bodyBounds.min.z * 0.96f : -2.1f;
    const float maxZ = bodyBounds.valid() ? bodyBounds.max.z * 0.96f : 2.1f;
    const float y = bodyBounds.valid() ? (bodyBounds.min.y + 0.015f) : 0.015f;
    const ColorRgba8 col{12, 12, 14, 160};
    const Vec3 up{0.0f, 1.0f, 0.0f};
    sm.vertices = {
        {{-hx, y, maxZ}, up, {0.0f, 0.0f}, col, 0.0f},
        {{ hx, y, maxZ}, up, {1.0f, 0.0f}, col, 0.0f},
        {{ hx, y, minZ}, up, {1.0f, 1.0f}, col, 0.0f},
        {{-hx, y, minZ}, up, {0.0f, 1.0f}, col, 0.0f},
    };
    sm.indices = {0, 1, 2, 0, 2, 3};
    return sm;
}

void computeCockpitAndHoodBounds(const std::vector<Vec3>& lod0Verts, CarModel& car) {
    if (lod0Verts.empty()) {
        return;
    }

    Aabb body;
    for (const auto& v : lod0Verts) {
        body.expand(v);
    }
    car.bodyBounds = body;

    const float lenZ = std::max(1.5f, body.size().z);
    const float heightY = std::max(0.8f, body.size().y);
    const float halfW = std::max(0.7f, body.size().x * 0.5f);

    // Front half in OpenXR is [body.min.z, body.min.z + 0.42 * lenZ].
    const float frontZoneEndZ = body.min.z + lenZ * 0.42f;
    float hoodTopY = body.min.y + heightY * 0.60f;
    float maxHoodCandidateY = body.min.y;
    for (const auto& v : lod0Verts) {
        if (v.z <= frontZoneEndZ && v.y < body.min.y + heightY * 0.80f) {
            maxHoodCandidateY = std::max(maxHoodCandidateY, v.y);
        }
    }
    if (maxHoodCandidateY > body.min.y + heightY * 0.40f) {
        const float hoodLo = body.min.y + 0.48f;
        const float hoodHi = std::max(hoodLo, body.max.y - 0.30f);
        hoodTopY = std::clamp(maxHoodCandidateY, hoodLo, hoodHi);
    }

    // Estimate windshield base (cowl) where vertices first rise notably above hoodTopY.
    float cowlZ = body.min.z + lenZ * 0.34f;
    float earliestAboveHood = body.max.z;
    for (const auto& v : lod0Verts) {
        if (v.y > hoodTopY + 0.14f && std::abs(v.x) < halfW * 0.72f) {
            earliestAboveHood = std::min(earliestAboveHood, v.z);
        }
    }
    if (earliestAboveHood < body.min.z + lenZ * 0.60f &&
        earliestAboveHood > body.min.z + lenZ * 0.16f) {
        cowlZ = earliestAboveHood;
    }

    car.hoodBounds.min = {-halfW * 0.86f, body.min.y + 0.18f, body.min.z};
    car.hoodBounds.max = { halfW * 0.86f, hoodTopY, cowlZ};

    // Cabin spans from cowlZ back toward C-pillar (~78% of body length).
    const float cabinBackZ = std::max(cowlZ + 0.90f, body.min.z + lenZ * 0.78f);
    car.cabinBounds.min = {-halfW * 0.80f, body.min.y + 0.34f, cowlZ - 0.05f};
    car.cabinBounds.max = { halfW * 0.80f, body.max.y, cabinBackZ};

    const float eyeX = -std::clamp(halfW * 0.36f, 0.26f, 0.36f);
    const float eyeLoY = hoodTopY + 0.24f;
    const float eyeHiY = std::max(eyeLoY, body.max.y - 0.10f);
    const float eyeY = std::clamp(body.max.y - 0.16f, eyeLoY, eyeHiY);
    const float eyeLoZ = cowlZ + 0.50f;
    const float eyeHiZ = std::max(eyeLoZ, cabinBackZ - 0.20f);
    const float eyeZ = std::clamp(cowlZ + 0.62f, eyeLoZ, eyeHiZ);
    car.driverEyeLocal = {eyeX, eyeY, eyeZ};
    car.steeringWheelLocal = {eyeX, eyeY - 0.21f, eyeZ - 0.38f};
    car.mirrorLocal = {0.0f, body.max.y - 0.08f, cowlZ + 0.16f};
}

}  // namespace

bool CarLoader::enumerateCars(const DiscReader& disc, std::vector<CarSpecInfo>& outCars) const {
    outCars.clear();
    if (!disc.isOpen()) {
        return false;
    }

    disc_internal::SystemDat sys;
    if (!disc_internal::loadSystemDat(disc, sys)) {
        return false;
    }

    std::vector<disc_internal::CarInfEntry> carInf;
    disc_internal::loadCarInfEntries(disc, sys, carInf);

    GtArcHeader arc;
    uint32_t baseLba = 0;
    if (!disc.openArchive("CAR.DAT", arc, baseLba)) {
        return false;
    }

    const size_t carCount = sys.cars.empty() ? (arc.count / 4u) : sys.cars.size();
    outCars.resize(carCount);
    for (size_t i = 0; i < carCount; ++i) {
        const auto& sysCar = (i < sys.cars.size())
            ? sys.cars[i]
            : disc_internal::SystemCarCodeEntry{"car", "Car", {}};
        const auto* inf = findCarInfMatch(sysCar.code, carInf);
        fillCarSpecFromDb(static_cast<uint16_t>(i), sysCar, inf, false, outCars[i]);
    }
    return !outCars.empty();
}

bool CarLoader::loadCarTexture(const DiscReader& disc,
                               uint16_t carId,
                               uint8_t colorIndex,
                               RgbaTexture& outTex,
                               bool racingMod) const {
    outTex = RgbaTexture{};
    if (!disc.isOpen()) {
        return false;
    }

    disc_internal::SystemDat sys;
    uint32_t carBase = 0;
    if (racingMod && disc_internal::loadSystemDat(disc, sys)) {
        carBase = static_cast<uint32_t>(sys.cars.size());
    }

    GtArcHeader arc;
    uint32_t baseLba = 0;
    if (!disc.openArchive("CAR.DAT", arc, baseLba)) {
        return false;
    }

    uint32_t entryIdx = (static_cast<uint32_t>(carId) + carBase) * 2u;
    if (entryIdx >= arc.count || arc.entries[entryIdx].size == 0) {
        entryIdx = static_cast<uint32_t>(carId) * 2u;
    }
    std::vector<uint8_t> texBuf;
    if (!disc.readArchiveEntry(baseLba, arc, entryIdx, texBuf)) {
        return false;
    }
    return disc_internal::decodeCarTexAtlasRgba(texBuf, colorIndex, outTex);
}

bool CarLoader::loadCar(const DiscReader& disc,
                        uint16_t carId,
                        uint8_t colorIndex,
                        CarModel& outCar,
                        bool racingMod) const {
    outCar = CarModel{};
    if (!disc.isOpen()) {
        return false;
    }

    disc_internal::SystemDat sys;
    const bool hasSys = disc_internal::loadSystemDat(disc, sys);

    GtArcHeader arc;
    uint32_t baseLba = 0;
    if (!disc.openArchive("CAR.DAT", arc, baseLba)) {
        return false;
    }

    const uint32_t carcodeCount = hasSys ? static_cast<uint32_t>(sys.cars.size()) : (arc.count / 4u);
    if (carId >= carcodeCount) {
        return false;
    }

    uint32_t pairIndex = static_cast<uint32_t>(carId) + (racingMod ? carcodeCount : 0u);
    if (pairIndex * 2u + 1u >= arc.count ||
        arc.entries[pairIndex * 2u].size == 0 ||
        arc.entries[pairIndex * 2u + 1u].size == 0) {
        pairIndex = carId;
    }

    std::vector<uint8_t> texData;
    std::vector<uint8_t> modelData;
    if (!disc.readArchiveEntry(baseLba, arc, pairIndex * 2u, texData) ||
        !disc.readArchiveEntry(baseLba, arc, pairIndex * 2u + 1u, modelData)) {
        return false;
    }

    outCar.carId = carId;
    outCar.colorIndex = colorIndex;

    // Populate CarSpecInfo
    std::vector<disc_internal::CarInfEntry> carInf;
    if (hasSys) {
        disc_internal::loadCarInfEntries(disc, sys, carInf);
        const auto& sysCar = sys.cars[carId];
        fillCarSpecFromDb(carId, sysCar, findCarInfMatch(sysCar.code, carInf), racingMod, outCar.spec);
    }

    // Decode texture atlas and extract paint colors from CLUTs.
    RgbaTexture atlas;
    if (disc_internal::decodeCarTexAtlasRgba(texData, colorIndex, atlas)) {
        outCar.textures.push_back(std::move(atlas));
    }
    constexpr size_t kClutBase = 0x8060;
    constexpr size_t kClutStride = 0x200;
    if (texData.size() >= kClutBase + kClutStride) {
        const size_t clutCount = (texData.size() - kClutBase) / kClutStride;
        outCar.spec.numColors = static_cast<uint8_t>(std::min<size_t>(255, clutCount));
        outCar.spec.paintColors.clear();
        for (size_t c = 0; c < clutCount; ++c) {
            // Sample body paint color from sub-palette (0, 2) / color 1.
            const uint8_t* pal = texData.data() + kClutBase + c * kClutStride + (2 * 16 + 1) * 2;
            outCar.spec.paintColors.push_back(
                disc_internal::ps1Bgr555ToRgba(disc_internal::readU16Le(pal)));
        }
    }

    // Parse ModelSet header (matching src/GTOS/model_set_relocate.c and car_display_render.c).
    if (modelData.size() < 0x40) {
        return false;
    }
    for (int w = 0; w < 4; ++w) {
        const size_t wOff = 0x10u + static_cast<size_t>(w) * 8u;
        const float wx = static_cast<float>(disc_internal::readS16Le(modelData.data() + wOff + 0)) / kQ12Scale;
        const float wy = static_cast<float>(disc_internal::readS16Le(modelData.data() + wOff + 2)) / kQ12Scale;
        const float wz = static_cast<float>(disc_internal::readS16Le(modelData.data() + wOff + 4)) / kQ12Scale;
        outCar.wheelOffsets[static_cast<size_t>(w)] = {wx, wy, -wz};
    }

    const float frontW = static_cast<float>(disc_internal::readS16Le(modelData.data() + 0x30)) / kQ12Scale;
    const float frontR = static_cast<float>(disc_internal::readS16Le(modelData.data() + 0x32)) / kQ12Scale;
    const float rearW = static_cast<float>(disc_internal::readS16Le(modelData.data() + 0x34)) / kQ12Scale;
    const float rearR = static_cast<float>(disc_internal::readS16Le(modelData.data() + 0x36)) / kQ12Scale;
    if (frontR > 0.05f && rearR > 0.05f) {
        outCar.wheelRadii = {frontR, frontR, rearR, rearR};
        outCar.wheelWidths = {
            std::max(0.10f, frontW), std::max(0.10f, frontW),
            std::max(0.10f, rearW), std::max(0.10f, rearW)
        };
        outCar.spec.wheelRadiusF = frontR;
        outCar.spec.wheelRadiusR = rearR;
    }

    const uint16_t lodCount = disc_internal::readU16Le(modelData.data() + 0x3C);
    if (lodCount == 0 || 0x40u + static_cast<size_t>(lodCount) * 8u > modelData.size()) {
        return false;
    }

    std::vector<float> lodDistances(lodCount);
    for (uint16_t l = 0; l < lodCount; ++l) {
        const int32_t distRaw = disc_internal::readS32Le(modelData.data() + 0x40u + static_cast<size_t>(l) * 8u);
        lodDistances[l] = static_cast<float>(std::max(0, distRaw)) / kQ16Scale;
    }

    static constexpr std::array<uint32_t, 8> kPrimStrides = {16, 16, 24, 28, 28, 28, 36, 40};
    size_t pos = 0x40u + static_cast<size_t>(lodCount) * 8u;
    std::vector<Vec3> lod0Verts;

    outCar.bodyLods.reserve(lodCount);
    for (uint16_t l = 0; l < lodCount; ++l) {
        if (pos + 0x50u > modelData.size()) {
            break;
        }
        const uint8_t* mh = modelData.data() + pos;
        const uint16_t vertCount = disc_internal::readU16Le(mh + 0x28);
        const uint16_t normalCount = disc_internal::readU16Le(mh + 0x2A);
        std::array<uint16_t, 8> primCounts{};
        for (int g = 0; g < 8; ++g) {
            primCounts[static_cast<size_t>(g)] = disc_internal::readU16Le(mh + 0x2C + static_cast<size_t>(g) * 2u);
        }
        const int16_t shift = disc_internal::readS16Le(mh + 0x4C);
        const float vertScale = std::ldexp(1.0f, static_cast<int>(shift) - 28);

        size_t vOff = pos + 0x50u;
        size_t nOff = vOff + static_cast<size_t>(vertCount) * 8u;
        size_t pOff = nOff + static_cast<size_t>(normalCount) * 8u;
        if (pOff > modelData.size()) {
            break;
        }

        std::vector<Vec3> verts(vertCount);
        for (uint16_t vi = 0; vi < vertCount; ++vi) {
            const uint8_t* vp = modelData.data() + vOff + static_cast<size_t>(vi) * 8u;
            const float gx = static_cast<float>(disc_internal::readS16Le(vp + 0)) * vertScale;
            const float gy = static_cast<float>(disc_internal::readS16Le(vp + 2)) * vertScale;
            const float gz = static_cast<float>(disc_internal::readS16Le(vp + 4)) * vertScale;
            verts[vi] = {gx, gy, -gz};
        }
        if (l == 0) {
            lod0Verts = verts;
        }

        std::vector<Vec3> normals(normalCount);
        for (uint16_t ni = 0; ni < normalCount; ++ni) {
            const uint8_t* np = modelData.data() + nOff + static_cast<size_t>(ni) * 8u;
            const float nx = static_cast<float>(disc_internal::readS16Le(np + 0)) / kQ12Scale;
            const float ny = static_cast<float>(disc_internal::readS16Le(np + 2)) / kQ12Scale;
            const float nz = static_cast<float>(disc_internal::readS16Le(np + 4)) / kQ12Scale;
            normals[ni] = Vec3{nx, ny, -nz}.normalized();
        }

        MeshLod lod;
        lod.switchDistanceMeters = lodDistances[l];
        for (const auto& v : verts) {
            lod.bounds.expand(v);
        }

        // Bucket polygons by (textured, semiTransparent, envMapped).
        struct BucketKey {
            bool textured;
            bool semiTransparent;
            bool envMapped;
            bool operator==(const BucketKey& o) const = default;
        };
        struct BucketHash {
            size_t operator()(const BucketKey& k) const {
                return (static_cast<size_t>(k.textured) << 2) |
                       (static_cast<size_t>(k.semiTransparent) << 1) |
                       static_cast<size_t>(k.envMapped);
            }
        };
        std::unordered_map<BucketKey, SubMesh, BucketHash> buckets;

        auto getBucket = [&](bool textured, bool semiTrans, bool envMap) -> SubMesh& {
            BucketKey key{textured, semiTrans, envMap};
            auto it = buckets.find(key);
            if (it == buckets.end()) {
                SubMesh sm;
                sm.textureIndex = (textured && !outCar.textures.empty()) ? 0 : -1;
                sm.semiTransparent = semiTrans;
                sm.envMapped = envMap;
                it = buckets.emplace(key, std::move(sm)).first;
            }
            return it->second;
        };

        auto emitTri = [&](SubMesh& sm,
                           const Vec3& p0, const Vec3& p1, const Vec3& p2,
                           const Vec3& n0, const Vec3& n1, const Vec3& n2,
                           const Vec2& uv0, const Vec2& uv1, const Vec2& uv2,
                           ColorRgba8 c0, ColorRgba8 c1, ColorRgba8 c2,
                           float envW, bool twoSided) {
            const uint32_t base = static_cast<uint32_t>(sm.vertices.size());
            sm.vertices.push_back(Vertex{p0, n0, uv0, c0, envW});
            sm.vertices.push_back(Vertex{p1, n1, uv1, c1, envW});
            sm.vertices.push_back(Vertex{p2, n2, uv2, c2, envW});
            sm.indices.push_back(base + 0);
            sm.indices.push_back(base + 1);
            sm.indices.push_back(base + 2);
            if (twoSided) {
                sm.indices.push_back(base + 0);
                sm.indices.push_back(base + 2);
                sm.indices.push_back(base + 1);
            }
        };

        auto getVert = [&](uint32_t idx) -> Vec3 {
            return (idx < verts.size()) ? verts[idx] : Vec3{};
        };
        auto getNorm = [&](uint32_t idx, const Vec3& fallback) -> Vec3 {
            if (idx < normals.size() && normals[idx].lengthSq() > 1e-4f) {
                return normals[idx];
            }
            return fallback;
        };

        for (int g = 0; g < 8; ++g) {
            const uint16_t cnt = primCounts[static_cast<size_t>(g)];
            const uint32_t stride = kPrimStrides[static_cast<size_t>(g)];
            if (pOff + static_cast<size_t>(cnt) * stride > modelData.size()) {
                break;
            }
            const bool isQuad = (g & 1) != 0;
            const bool isGouraud = (g == 2 || g == 3 || g == 6 || g == 7);
            const bool isTextured = (g >= 4);

            for (uint16_t pi = 0; pi < cnt; ++pi) {
                const uint8_t* rec = modelData.data() + pOff + static_cast<size_t>(pi) * stride;
                const uint32_t w0 = disc_internal::readU32Le(rec + 0);
                const uint32_t w1 = disc_internal::readU32Le(rec + 4);
                const uint32_t w2 = disc_internal::readU32Le(rec + 8);
                const uint32_t rgb0Word = disc_internal::readU32Le(rec + 12);

                const bool twoSided = (w0 & 0x80000000u) == 0u;
                const bool envMap = (w0 & 0x08000000u) != 0u;
                const bool semiTrans = (rgb0Word & 0x02000000u) != 0u;

                const uint32_t i0 = w0 & 0x1FFu;
                const uint32_t i1 = (w0 >> 9) & 0x1FFu;
                const uint32_t i2 = (w0 >> 18) & 0x1FFu;
                const uint32_t i3 = w1 & 0x1FFu;

                const Vec3 p0 = getVert(i0);
                const Vec3 p1 = getVert(i1);
                const Vec3 p2 = getVert(i2);
                const Vec3 p3 = isQuad ? getVert(i3) : Vec3{};

                Vec3 faceN = (p1 - p0).cross(p2 - p0).normalized();
                if (faceN.lengthSq() < 1e-6f) {
                    faceN = {0.0f, 1.0f, 0.0f};
                }

                const Vec3 n0 = getNorm((w1 >> 9) & 0x3FFu, faceN);
                const Vec3 n1 = getNorm((w1 >> 19) & 0x3FFu, faceN);
                const Vec3 n2 = getNorm(w2 & 0x3FFu, faceN);
                const Vec3 n3 = isQuad ? getNorm((w2 >> 10) & 0x3FFu, faceN) : faceN;

                ColorRgba8 c0 = decodeUnlitRgb(rgb0Word, isTextured);
                ColorRgba8 c1 = c0;
                ColorRgba8 c2 = c0;
                ColorRgba8 c3 = c0;
                Vec2 uv0{}, uv1{}, uv2{}, uv3{};

                if (!isTextured && isGouraud) {
                    c1 = decodeUnlitRgb(disc_internal::readU32Le(rec + 16), false);
                    c2 = decodeUnlitRgb(disc_internal::readU32Le(rec + 20), false);
                    if (isQuad) {
                        c3 = decodeUnlitRgb(disc_internal::readU32Le(rec + 24), false);
                    }
                } else if (isTextured) {
                    const uint32_t uw0 = disc_internal::readU32Le(rec + 16);
                    const uint32_t uw1 = disc_internal::readU32Le(rec + 20);
                    const uint32_t uw23 = disc_internal::readU32Le(rec + 24);
                    const uint16_t subClutHi = static_cast<uint16_t>(uw0 >> 16);
                    uv0 = decodeCarAtlasUv(uw0, subClutHi);
                    uv1 = decodeCarAtlasUv(uw1, subClutHi);
                    uv2 = decodeCarAtlasUv(uw23 & 0xFFFFu, subClutHi);
                    if (isQuad) {
                        uv3 = decodeCarAtlasUv((uw23 >> 16) & 0xFFFFu, subClutHi);
                    }
                    if (isGouraud) {
                        c1 = decodeUnlitRgb(disc_internal::readU32Le(rec + 28), true);
                        c2 = decodeUnlitRgb(disc_internal::readU32Le(rec + 32), true);
                        if (isQuad) {
                            c3 = decodeUnlitRgb(disc_internal::readU32Le(rec + 36), true);
                        }
                    }
                }

                SubMesh& sm = getBucket(isTextured, semiTrans, envMap);
                const float envW = envMap ? 1.0f : 0.0f;
                emitTri(sm, p0, p1, p2, n0, n1, n2, uv0, uv1, uv2, c0, c1, c2, envW, twoSided);
                if (isQuad) {
                    emitTri(sm, p0, p2, p3, n0, n2, n3, uv0, uv2, uv3, c0, c2, c3, envW, twoSided);
                }
            }
            pOff += static_cast<size_t>(cnt) * stride;
        }

        // Keep opaque submeshes first, semi-transparent last.
        for (auto& [key, sm] : buckets) {
            if (!key.semiTransparent && !sm.indices.empty()) {
                lod.submeshes.push_back(std::move(sm));
            }
        }
        for (auto& [key, sm] : buckets) {
            if (key.semiTransparent && !sm.indices.empty()) {
                lod.submeshes.push_back(std::move(sm));
            }
        }

        outCar.bodyLods.push_back(std::move(lod));
        pos = pOff;
    }

    if (outCar.bodyLods.empty()) {
        return false;
    }

    computeCockpitAndHoodBounds(lod0Verts, outCar);
    if (outCar.bodyBounds.valid()) {
        outCar.spec.widthMeters = std::clamp(outCar.bodyBounds.size().x, 1.2f, 2.3f);
        outCar.spec.heightMeters = std::clamp(outCar.bodyBounds.size().y, 0.9f, 1.8f);
        outCar.spec.frontLenMeters = std::clamp(-outCar.bodyBounds.min.z, 1.3f, 2.7f);
        outCar.spec.rearLenMeters = std::clamp(outCar.bodyBounds.max.z, 1.3f, 2.7f);
    }

    outCar.wheelLods.push_back(buildWheelSubMesh(outCar.wheelRadii[0], outCar.wheelWidths[0], 16));
    outCar.wheelLods.push_back(buildWheelSubMesh(outCar.wheelRadii[0], outCar.wheelWidths[0], 10));
    outCar.shadowMesh = buildShadowSubMesh(outCar.bodyBounds);

    return true;
}

bool CarLoader::exportObj(const CarModel& car,
                          const std::string& objPath,
                          const std::string& ppmTexPath) {
    if (car.bodyLods.empty() || objPath.empty()) {
        return false;
    }

    std::ofstream obj(objPath);
    if (!obj.is_open()) {
        return false;
    }

    bool wroteTex = false;
    std::string mtlName;
    if (!ppmTexPath.empty() && !car.textures.empty() && car.textures[0].valid()) {
        if (disc_internal::writeRgbaAsPpm(car.textures[0], ppmTexPath)) {
            wroteTex = true;
            const std::filesystem::path objFs(objPath);
            const std::filesystem::path ppmFs(ppmTexPath);
            const std::filesystem::path mtlFs = std::filesystem::path(objPath).replace_extension(".mtl");
            mtlName = mtlFs.filename().string();

            std::ofstream mtl(mtlFs);
            if (mtl.is_open()) {
                mtl << "newmtl car_mat\n"
                    << "Ka 0.2 0.2 0.2\n"
                    << "Kd 1.0 1.0 1.0\n"
                    << "Ks 0.4 0.4 0.4\n"
                    << "Ns 64.0\n"
                    << "map_Kd " << ppmFs.filename().string() << "\n";
            }
            obj << "mtllib " << mtlName << "\n";
        }
    }

    obj << "# TurismoVR CAR.DAT export: id=" << car.carId << " (" << car.spec.name << ")\n";
    uint32_t vOffset = 1;

    auto writeSubMesh = [&](const std::string& groupName, const SubMesh& sm, const Vec3& offset) {
        if (sm.vertices.empty() || sm.indices.empty()) {
            return;
        }
        obj << "g " << groupName << "\n";
        if (wroteTex && sm.textureIndex >= 0) {
            obj << "usemtl car_mat\n";
        }
        for (const auto& v : sm.vertices) {
            obj << "v " << (v.pos.x + offset.x) << " " << (v.pos.y + offset.y) << " " << (v.pos.z + offset.z) << "\n";
            obj << "vt " << v.uv.x << " " << (1.0f - v.uv.y) << "\n";
            obj << "vn " << v.normal.x << " " << v.normal.y << " " << v.normal.z << "\n";
        }
        for (size_t i = 0; i + 2 < sm.indices.size(); i += 3) {
            const uint32_t a = vOffset + sm.indices[i + 0];
            const uint32_t b = vOffset + sm.indices[i + 1];
            const uint32_t c = vOffset + sm.indices[i + 2];
            obj << "f " << a << "/" << a << "/" << a << " "
                << b << "/" << b << "/" << b << " "
                << c << "/" << c << "/" << c << "\n";
        }
        vOffset += static_cast<uint32_t>(sm.vertices.size());
    };

    for (size_t s = 0; s < car.bodyLods[0].submeshes.size(); ++s) {
        writeSubMesh("body_" + std::to_string(s), car.bodyLods[0].submeshes[s], {});
    }
    if (!car.wheelLods.empty()) {
        for (int w = 0; w < 4; ++w) {
            writeSubMesh("wheel_" + std::to_string(w),
                         car.wheelLods[0],
                         car.wheelOffsets[static_cast<size_t>(w)]);
        }
    }

    return obj.good();
}

}  // namespace turismo
