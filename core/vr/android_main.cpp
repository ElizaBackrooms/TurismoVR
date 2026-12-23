#ifndef TURISMO_HOST_BUILD

#include <android_native_app_glue.h>
#include <android/asset_manager.h>
#include <android/log.h>
#include <jni.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

#include "openxr_session.h"
#include "turismo/audio.h"
#include "turismo/cockpit.h"
#include "turismo/game_state.h"
#include "turismo/renderer.h"

namespace {

struct AppLifecycleState {
    bool resumed = false;
    bool hasWindow = false;
    bool destroyRequested = false;
};

void handleAppCmd(android_app* app, int32_t cmd) {
    auto* state = static_cast<AppLifecycleState*>(app->userData);
    switch (cmd) {
        case APP_CMD_RESUME:
            state->resumed = true;
            __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "Lifecycle: APP_CMD_RESUME");
            break;
        case APP_CMD_PAUSE:
            state->resumed = false;
            __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "Lifecycle: APP_CMD_PAUSE");
            break;
        case APP_CMD_INIT_WINDOW:
            state->hasWindow = (app->window != nullptr);
            __android_log_print(
                ANDROID_LOG_INFO, "TurismoVR",
                "Lifecycle: APP_CMD_INIT_WINDOW hasWindow=%d", state->hasWindow ? 1 : 0);
            break;
        case APP_CMD_TERM_WINDOW:
            state->hasWindow = false;
            __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "Lifecycle: APP_CMD_TERM_WINDOW");
            break;
        case APP_CMD_DESTROY:
            state->destroyRequested = true;
            __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "Lifecycle: APP_CMD_DESTROY");
            break;
        default:
            break;
    }
}

const char* screenName(turismo::AppScreen s) {
    switch (s) {
        case turismo::AppScreen::DiscLocator: return "DiscLocator";
        case turismo::AppScreen::BootSplash: return "BootSplash";
        case turismo::AppScreen::TitleScreen: return "TitleScreen";
        case turismo::AppScreen::MainMenu: return "MainMenu";
        case turismo::AppScreen::CarSelect: return "CarSelect";
        case turismo::AppScreen::CourseSelect: return "CourseSelect";
        case turismo::AppScreen::Showroom: return "Showroom";
        case turismo::AppScreen::ControlsTutorial: return "ControlsTutorial";
        case turismo::AppScreen::OptionsMenu: return "OptionsMenu";
        case turismo::AppScreen::Loading: return "Loading";
        case turismo::AppScreen::RaceCountdown: return "RaceCountdown";
        case turismo::AppScreen::Racing: return "Racing";
        case turismo::AppScreen::PauseMenu: return "PauseMenu";
        case turismo::AppScreen::RaceFinished: return "RaceFinished";
        case turismo::AppScreen::CustomizeCar: return "CustomizeCar";
        case turismo::AppScreen::CustomizeCockpit: return "CustomizeCockpit";
        case turismo::AppScreen::MusicPlayer: return "MusicPlayer";
    }
    return "Unknown";
}

const char* surfaceName(turismo::SurfaceType s) {
    switch (s) {
        case turismo::SurfaceType::Asphalt: return "Asph";
        case turismo::SurfaceType::Curb: return "Curb";
        case turismo::SurfaceType::OffTrackDirt: return "Dirt";
        case turismo::SurfaceType::DeepGrass: return "Grass";
        case turismo::SurfaceType::Sand: return "Sand";
        case turismo::SurfaceType::OffTrackGravel: return "Grvl";
        case turismo::SurfaceType::OffTrackFlat: return "Flat";
        case turismo::SurfaceType::Apron: return "Apron";
    }
    return "?";
}

void logPendingGlErrors(const char* stage, double nowSec, double& lastLogSec) {
    GLenum err = glGetError();
    if (err == GL_NO_ERROR) {
        return;
    }
    const bool allowLog = (nowSec - lastLogSec) >= 0.5;
    int count = 0;
    while (err != GL_NO_ERROR && count < 8) {
        if (allowLog) {
            __android_log_print(
                ANDROID_LOG_ERROR, "TurismoGL",
                "GL error 0x%04X after %s", static_cast<unsigned>(err), stage);
        }
        err = glGetError();
        ++count;
    }
    if (allowLog) {
        lastLogSec = nowSec;
    }
}

turismo::Pose extractYawOrigin(const turismo::Pose& headPose) {
    const turismo::Vec3 fwd = headPose.orientation.rotate({0.0f, 0.0f, -1.0f});
    const float horizSq = fwd.x * fwd.x + fwd.z * fwd.z;
    const float yawRad = (horizSq > 1e-6f) ? std::atan2(-fwd.x, -fwd.z) : 0.0f;
    return {turismo::Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yawRad), headPose.position};
}

}  // namespace

