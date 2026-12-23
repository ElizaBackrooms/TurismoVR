#pragma once

#include <cstdint>

#include "turismo/car_loader.h"
#include "turismo/types.h"

namespace turismo {

enum class SteeringWheelStyle : uint8_t {
    StockJdm = 0,
    DeepDish3Spoke,
    CarbonGt3,
    VintageWood,
    DriftSuede,
    GtYoke
};

enum class GloveStyle : uint8_t {
    ClassicRedBlack = 0,
    CarbonPro,
    RetroTanLeather,
    GtBlueWhite,
    NeonTrack,
    StealthBlack
};

enum class SwitchPanelStyle : uint8_t {
    Stock = 0,
    CarbonToggle,
    RallyBreaker,
    NeonCyber
};

enum class ShiftKnobStyle : uint8_t {
    Stock = 0,
    TitaniumBall,
    KatanaHilt,
    CarbonPistol
};

enum class DashTrimStyle : uint8_t {
    Stock = 0,
    CarbonFiber,
    AlcantaraRed,
    BrushedAlu,
    ClassicWood
};

enum class MirrorCharmStyle : uint8_t {
    None = 0,
    RedTsurikawa = 1,
    HeartTsurikawa = 2,
    StarTsurikawa = 3,
    FuzzyDiceWhite = 4,
    FuzzyDiceRed = 5,
    PineTreeGreen = 6,
    BlackIceTree = 7,
    GoldenManekiNeko = 8,
    RedDaruma = 9,
    OmamoriAmulet = 10,
    MiniTurbo = 11,
    NosBottle = 12,
    MiniTe37Rim = 13,
    BoxingGloves = 14,
    EightBall = 15,
    DiscoBall = 16,
    RacerDuck = 17,
    CyberGhost = 18,
    ShibaInu = 19,
    KoiTassel = 20
};

inline constexpr uint8_t kMirrorCharmStyleCount = 21;  // 0..20 inclusive

inline constexpr const char* mirrorCharmStyleName(MirrorCharmStyle style) {
    switch (style) {
        case MirrorCharmStyle::None: return "None";
        case MirrorCharmStyle::RedTsurikawa: return "Red JDM Tsurikawa Ring";
        case MirrorCharmStyle::HeartTsurikawa: return "Pink Heart Tsurikawa";
        case MirrorCharmStyle::StarTsurikawa: return "Yellow Star Tsurikawa";
        case MirrorCharmStyle::FuzzyDiceWhite: return "White Fuzzy Dice";
        case MirrorCharmStyle::FuzzyDiceRed: return "Red Fuzzy Dice";
        case MirrorCharmStyle::PineTreeGreen: return "Classic Green Pine Tree";
        case MirrorCharmStyle::BlackIceTree: return "Black Ice Air Freshener";
        case MirrorCharmStyle::GoldenManekiNeko: return "Golden Maneki-Neko Cat";
        case MirrorCharmStyle::RedDaruma: return "Lucky Red Daruma";
        case MirrorCharmStyle::OmamoriAmulet: return "JDM Omamori Amulet";
        case MirrorCharmStyle::MiniTurbo: return "Chrome Mini Turbocharger";
        case MirrorCharmStyle::NosBottle: return "Blue Mini NOS Bottle";
        case MirrorCharmStyle::MiniTe37Rim: return "Bronze Mini TE37 Rim";
        case MirrorCharmStyle::BoxingGloves: return "Red Mini Boxing Gloves";
        case MirrorCharmStyle::EightBall: return "Magic #8 Billiard Ball";
        case MirrorCharmStyle::DiscoBall: return "Silver Mirror Disco Ball";
        case MirrorCharmStyle::RacerDuck: return "Racing Helmet Rubber Duck";
        case MirrorCharmStyle::CyberGhost: return "Glowing Cyan Cyber Ghost";
        case MirrorCharmStyle::ShibaInu: return "Cute Shiba Inu Co-Pilot";
        case MirrorCharmStyle::KoiTassel: return "Crimson & Gold Koi Tassel";
    }
    return "None";
}

struct CockpitCustomization {
    SteeringWheelStyle wheelStyle = SteeringWheelStyle::StockJdm;
    GloveStyle gloveStyle = GloveStyle::ClassicRedBlack;
    SwitchPanelStyle switchStyle = SwitchPanelStyle::Stock;
    ShiftKnobStyle shiftKnobStyle = ShiftKnobStyle::Stock;
    DashTrimStyle dashTrimStyle = DashTrimStyle::Stock;
    MirrorCharmStyle mirrorCharm = MirrorCharmStyle::RedTsurikawa;
    bool accMirrorCharm = true;
    bool accDashMascot = false;
    bool accBoostPod = false;
    bool accTurboTimer = false;
};

struct CockpitConfig {
    Vec3 driverEyeLocal{-0.33f, 1.08f, 0.15f};
    Vec3 steeringWheelHubLocal{-0.33f, 0.88f, -0.25f};
    float steeringWheelRadius = 0.165f;
    float steeringWheelTiltRad = 0.35f;  // Tilted toward driver
    Vec3 mirrorLocal{0.0f, 1.24f, -0.35f};
    Vec2 mirrorSizeMeters{0.22f, 0.065f};
    Aabb hoodBounds;
    Aabb cabinBounds;
};

struct CockpitTelemetry {
    float speedKmh = 0.0f;
    float speedMph = 0.0f;
    float rpm = 900.0f;
    float redlineRpm = 7000.0f;
    float maxRpm = 8500.0f;
    int8_t gear = 1;  // 0 = R, 1..6 = 1..6
    float steeringWheelAngleRad = 0.0f;
    bool wheelHighlighted = false;
    bool wheelGrabbed = false;
    double lapTimeSec = 0.0;
    double bestLapTimeSec = 0.0;
    int32_t currentLap = 1;
    int32_t totalLaps = 3;
    int32_t rank = 1;
    int32_t totalCars = 6;
    bool useMph = true;
    float throttle = 0.0f;
    float brake = 0.0f;
    bool leftHandVisible = false;
    bool rightHandVisible = false;
    bool leftHandGrabbed = false;
    bool rightHandGrabbed = false;
    Vec3 leftHandCarLocal{};
    Vec3 rightHandCarLocal{};
    float leftGrabRelAngle = 0.0f;
    float rightGrabRelAngle = 0.0f;
    float charmSwingRollRad = 0.0f;
    float charmSwingPitchRad = 0.0f;
};

struct CockpitMeshSet {
    SubMesh interiorShell;     // Dashboard, A-pillars, windshield frame, roof visor, console
    SubMesh steeringWheel;     // Hub, spokes, rim (rotated around hub by steeringWheelAngleRad)
    SubMesh mirrorHousing;
    SubMesh mirrorGlass;       // UV [0,1]x[0,1] quad displaying rear-view mirror FBO
    SubMesh gaugeClusterBase;
    SubMesh tachNeedle;
    SubMesh speedNeedle;
};

// Derives realistic eye/wheel/mirror/shell layout behind the car's real GT1 hood.
CockpitConfig buildCockpitConfig(const CarModel& car);

// Generates clean 3D cockpit meshes from CockpitConfig.
CockpitMeshSet buildCockpitMeshes(const CockpitConfig& cfg);

// Gauge needle angles in radians (0 = 12 o'clock, positive = clockwise).
float computeTachNeedleAngleRad(float rpm, float maxRpm);
float computeSpeedNeedleAngleRad(float speedValue, float maxScale = 280.0f);

}  // namespace turismo
