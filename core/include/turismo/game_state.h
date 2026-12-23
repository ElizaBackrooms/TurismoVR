#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "turismo/audio.h"
#include "turismo/car_loader.h"
#include "turismo/cockpit.h"
#include "turismo/course_loader.h"
#include "turismo/disc_reader.h"
#include "turismo/physics.h"
#include "turismo/renderer.h"
#include "turismo/types.h"
#include "turismo/vr_input.h"

namespace turismo {

enum class AppScreen : uint8_t {
    DiscLocator = 0,
    BootSplash = 1,
    TitleScreen = 2,
    MainMenu = 3,
    CarSelect = 4,
    CourseSelect = 5,
    Showroom = 6,
    ControlsTutorial = 7,
    OptionsMenu = 8,
    Loading = 9,
    RaceCountdown = 10,
    Racing = 11,
    PauseMenu = 12,
    RaceFinished = 13,
    CustomizeCar = 14,
    CustomizeCockpit = 15,
    MusicPlayer = 16
};

enum class GameMode : uint8_t {
    ArcadeRace = 0,
    TimeTrial = 1
};

struct GameConfig {
    std::vector<std::string> extraDiscPaths;
    uint16_t selectedCarId = 1;
    uint8_t selectedColorIndex = 0;
    uint16_t selectedCourseId = 0;
    GameMode mode = GameMode::ArcadeRace;
    uint8_t totalLaps = 3;
    uint8_t aiOpponentCount = 5;
    SteeringMode steeringMode = SteeringMode::DualBoth;
    ComfortSettings comfort;
    bool useMph = true;
    bool autoTransmission = true;
    float musicVolume = 0.7f;
    float sfxVolume = 0.9f;
    bool showFirstRaceHints = true;
    float virtualWheelSensitivity = 0.55f;
    bool stabilityControlEnabled = true;
    bool showRaceHud = true;
    CarCustomization playerCarCustom{};
    CockpitCustomization cockpitCustom{};
    std::string customDecalsDir;
    std::string customMusicDir;
    std::vector<std::string> extraMediaScanDirs;
    std::string settingsFilePath;
    uint32_t selectedMusicTrackIndex = 0;
    std::string selectedCustomMusicPath;
    bool demoAutopilotEnabled = false;
};

class GameSession {
public:
    bool initialize(const GameConfig& config = {});
    void shutdown();

    bool tryLoadDisc(const std::string& explicitPath = {});
    bool beginRaceLoad();
    bool startRace();
    void returnToMenu();

    // Advances menus, stepped loading, countdown, or fixed 60Hz physics + audio + VR input.
    void tick(float frameDtSec,
              const VrRawInput& vrInput,
              HapticPulse* outHaptics = nullptr,
              AudioEngine* audio = nullptr);

    // Populates RenderFrameInput with 90/120Hz interpolated car/wheel poses.
    void buildRenderFrame(RenderFrameInput& outFrame, Pose& outCameraAnchor) const;

    AppScreen screen() const { return screen_; }
    bool isInRaceOverlayScreen() const;
    const Pose& lastCameraAnchor() const { return lastCameraAnchor_; }
    bool isDiscReady() const { return disc_.isOpen(); }
    const std::string& discStatusMessage() const { return discStatusMessage_; }

    const GameConfig& config() const { return config_; }
    GameConfig& configMutable() { return config_; }

    void resetMenuWindowTransform();
    void refreshCustomMedia(bool includeDeviceDownloads = false);

    bool saveSettings() const;
    bool loadSettings();

    void onExternalDecalImported(const std::string& path);
    void onExternalMusicImported(const std::string& path);

    void setDemoAutopilot(bool enabled);
    bool isDemoAutopilotActive() const { return demoAutopilotActive_; }
    bool isDemoAutopilotComplete() const { return demoCompleted_; }
    Pose demoHeadPose() const { return demoHeadPose_; }
    const std::string& demoChapterName() const { return demoChapterName_; }

    std::function<void()> onRequestPickDecalImage;
    std::function<void()> onRequestPickMusicFile;