void android_main(struct android_app* app) {
    AppLifecycleState lifecycle{};
    app->userData = &lifecycle;
    app->onAppCmd = handleAppCmd;

    turismo::OpenXrSession xrSession;
    turismo::GameSession gameSession;
    turismo::VrRenderer renderer;
    turismo::AudioEngine audioEngine;

    turismo::GameConfig cfg{};
    std::string extBaseDir = "/sdcard/Android/data/com.turismovr.app/files";
    if (app->activity && app->activity->externalDataPath) {
        extBaseDir = app->activity->externalDataPath;
        cfg.extraDiscPaths.push_back(extBaseDir + "/gt1.bin");
    }
    cfg.extraDiscPaths.push_back("/sdcard/Android/data/com.turismovr.app/files/gt1.bin");
    cfg.extraDiscPaths.push_back("/sdcard/TurismoVR/gt1.bin");
    cfg.customDecalsDir = extBaseDir + "/custom_decals";
    cfg.customMusicDir = extBaseDir + "/custom_music";
    cfg.settingsFilePath = extBaseDir + "/user_settings.cfg";
    {
        std::error_code ec;
        std::filesystem::create_directories(cfg.customDecalsDir, ec);
        std::filesystem::create_directories(cfg.customMusicDir, ec);
    }

    JNIEnv* jniEnv = nullptr;
    bool jniAttachedByUs = false;
    jclass activityClass = nullptr;
    jmethodID midOpenDecalPicker = nullptr;
    jmethodID midOpenMusicPicker = nullptr;
    jmethodID midPollDecal = nullptr;
    jmethodID midPollMusic = nullptr;
    jmethodID midIsDemoMode = nullptr;
    if (app->activity && app->activity->vm && app->activity->clazz) {
        const jint envStat = app->activity->vm->GetEnv(
            reinterpret_cast<void**>(&jniEnv), JNI_VERSION_1_6);
        if (envStat == JNI_EDETACHED) {
            if (app->activity->vm->AttachCurrentThread(&jniEnv, nullptr) == JNI_OK) {
                jniAttachedByUs = true;
            } else {
                jniEnv = nullptr;
            }
        }
        if (jniEnv != nullptr) {
            jclass localCls = jniEnv->GetObjectClass(app->activity->clazz);
            if (localCls != nullptr) {
                activityClass = static_cast<jclass>(jniEnv->NewGlobalRef(localCls));
                jniEnv->DeleteLocalRef(localCls);
            }
            if (activityClass != nullptr) {
                midOpenDecalPicker = jniEnv->GetMethodID(activityClass, "openCustomDecalPicker", "()V");
                midOpenMusicPicker = jniEnv->GetMethodID(activityClass, "openCustomMusicPicker", "()V");
                midPollDecal = jniEnv->GetMethodID(activityClass, "pollImportedDecalPath", "()Ljava/lang/String;");
                midPollMusic = jniEnv->GetMethodID(activityClass, "pollImportedMusicPath", "()Ljava/lang/String;");
                midIsDemoMode = jniEnv->GetMethodID(activityClass, "isDemoModeRequested", "()Z");
                if (jniEnv->ExceptionCheck()) {
                    jniEnv->ExceptionClear();
                }
            }
        }
    }

    auto pollJavaString = [&](jmethodID mid) -> std::string {
        if (jniEnv == nullptr || mid == nullptr || !app->activity || !app->activity->clazz) {
            return {};
        }
        auto jstr = static_cast<jstring>(jniEnv->CallObjectMethod(app->activity->clazz, mid));
        if (jniEnv->ExceptionCheck()) {
            jniEnv->ExceptionClear();
            return {};
        }
        if (jstr == nullptr) {
            return {};
        }
        const char* chars = jniEnv->GetStringUTFChars(jstr, nullptr);
        std::string result = chars ? std::string(chars) : std::string();
        if (chars != nullptr) {
            jniEnv->ReleaseStringUTFChars(jstr, chars);
        }
        jniEnv->DeleteLocalRef(jstr);
        return result;
    };

    gameSession.onRequestPickDecalImage = [&]() {
        if (jniEnv != nullptr && midOpenDecalPicker != nullptr && app->activity && app->activity->clazz) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoUI", "Launching Quest custom decal picker");
            jniEnv->CallVoidMethod(app->activity->clazz, midOpenDecalPicker);
            if (jniEnv->ExceptionCheck()) {
                jniEnv->ExceptionClear();
            }
        }
    };
    gameSession.onRequestPickMusicFile = [&]() {
        if (jniEnv != nullptr && midOpenMusicPicker != nullptr && app->activity && app->activity->clazz) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoUI", "Launching Quest custom music picker");
            jniEnv->CallVoidMethod(app->activity->clazz, midOpenMusicPicker);
            if (jniEnv->ExceptionCheck()) {
                jniEnv->ExceptionClear();
            }
        }
    };

    bool sessionInitialized = false;
    bool rendererInitialized = false;
    bool glbCockpitLoaded = false;
    bool glbCustomPartsLoaded = false;
    double prevTimeSec = 0.0;
    std::string uploadedCourseName;
    std::string appliedDecalPath;
    int appliedBuiltinDecal = -1;
    int appliedDecalNumber = -1;
    std::unordered_map<const turismo::CarModel*, uint32_t> uploadedCars;
    const turismo::CarModel* uploadedCockpitCar = nullptr;
    uint32_t uploadedCockpitCarKey = 0xFFFFFFFFu;

    using Clock = std::chrono::steady_clock;
    const auto appStartTime = Clock::now();
    uint64_t frameCounter = 0;
    uint32_t perfWindowFrames = 0;
    double perfCpuRenderMsSum = 0.0;
    double perfMaxFrameMs = 0.0;
    float perfMaxDtMs = 0.0f;
    auto perfWindowStart = appStartTime;
    double lastDriveLogSec = -10.0;
    double lastGlErrLogSec = -10.0;
    double lastSpikeLogSec = -10.0;
    double lastLoadLogSec = -10.0;
    std::array<double, 16> lastImpactLogSec{};
    lastImpactLogSec.fill(-10.0);

    {
        std::error_code demoEc;
        bool javaDemoMode = false;
        if (jniEnv != nullptr && midIsDemoMode != nullptr && app->activity && app->activity->clazz) {
            javaDemoMode = (jniEnv->CallBooleanMethod(app->activity->clazz, midIsDemoMode) == JNI_TRUE);
            if (jniEnv->ExceptionCheck()) {
                jniEnv->ExceptionClear();
                javaDemoMode = false;
            }
        }
        cfg.demoAutopilotEnabled =
            javaDemoMode || std::filesystem::exists(extBaseDir + "/demo_mode.txt", demoEc);
        if (cfg.demoAutopilotEnabled) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoDemo", "Demo Autopilot ARMED");
        }
    }

    turismo::AppScreen prevScreen = turismo::AppScreen::DiscLocator;
    std::string prevDemoChapter;
    bool loggedDemoComplete = false;
    bool hasPrevScreen = false;
    int prevFocusedIdx = -1;
    bool prevHitPanel = false;
    bool prevLeftTrigDown = false;
    bool prevRightTrigDown = false;
    bool prevBtnA = false;
    bool prevBtnB = false;
    bool prevBtnX = false;
    bool prevBtnY = false;
    bool prevBtnMenu = false;
    int prevLoadBucket = -1;
    turismo::Vec3 prevSeatOffset{};
    float prevSeatYaw = 0.0f;

    while (!app->destroyRequested && !lifecycle.destroyRequested) {
        int events = 0;
        android_poll_source* source = nullptr;
        const int timeoutMs = (sessionInitialized && xrSession.isSessionRunning()) ? 0 : 16;
        while (ALooper_pollOnce(timeoutMs, nullptr, &events, reinterpret_cast<void**>(&source)) >= 0) {
            if (source) {
                source->process(app, source);
            }
            if (app->destroyRequested || lifecycle.destroyRequested) {
                break;
            }
        }

        if (!sessionInitialized && lifecycle.hasWindow) {
            if (xrSession.initialize(app)) {
                sessionInitialized = true;
                const bool initOk = gameSession.initialize(cfg);
                __android_log_print(
                    ANDROID_LOG_INFO, "TurismoVR",
                    "Boot: sessionInit=%d discReady=%d screen=%s cars=%zu courses=%zu msg=\"%s\"",
                    initOk ? 1 : 0,
                    gameSession.isDiscReady() ? 1 : 0,
                    screenName(gameSession.screen()),
                    gameSession.availableCars().size(),
                    gameSession.availableCourses().size(),
                    gameSession.discStatusMessage().c_str());

                rendererInitialized = renderer.initialize(512, 192);
                __android_log_print(
                    ANDROID_LOG_INFO, "TurismoVR",
                    "Boot: rendererInit=%d refreshHz=%.1f",
                    rendererInitialized ? 1 : 0,
                    static_cast<double>(xrSession.currentRefreshRateHz()));

                if (rendererInitialized && app->activity && app->activity->assetManager) {
                    AAsset* asset = AAssetManager_open(
                        app->activity->assetManager,
                        "cockpit/jdm_gt_cockpit.glb",
                        AASSET_MODE_BUFFER);
                    if (asset != nullptr) {
                        const off64_t len = AAsset_getLength64(asset);
                        if (len > 0 && len < 32 * 1024 * 1024) {
                            std::vector<uint8_t> glbBytes(static_cast<size_t>(len));
                            const int64_t readBytes = AAsset_read(
                                asset, glbBytes.data(), static_cast<size_t>(len));
                            if (readBytes == len) {
                                glbCockpitLoaded = renderer.loadCockpitGlb(glbBytes);
                                __android_log_print(
                                    ANDROID_LOG_INFO, "TurismoVR",
                                    "Loaded cockpit/jdm_gt_cockpit.glb (%lld bytes) ok=%d",
                                    static_cast<long long>(len), glbCockpitLoaded ? 1 : 0);
                            }
                        }
                        AAsset_close(asset);
                    } else {
                        __android_log_print(
                            ANDROID_LOG_WARN, "TurismoVR",
                            "cockpit/jdm_gt_cockpit.glb not found in APK assets; using procedural fallback");
                    }

                    AAsset* partsAsset = AAssetManager_open(
                        app->activity->assetManager,
                        "cockpit/custom_parts.glb",
                        AASSET_MODE_BUFFER);
                    if (partsAsset != nullptr) {
                        const off64_t plen = AAsset_getLength64(partsAsset);
                        if (plen > 0 && plen < 32 * 1024 * 1024) {
                            std::vector<uint8_t> partsBytes(static_cast<size_t>(plen));
                            const int64_t readBytes = AAsset_read(
                                partsAsset, partsBytes.data(), static_cast<size_t>(plen));
                            if (readBytes == plen) {
                                glbCustomPartsLoaded = renderer.loadCustomPartsGlb(partsBytes);
                                __android_log_print(
                                    ANDROID_LOG_INFO, "TurismoVR",
                                    "Loaded cockpit/custom_parts.glb (%lld bytes) ok=%d",
                                    static_cast<long long>(plen), glbCustomPartsLoaded ? 1 : 0);
                            }
                        }
                        AAsset_close(partsAsset);
                    } else {
                        __android_log_print(
                            ANDROID_LOG_WARN, "TurismoVR",
                            "cockpit/custom_parts.glb not found in APK assets; using stock parts");
                    }
                }
                const bool audioOk = audioEngine.initialize(48000);
                __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "Boot: audioInit=%d", audioOk ? 1 : 0);
                logPendingGlErrors("boot", 0.0, lastGlErrLogSec);
            }
        }

        if (!sessionInitialized) {
            continue;
        }

        bool xrExit = false;
        xrSession.pollEvents(xrExit);
        if (xrExit) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoVR", "OpenXR exit requested");
            break;
        }

        if (!xrSession.isSessionRunning()) {
            continue;
        }

        if (const std::string importedDecal = pollJavaString(midPollDecal); !importedDecal.empty()) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoUI", "Imported custom decal: %s", importedDecal.c_str());
            gameSession.onExternalDecalImported(importedDecal);
        }
        if (const std::string importedMusic = pollJavaString(midPollMusic); !importedMusic.empty()) {
            __android_log_print(ANDROID_LOG_INFO, "TurismoUI", "Imported custom music: %s", importedMusic.c_str());
            gameSession.onExternalMusicImported(importedMusic);
        }

        const double elapsedSec = std::chrono::duration<double>(Clock::now() - appStartTime).count();
        turismo::RenderFrameInput renderFrame{};
        turismo::Pose cameraAnchor{};
        double frameCpuMs = 0.0;
        float frameDtMs = 0.0f;

        const bool rendered = xrSession.renderFrame(
            [&](double predictedTimeSec, const turismo::VrRawInput& rawInput) {
                const auto t0 = Clock::now();
                float dtSec = (prevTimeSec > 0.0)
                    ? static_cast<float>(predictedTimeSec - prevTimeSec)
                    : (1.0f / xrSession.currentRefreshRateHz());
                prevTimeSec = predictedTimeSec;
                const float rawDtMs = dtSec * 1000.0f;
                dtSec = std::clamp(dtSec, 0.001f, 0.05f);
                frameDtMs = rawDtMs;

                turismo::VrRawInput sessionInput = rawInput;
                const auto scrBefore = gameSession.screen();
                const turismo::Pose yawInv =
                    extractYawOrigin(gameSession.vrInput().seatCalibration().recenterOrigin).inverse();
                if (gameSession.isInRaceOverlayScreen() ||
                    scrBefore == turismo::AppScreen::CustomizeCockpit) {
                    const turismo::Pose& overlayAnchor = gameSession.lastCameraAnchor();
                    sessionInput.leftHand.aimPose = overlayAnchor * (yawInv * rawInput.leftHand.aimPose);
                    sessionInput.rightHand.aimPose = overlayAnchor * (yawInv * rawInput.rightHand.aimPose);
                } else if (scrBefore != turismo::AppScreen::RaceCountdown &&
                           scrBefore != turismo::AppScreen::Racing) {
                    const turismo::Pose menuAnchor{turismo::Quat::identity(), {0.0f, 1.25f, 0.0f}};
                    sessionInput.leftHand.aimPose = menuAnchor * (yawInv * rawInput.leftHand.aimPose);
                    sessionInput.rightHand.aimPose = menuAnchor * (yawInv * rawInput.rightHand.aimPose);
                }

                const auto& gcfg = gameSession.config();
                audioEngine.setMasterVolume(gcfg.sfxVolume, gcfg.musicVolume);
                if (scrBefore != turismo::AppScreen::Racing && scrBefore != turismo::AppScreen::RaceCountdown) {
                    turismo::EngineSoundParams silent{};
                    silent.rpm = 0.0f;
                    audioEngine.updateEngine(silent);
                }

                turismo::HapticPulse haptics{};
                gameSession.tick(dtSec, sessionInput, &haptics, &audioEngine);
                xrSession.applyHaptics(haptics);

                gameSession.buildRenderFrame(renderFrame, cameraAnchor);

                // Track screen transitions & demo chapter progress
                if (gameSession.isDemoAutopilotActive()) {
                    const std::string& ch = gameSession.demoChapterName();
                    if (ch != prevDemoChapter && !ch.empty()) {
                        __android_log_print(ANDROID_LOG_INFO, "TurismoDemo", "Chapter: %s", ch.c_str());
                        prevDemoChapter = ch;
                    }
                    if (!loggedDemoComplete && gameSession.isDemoAutopilotComplete()) {
                        __android_log_print(ANDROID_LOG_INFO, "TurismoDemo", "DEMO_COMPLETE");
                        loggedDemoComplete = true;
                    }
                }
                const auto scrAfter = gameSession.screen();
                if (!hasPrevScreen || scrAfter != prevScreen) {
                    const auto& c = gameSession.config();
                    __android_log_print(
                        ANDROID_LOG_INFO, "TurismoNav",
                        "Screen: %s -> %s | car=%u color=%u course=%u mode=%u laps=%u ai=%u autoMT=%d steerMode=%u",
                        hasPrevScreen ? screenName(prevScreen) : "Init",
                        screenName(scrAfter),
                        static_cast<unsigned>(c.selectedCarId),
                        static_cast<unsigned>(c.selectedColorIndex),
                        static_cast<unsigned>(c.selectedCourseId),
                        static_cast<unsigned>(c.mode),
                        static_cast<unsigned>(c.totalLaps),
                        static_cast<unsigned>(c.aiOpponentCount),
                        c.autoTransmission ? 1 : 0,
                        static_cast<unsigned>(c.steeringMode));
                    if (scrAfter == turismo::AppScreen::RaceCountdown ||
                        scrAfter == turismo::AppScreen::Racing) {
                        const auto& cc = gameSession.cockpitConfig();
                        const auto& sc = gameSession.vrInput().seatCalibration();
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoNav",
                            "CockpitPose: glb=%d eye=(%.3f,%.3f,%.3f) wheelHub=(%.3f,%.3f,%.3f) mirror=(%.3f,%.3f,%.3f) seatOff=(%.3f,%.3f,%.3f) recPos=(%.3f,%.3f,%.3f) head=(%.3f,%.3f,%.3f)",
                            glbCockpitLoaded ? 1 : 0,
                            static_cast<double>(cc.driverEyeLocal.x),
                            static_cast<double>(cc.driverEyeLocal.y),
                            static_cast<double>(cc.driverEyeLocal.z),
                            static_cast<double>(cc.steeringWheelHubLocal.x),
                            static_cast<double>(cc.steeringWheelHubLocal.y),
                            static_cast<double>(cc.steeringWheelHubLocal.z),
                            static_cast<double>(cc.mirrorLocal.x),
                            static_cast<double>(cc.mirrorLocal.y),
                            static_cast<double>(cc.mirrorLocal.z),
                            static_cast<double>(sc.seatOffsetMeters.x),
                            static_cast<double>(sc.seatOffsetMeters.y),
                            static_cast<double>(sc.seatOffsetMeters.z),
                            static_cast<double>(sc.recenterOrigin.position.x),
                            static_cast<double>(sc.recenterOrigin.position.y),
                            static_cast<double>(sc.recenterOrigin.position.z),
                            static_cast<double>(rawInput.headPose.position.x),
                            static_cast<double>(rawInput.headPose.position.y),
                            static_cast<double>(rawInput.headPose.position.z));
                    }
                    prevScreen = scrAfter;
                    hasPrevScreen = true;
                    prevFocusedIdx = -1;
                    prevHitPanel = false;
                    prevLoadBucket = -1;
                }

                // Track UI focus, pointer hits, loading progress & controller edges
                const bool leftTrigDown = rawInput.leftHand.trigger > 0.55f;
                const bool rightTrigDown = rawInput.rightHand.trigger > 0.55f;
                const bool btnA = rawInput.rightHand.primaryButton;
                const bool btnB = rawInput.rightHand.secondaryButton;
                const bool btnX = rawInput.leftHand.primaryButton;
                const bool btnY = rawInput.leftHand.secondaryButton;
                const bool btnMenu = rawInput.leftHand.menuButton || rawInput.rightHand.menuButton;

                const auto& panel = gameSession.menuPanel();
                if (panel.visible) {
                    if (panel.focusedIndex != prevFocusedIdx || panel.hitPanel != prevHitPanel) {
                        const char* btnLabel =
                            (panel.focusedIndex >= 0 &&
                             static_cast<size_t>(panel.focusedIndex) < panel.buttons.size())
                                ? panel.buttons[static_cast<size_t>(panel.focusedIndex)].label.c_str()
                                : "-";
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoUI",
                            "Screen=%s focus=%d (\"%s\") hit=%d uv=(%.2f,%.2f)",
                            screenName(scrAfter),
                            panel.focusedIndex,
                            btnLabel,
                            panel.hitPanel ? 1 : 0,
                            static_cast<double>(panel.hitPanelUv.x),
                            static_cast<double>(panel.hitPanelUv.y));
                        prevFocusedIdx = panel.focusedIndex;
                        prevHitPanel = panel.hitPanel;
                    }
                    if ((rightTrigDown && !prevRightTrigDown) || (leftTrigDown && !prevLeftTrigDown) ||
                        (btnA && !prevBtnA) || (btnB && !prevBtnB) ||
                        (btnX && !prevBtnX) || (btnY && !prevBtnY) ||
                        (btnMenu && !prevBtnMenu)) {
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoUI",
                            "Click(%s): RTrig=%d LTrig=%d A=%d B=%d X=%d Y=%d Menu=%d hit=%d focus=%d",
                            screenName(scrAfter),
                            (rightTrigDown && !prevRightTrigDown) ? 1 : 0,
                            (leftTrigDown && !prevLeftTrigDown) ? 1 : 0,
                            (btnA && !prevBtnA) ? 1 : 0,
                            (btnB && !prevBtnB) ? 1 : 0,
                            (btnX && !prevBtnX) ? 1 : 0,
                            (btnY && !prevBtnY) ? 1 : 0,
                            (btnMenu && !prevBtnMenu) ? 1 : 0,
                            panel.hitPanel ? 1 : 0,
                            panel.focusedIndex);
                    }
                    if (scrAfter == turismo::AppScreen::Loading) {
                        const int bucket = static_cast<int>(panel.loadingProgress * 10.0f);
                        if (bucket != prevLoadBucket || (elapsedSec - lastLoadLogSec) >= 0.5) {
                            __android_log_print(
                                ANDROID_LOG_INFO, "TurismoUI",
                                "Loading %.0f%%: %s",
                                static_cast<double>(panel.loadingProgress * 100.0f),
                                panel.loadingDetail.c_str());
                            prevLoadBucket = bucket;
                            lastLoadLogSec = elapsedSec;
                        }
                    }
                } else if ((btnMenu && !prevBtnMenu) || (btnY && !prevBtnY)) {
                    __android_log_print(
                        ANDROID_LOG_INFO, "TurismoUI",
                        "PauseMenu requested from screen=%s (Y=%d Menu=%d)",
                        screenName(scrAfter),
                        (btnY && !prevBtnY) ? 1 : 0,
                        (btnMenu && !prevBtnMenu) ? 1 : 0);
                }
                prevLeftTrigDown = leftTrigDown;
                prevRightTrigDown = rightTrigDown;
                prevBtnA = btnA;
                prevBtnB = btnB;
                prevBtnX = btnX;
                prevBtnY = btnY;
                prevBtnMenu = btnMenu;

                // Track seat adjustment / recenter changes
                const auto& seatCal = gameSession.vrInput().seatCalibration();
                const float seatDelta =
                    std::fabs(seatCal.seatOffsetMeters.x - prevSeatOffset.x) +
                    std::fabs(seatCal.seatOffsetMeters.y - prevSeatOffset.y) +
                    std::fabs(seatCal.seatOffsetMeters.z - prevSeatOffset.z) +
                    std::fabs(seatCal.yawOffsetRad - prevSeatYaw);
                if (seatDelta > 0.002f) {
                    __android_log_print(
                        ANDROID_LOG_INFO, "TurismoEvent",
                        "SeatRecenter: offset=(%.3f,%.3f,%.3f) yaw=%.3f rad",
                        static_cast<double>(seatCal.seatOffsetMeters.x),
                        static_cast<double>(seatCal.seatOffsetMeters.y),
                        static_cast<double>(seatCal.seatOffsetMeters.z),
                        static_cast<double>(seatCal.yawOffsetRad));
                    prevSeatOffset = seatCal.seatOffsetMeters;
                    prevSeatYaw = seatCal.yawOffsetRad;
                }

                // Driving & Physics telemetry (2 Hz + instant impact events)
                if (scrAfter == turismo::AppScreen::RaceCountdown ||
                    scrAfter == turismo::AppScreen::Racing) {
                    const auto& phys = gameSession.physics();
                    const uint32_t nCars = phys.carCount();
                    for (uint32_t ci = 0; ci < nCars && ci < lastImpactLogSec.size(); ++ci) {
                        const auto& st = phys.car(ci);
                        if (st.impactImpulse > 0.05f && (elapsedSec - lastImpactLogSec[ci]) >= 0.25) {
                            __android_log_print(
                                ANDROID_LOG_WARN, "TurismoEvent",
                                "Impact: slot=%u isPlayer=%d imp=%.2f spd=%.1fkmh pos=(%.1f,%.1f,%.1f) sec=%u",
                                static_cast<unsigned>(st.slotIndex),
                                st.isPlayer ? 1 : 0,
                                static_cast<double>(st.impactImpulse),
                                static_cast<double>(st.speedometerKmh),
                                static_cast<double>(st.chassisPose.position.x),
                                static_cast<double>(st.chassisPose.position.y),
                                static_cast<double>(st.chassisPose.position.z),
                                static_cast<unsigned>(st.currentSector));
                            lastImpactLogSec[ci] = elapsedSec;
                        }
                    }

                    if ((elapsedSec - lastDriveLogSec) >= 0.5 && nCars > 0) {
                        uint32_t playerIdx = 0;
                        bool foundPlayer = false;
                        for (uint32_t ci = 0; ci < nCars; ++ci) {
                            if (phys.car(ci).isPlayer) {
                                playerIdx = ci;
                                foundPlayer = true;
                                break;
                            }
                        }
                        const auto& p = phys.car(playerIdx);
                        const auto& vw = gameSession.vrInput().virtualWheel();
                        const unsigned gMask =
                            (p.wheels[0].grounded ? 1u : 0u) |
                            (p.wheels[1].grounded ? 2u : 0u) |
                            (p.wheels[2].grounded ? 4u : 0u) |
                            (p.wheels[3].grounded ? 8u : 0u);
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoDrive",
                            "In: L2=%.2f R2=%.2f LS=(%.2f,%.2f) RS=(%.2f,%.2f) Grip=(%.2f,%.2f) Grab=(%d,%d) Head=(%.2f,%.2f,%.2f)",
                            static_cast<double>(rawInput.leftHand.trigger),
                            static_cast<double>(rawInput.rightHand.trigger),
                            static_cast<double>(rawInput.leftHand.thumbstick.x),
                            static_cast<double>(rawInput.leftHand.thumbstick.y),
                            static_cast<double>(rawInput.rightHand.thumbstick.x),
                            static_cast<double>(rawInput.rightHand.thumbstick.y),
                            static_cast<double>(rawInput.leftHand.grip),
                            static_cast<double>(rawInput.rightHand.grip),
                            vw.leftGrabbed ? 1 : 0,
                            vw.rightGrabbed ? 1 : 0,
                            static_cast<double>(rawInput.headPose.position.x),
                            static_cast<double>(rawInput.headPose.position.y),
                            static_cast<double>(rawInput.headPose.position.z));
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoDrive",
                            "Player%u[%s]: spd=%.1fkmh fwd=%.1f lat=%.1f g=%d rpm=%.0f steer=%.1fdeg wheel=%.1fdeg pos=(%.1f,%.1f,%.1f) sec=%u lap=%d dist=%.1f rank=%d gnd=0x%X surf=%s/%s/%s/%s slip=(%.2f,%.2f)",
                            static_cast<unsigned>(playerIdx),
                            screenName(scrAfter),
                            static_cast<double>(p.speedometerKmh),
                            static_cast<double>(p.forwardSpeedMps),
                            static_cast<double>(p.lateralSpeedMps),
                            static_cast<int>(p.gear),
                            static_cast<double>(p.engineRpm),
                            static_cast<double>(p.steerAngleRad * 57.2958f),
                            static_cast<double>(vw.wheelAngleRad * 57.2958f),
                            static_cast<double>(p.chassisPose.position.x),
                            static_cast<double>(p.chassisPose.position.y),
                            static_cast<double>(p.chassisPose.position.z),
                            static_cast<unsigned>(p.currentSector),
                            static_cast<int>(p.currentLap),
                            static_cast<double>(p.lapDistanceMeters),
                            static_cast<int>(p.rank),
                            gMask,
                            surfaceName(p.wheels[0].surface),
                            surfaceName(p.wheels[1].surface),
                            surfaceName(p.wheels[2].surface),
                            surfaceName(p.wheels[3].surface),
                            static_cast<double>(p.wheels[0].slipRatio),
                            static_cast<double>(p.wheels[2].slipRatio));

                        const uint32_t aiCount = (foundPlayer && nCars > 1) ? (nCars - 1u) : (foundPlayer ? 0u : nCars);
                        if (aiCount > 0) {
                            float minAi = 1e6f;
                            float maxAi = 0.0f;
                            float sumAi = 0.0f;
                            uint32_t stuckAi = 0;
                            for (uint32_t ci = 0; ci < nCars; ++ci) {
                                if (foundPlayer && ci == playerIdx) {
                                    continue;
                                }
                                const float kmh = phys.car(ci).speedometerKmh;
                                minAi = std::min(minAi, kmh);
                                maxAi = std::max(maxAi, kmh);
                                sumAi += kmh;
                                if (kmh < 5.0f) {
                                    ++stuckAi;
                                }
                            }
                            __android_log_print(
                                ANDROID_LOG_INFO, "TurismoDrive",
                                "AI(%u): min=%.1f avg=%.1f max=%.1f kmh stuck<5=%u",
                                static_cast<unsigned>(aiCount),
                                static_cast<double>(minAi),
                                static_cast<double>(sumAi / static_cast<float>(aiCount)),
                                static_cast<double>(maxAi),
                                static_cast<unsigned>(stuckAi));
                        }
                        lastDriveLogSec = elapsedSec;
                    }
                }

                if (rendererInitialized) {
                    if (renderFrame.playerCarCustom.decalPath != appliedDecalPath ||
                        renderFrame.playerCarCustom.builtinDecalIndex != appliedBuiltinDecal ||
                        renderFrame.playerCarCustom.customDecalNumber != appliedDecalNumber) {
                        appliedDecalPath = renderFrame.playerCarCustom.decalPath;
                        appliedBuiltinDecal = renderFrame.playerCarCustom.builtinDecalIndex;
                        appliedDecalNumber = renderFrame.playerCarCustom.customDecalNumber;
                        if (!appliedDecalPath.empty()) {
                            renderer.setCustomDecalFile(appliedDecalPath);
                        } else {
                            renderer.setBuiltinDecal(appliedBuiltinDecal, appliedDecalNumber);
                        }
                    }
                    if (renderFrame.course && renderFrame.course->summary.name != uploadedCourseName) {
                        renderer.uploadCourse(*renderFrame.course);
                        uploadedCourseName = renderFrame.course->summary.name;
                        __android_log_print(
                            ANDROID_LOG_INFO, "TurismoVR",
                            "GPU upload course=\"%s\" sectors=%zu length=%.1fm",
                            uploadedCourseName.c_str(),
                            renderFrame.course->sectors.size(),
                            static_cast<double>(renderFrame.course->summary.lengthMeters));
                    }
                    for (const auto& carInst : renderFrame.cars) {
                        if (!carInst.model) {
                            continue;
                        }
                        const uint32_t carKey =
                            (static_cast<uint32_t>(carInst.model->carId) << 8) |
                            static_cast<uint32_t>(carInst.model->colorIndex);
                        auto it = uploadedCars.find(carInst.model);
                        if (it == uploadedCars.end() || it->second != carKey) {
                            renderer.uploadCar(*carInst.model);
                            uploadedCars[carInst.model] = carKey;
                            __android_log_print(
                                ANDROID_LOG_INFO, "TurismoVR",
                                "GPU upload carId=%u color=%u playerCockpit=%d",
                                static_cast<unsigned>(carInst.model->carId),
                                static_cast<unsigned>(carInst.model->colorIndex),
                                carInst.isPlayerCockpitCar ? 1 : 0);
                        }
                        if (carInst.isPlayerCockpitCar && !glbCockpitLoaded &&
                            (carInst.model != uploadedCockpitCar || uploadedCockpitCarKey != carKey)) {
                            renderer.uploadCockpit(
                                turismo::buildCockpitMeshes(gameSession.cockpitConfig()));
                            uploadedCockpitCar = carInst.model;
                            uploadedCockpitCarKey = carKey;
                            __android_log_print(
                                ANDROID_LOG_INFO, "TurismoVR",
                                "GPU upload procedural fallback cockpit carId=%u",
                                static_cast<unsigned>(carInst.model->carId));
                        }
                    }
                    if ((frameCounter & 1ULL) == 0ULL &&
                        renderFrame.cockpitCfg != nullptr) {
                        renderer.renderMirrorPass(renderFrame);
                        logPendingGlErrors("renderMirrorPass", elapsedSec, lastGlErrLogSec);
                    }
                }
                const auto t1 = Clock::now();
                frameCpuMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
            },
            [&](uint32_t eyeIndex, const XrView& xrView, GLuint fbo, int width, int height) {
                if (!rendererInitialized) {
                    return;
                }
                const auto t0 = Clock::now();
                const turismo::Pose xrEyePose{
                    turismo::Quat{
                        xrView.pose.orientation.x,
                        xrView.pose.orientation.y,
                        xrView.pose.orientation.z,
                        xrView.pose.orientation.w
                    }.normalized(),
                    turismo::Vec3{
                        xrView.pose.position.x,
                        xrView.pose.position.y,
                        xrView.pose.position.z
                    }
                };
                const turismo::Pose yawOriginInv =
                    extractYawOrigin(gameSession.vrInput().seatCalibration().recenterOrigin).inverse();
                const float demoIpdOffset = (eyeIndex == 0) ? -0.032f : 0.032f;
                const turismo::Pose eyeWorld = gameSession.isDemoAutopilotActive()
                    ? (cameraAnchor * gameSession.demoHeadPose() *
                       turismo::Pose{turismo::Quat::identity(), {demoIpdOffset, 0.0f, 0.0f}})
                    : (cameraAnchor * (yawOriginInv * xrEyePose));

                turismo::VrEyeView eyeView{};
                eyeView.eyePoseWorld = eyeWorld;
                eyeView.viewMatrix = turismo::Mat4::fromPose(eyeWorld.inverse());
                eyeView.projMatrix = turismo::Mat4::perspectiveAsymmetric(
                    xrView.fov.angleLeft, xrView.fov.angleRight,
                    xrView.fov.angleUp, xrView.fov.angleDown,
                    0.05f, 1500.0f);
                eyeView.viewportX = 0;
                eyeView.viewportY = 0;
                eyeView.viewportWidth = width;
                eyeView.viewportHeight = height;
                eyeView.framebufferId = fbo;

                renderer.renderEye(eyeView, renderFrame);
                if (eyeIndex == 1) {
                    logPendingGlErrors("renderEye", elapsedSec, lastGlErrLogSec);
                }
                const auto t1 = Clock::now();
                frameCpuMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
            });

        ++frameCounter;
        if (rendered) {
            ++perfWindowFrames;
            perfCpuRenderMsSum += frameCpuMs;
            perfMaxFrameMs = std::max(perfMaxFrameMs, frameCpuMs);
            perfMaxDtMs = std::max(perfMaxDtMs, frameDtMs);
            if ((frameCpuMs > 12.0 || frameDtMs > 25.0f) &&
                (elapsedSec - lastSpikeLogSec) >= 0.5) {
                __android_log_print(
                    ANDROID_LOG_WARN, "TurismoPerf",
                    "SPIKE frameCpuMs=%.2f dtMs=%.2f screen=%s",
                    frameCpuMs,
                    static_cast<double>(frameDtMs),
                    screenName(gameSession.screen()));
                lastSpikeLogSec = elapsedSec;
            }
        }
        const auto now = Clock::now();
        const double windowSec = std::chrono::duration<double>(now - perfWindowStart).count();
        if (windowSec >= 1.0) {
            const double fps = static_cast<double>(perfWindowFrames) / windowSec;
            const double avgFrameMs = (perfWindowFrames > 0)
                ? (windowSec * 1000.0 / static_cast<double>(perfWindowFrames))
                : 0.0;
            const double avgCpuMs = (perfWindowFrames > 0)
                ? (perfCpuRenderMsSum / static_cast<double>(perfWindowFrames))
                : 0.0;
            __android_log_print(
                ANDROID_LOG_INFO, "TurismoPerf",
                "FPS=%.1f avgFrameMs=%.2f avgCpuRenderMs=%.2f maxCpuMs=%.2f maxDtMs=%.2f screen=%s",
                fps, avgFrameMs, avgCpuMs, perfMaxFrameMs, static_cast<double>(perfMaxDtMs),
                screenName(gameSession.screen()));
            perfWindowFrames = 0;
            perfCpuRenderMsSum = 0.0;
            perfMaxFrameMs = 0.0;
            perfMaxDtMs = 0.0f;
            perfWindowStart = now;
        }
    }

    if (!cfg.demoAutopilotEnabled) {
        gameSession.saveSettings();
    }
    audioEngine.shutdown();
    renderer.shutdown();
    gameSession.shutdown();
    xrSession.shutdown();
    if (jniEnv != nullptr && activityClass != nullptr) {
        jniEnv->DeleteGlobalRef(activityClass);
    }
    if (jniAttachedByUs && app->activity && app->activity->vm) {
        app->activity->vm->DetachCurrentThread();
    }
}

#endif  // TURISMO_HOST_BUILD