    const VrMenuPanelState& menuPanel() const { return menuPanel_; }
    const std::vector<MusicTrackInfo>& musicTracks() const { return musicTracks_; }
    const std::vector<std::string>& customDecalFiles() const { return customDecalFiles_; }
    const PhysicsWorld& physics() const { return physics_; }
    const VrInputProcessor& vrInput() const { return vrInput_; }
    const CockpitConfig& cockpitConfig() const { return cockpitCfg_; }
    const CockpitTelemetry& cockpitTelemetry() const { return cockpitTelemetry_; }
    const std::vector<CarSpecInfo>& availableCars() const { return availableCars_; }
    const std::vector<CourseSummary>& availableCourses() const { return availableCourses_; }
    const CarModel& playerCarModel() const { return playerCarModel_; }
    const std::vector<CarModel>& aiCarModels() const { return aiCarModels_; }
    const CourseModel& activeCourseModel() const { return activeCourse_; }
    const RgbaTexture& bootSplashTexture() const { return bootSplash_; }

private:
    void rebuildMenuPanel();
    void handleMenuInput(const VrRawInput& vrInput);
    void activateMenuItem(int index);
    void stepMenuItemHorizontal(int index, int dir);
    void selectAdjacentMusicTrack(int delta);
    void updateCockpitTelemetry(const CarPhysicsState& playerState);
    void updateCharmPendulum(float dt, float latAccelMps2, float lonAccelMps2);
    void triggerCharmImpulse(float rollVelRad = 2.4f, float pitchVelRad = 1.1f);
    bool isDrivableCarId(uint16_t carId) const;
    uint16_t pickDefaultDrivableCarId() const;
    void sanitizeSelectedCarId();
    void ensureTitleSculptureLoaded();
    void ensureShowroomCarLoaded();
    void ensurePreviewCockpitCarLoaded();
    void advanceRaceLoadStep();
    void finalizeRaceSetup(bool enterCountdown);
    void advanceDemoAutopilot(float dtSec, AudioEngine* audio);
    void applyMenuWindowTransform();
    void updateWindowDragAndResize(const HandState& ptrHand, bool trigDown, bool trigEdge);
    Pose computeBaseMenuPose() const;

    GameConfig config_;
    AppScreen screen_ = AppScreen::DiscLocator;
    std::string discStatusMessage_;

    DiscReader disc_;
    CarLoader carLoader_;
    CourseLoader courseLoader_;
    PhysicsWorld physics_;
    VrInputProcessor vrInput_;

    std::vector<CarSpecInfo> availableCars_;
    std::vector<CourseSummary> availableCourses_;
    std::vector<MusicTrackInfo> musicTracks_;
    std::vector<std::string> customDecalFiles_;

    CourseModel activeCourse_;
    CarModel playerCarModel_;
    CarModel showroomCarModel_;
    CarModel titleSculptureModel_;
    std::vector<CarModel> aiCarModels_;
    std::vector<CarSpecInfo> raceCarSpecs_;
    RgbaTexture bootSplash_;
    RgbaTexture titleBackdrop_;
    RgbaTexture titleLogo_;

    CockpitConfig cockpitCfg_;
    CockpitTelemetry cockpitTelemetry_;
    VrMenuPanelState menuPanel_;

    float physicsAccumulatorSec_ = 0.0f;
    float interpolationAlpha_ = 1.0f;
    float bootSplashTimerSec_ = 0.0f;
    float countdownSec_ = 0.0f;
    float controlsHintTimerSec_ = 0.0f;
    float showroomYawRad_ = 0.0f;
    float lastThrottle_ = 0.0f;
    float lastBrake_ = 0.0f;
    float prevFwdSpeedMps_ = 0.0f;
    float prevLatSpeedMps_ = 0.0f;
    float charmRollVelRad_ = 0.0f;
    float charmPitchVelRad_ = 0.0f;
    Vec3 gForceEyeOffset_{};
    bool showroomSpinEnabled_ = true;
    bool titleSculptureLoaded_ = false;
    uint16_t loadedShowroomCarId_ = 0xFFFF;
    uint8_t loadedShowroomColor_ = 0xFF;
    uint16_t loadedCockpitPreviewCarId_ = 0xFFFF;
    uint8_t loadedCockpitPreviewColor_ = 0xFF;
    uint8_t loadStage_ = 0;
    uint8_t loadAiIndex_ = 0;

    int8_t prevPlayerGear_ = 1;
    bool prevTriggerPressed_ = false;
    bool prevStickUp_ = false;
    bool prevStickDown_ = false;
    bool prevStickLeft_ = false;
    bool prevStickRight_ = false;
    bool prevMenuBtn_ = false;
    bool prevPrimaryBtn_ = false;
    bool prevSecondaryBtn_ = false;
    bool prevStickClick_ = false;
    bool prevPauseToggleBtn_ = false;
    bool raceAudioLoaded_ = false;
    bool menuMusicStarted_ = false;
    bool musicAutoAdvance_ = true;
    bool hasActiveRace_ = false;
    bool needsAutoRecenter_ = false;
    int menuScrollOffset_ = 0;
    int musicLibraryPage_ = 0;
    AppScreen returnScreen_ = AppScreen::MainMenu;
    AppScreen musicReturnScreen_ = AppScreen::TitleScreen;
    Pose lastCameraAnchor_{};
    Pose lastHeadPose_{};
    bool musicSelectionDirty_ = false;
    bool musicPauseRequested_ = false;
    bool musicPauseToggleDirty_ = false;
    Pose dragStartAimPose_{};
    Vec3 dragStartOffset_{};
    float dragStartYaw_ = 0.0f;
    float dragStartPitch_ = 0.0f;
    Vec2 resizeStartUv_{0.5f, 0.5f};
    float resizeStartScale_ = 1.0f;
    bool demoAutopilotActive_ = false;
    bool demoCompleted_ = false;
    float demoTimeSec_ = 0.0f;
    int demoLastStepId_ = -1;
    Pose demoHeadPose_{};
    std::string demoChapterName_;
};

}  // namespace turismo
