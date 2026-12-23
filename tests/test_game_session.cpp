#include "test_common.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>

#include "../core/render/render_internal.h"
#include "turismo/disc_reader.h"
#include "turismo/game_state.h"

namespace {

using namespace turismo;
using namespace turismo::test;

void writePpm(const std::string& path, const RgbaTexture& tex) {
    TVR_REQUIRE(tex.valid());
    std::ofstream out(path, std::ios::binary);
    TVR_REQUIRE(out.is_open());
    out << "P6\n" << tex.width << " " << tex.height << "\n255\n";
    // Flip vertically back from OpenGL bottom-up row order for standard top-down PPM viewing
    for (int y = tex.height - 1; y >= 0; --y) {
        const size_t rowStart = static_cast<size_t>(y) * static_cast<size_t>(tex.width) * 4;
        for (int x = 0; x < tex.width; ++x) {
            const size_t idx = rowStart + static_cast<size_t>(x) * 4;
            out.put(static_cast<char>(tex.rgba[idx + 0]));
            out.put(static_cast<char>(tex.rgba[idx + 1]));
            out.put(static_cast<char>(tex.rgba[idx + 2]));
        }
    }
}

void pulseStickDown(GameSession& session, AudioEngine& audio, float dt, int times = 1) {
    for (int t = 0; t < times; ++t) {
        VrRawInput down{};
        down.rightHand.active = true;
        down.rightHand.thumbstick = {0.0f, -0.9f};
        session.tick(dt, down, nullptr, &audio);
        VrRawInput release{};
        release.rightHand.active = true;
        session.tick(dt, release, nullptr, &audio);
    }
}

void pulseStickHoriz(GameSession& session, AudioEngine& audio, float dt, float xVal) {
    VrRawInput move{};
    move.rightHand.active = true;
    move.rightHand.thumbstick = {xVal, 0.0f};
    session.tick(dt, move, nullptr, &audio);
    VrRawInput release{};
    release.rightHand.active = true;
    session.tick(dt, release, nullptr, &audio);
}

void pulsePrimaryA(GameSession& session, AudioEngine& audio, float dt) {
    VrRawInput press{};
    press.rightHand.active = true;
    press.rightHand.primaryButton = true;
    session.tick(dt, press, nullptr, &audio);
    VrRawInput release{};
    release.rightHand.active = true;
    session.tick(dt, release, nullptr, &audio);
}

void pulseSecondaryB(GameSession& session, AudioEngine& audio, float dt) {
    VrRawInput press{};
    press.rightHand.active = true;
    press.rightHand.secondaryButton = true;
    session.tick(dt, press, nullptr, &audio);
    VrRawInput release{};
    release.rightHand.active = true;
    session.tick(dt, release, nullptr, &audio);
}

Vec3 curvedPanelWorldPoint(const VrMenuPanelState& panel, float u, float v) {
    const float R = panel.panelRadiusMeters;
    const float halfAngle = std::min(3.14159265f * 0.49f, (panel.panelWidthMeters * 0.5f) / R);
    const float theta = (u - 0.5f) * 2.0f * halfAngle;
    const Vec3 local{R * std::sin(theta),
                     (v - 0.5f) * panel.panelHeightMeters,
                     -R * std::cos(theta)};
    return panel.panelPose.transformPoint(local);
}

HandState makeAimHandAt(const Vec3& origin, const Vec3& targetWorld, float triggerVal) {
    const Vec3 dir = (targetWorld - origin).normalized();
    const float pitch = std::asin(std::clamp(dir.y, -0.99f, 0.99f));
    const float yaw = std::atan2(-dir.x, -dir.z);
    const Quat ori = (Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, yaw) *
                      Quat::fromAxisAngle({1.0f, 0.0f, 0.0f}, pitch))
                         .normalized();
    HandState h{};
    h.active = true;
    h.aimPose = Pose{ori, origin};
    h.trigger = triggerVal;
    return h;
}

}  // namespace

int main(int argc, char** argv) {
    std::string exportUiDir;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--export-ui") {
            exportUiDir = argv[i + 1];
        }
    }

    const std::string discPath = findRetailDiscPath();
    TVR_REQUIRE(!discPath.empty());

    // 1. Verify DiscReader::extractBootSplash on real retail GT1 .bin
    DiscReader disc;
    TVR_REQUIRE(disc.open(discPath));
    RgbaTexture splash;
    TVR_CHECK(disc.extractBootSplash(splash));
    TVR_CHECK(splash.valid() && splash.width == 640 && splash.height == 480);

    RgbaTexture titleBackdrop;
    TVR_CHECK(disc.extractTitleBackdrop(titleBackdrop));
    TVR_CHECK(titleBackdrop.valid() && titleBackdrop.width >= 256 && titleBackdrop.height >= 200);

    RgbaTexture titleLogo;
    TVR_CHECK(disc.extractTitleLogo(titleLogo));
    TVR_CHECK_MSG(titleLogo.valid() && titleLogo.width == 141 && titleLogo.height == 53,
                  std::to_string(titleLogo.width) + "x" + std::to_string(titleLogo.height));
    if (titleLogo.valid()) {
        TVR_CHECK(titleLogo.rgba[3] == 0);
        TVR_CHECK(titleLogo.rgba[(static_cast<size_t>(titleLogo.width) - 1) * 4 + 3] == 0);
    }

    // 2. Full v7 GameSession screen flow
    const std::filesystem::path tmpV7Dir =
        std::filesystem::temp_directory_path() / "turismo_v7_session_test";
    std::error_code tmpEc;
    std::filesystem::remove_all(tmpV7Dir, tmpEc);
    std::filesystem::create_directories(tmpV7Dir, tmpEc);
    const std::filesystem::path tmpSettingsPath = tmpV7Dir / "user_settings.cfg";
    const std::filesystem::path tmpDecalPath = tmpV7Dir / "user_logo.png";
    const std::filesystem::path tmpShortWavPath = tmpV7Dir / "short_track.wav";
    {
        // Minimal valid 0.1s 44.1kHz stereo PCM WAV for custom music import + auto-next testing
        const uint32_t sampleRate = 44100;
        const uint16_t channels = 2;
        const uint16_t bitsPerSample = 16;
        const uint32_t frames = 4410;
        const uint32_t dataBytes = frames * channels * (bitsPerSample / 8);
        std::ofstream wf(tmpShortWavPath, std::ios::binary);
        TVR_REQUIRE(wf.is_open());
        auto writeU32 = [&](uint32_t v) {
            const char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
                               static_cast<char>((v >> 16) & 0xFF), static_cast<char>((v >> 24) & 0xFF)};
            wf.write(b, 4);
        };
        auto writeU16 = [&](uint16_t v) {
            const char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
            wf.write(b, 2);
        };
        wf.write("RIFF", 4);
        writeU32(36 + dataBytes);
        wf.write("WAVEfmt ", 8);
        writeU32(16);
        writeU16(1);
        writeU16(channels);
        writeU32(sampleRate);
        writeU32(sampleRate * channels * (bitsPerSample / 8));
        writeU16(channels * (bitsPerSample / 8));
        writeU16(bitsPerSample);
        wf.write("data", 4);
        writeU32(dataBytes);
        for (uint32_t i = 0; i < frames; ++i) {
            const int16_t pcm = static_cast<int16_t>(
                std::sin(2.0f * 3.14159265f * 520.0f * static_cast<float>(i) / sampleRate) * 14000.0f);
            writeU16(static_cast<uint16_t>(pcm));
            writeU16(static_cast<uint16_t>(pcm));
        }
        std::ofstream df(tmpDecalPath, std::ios::binary);
        df << "PNG_PLACEHOLDER";
    }

    GameConfig cfg;
    cfg.extraDiscPaths.push_back(discPath);
    cfg.selectedCarId = 0;     // Intentionally trophy prop -> must sanitize to real car id=1
    cfg.selectedCourseId = 0;  // Grand Valley Speedway I
    cfg.mode = GameMode::ArcadeRace;
    cfg.aiOpponentCount = 3;
    cfg.totalLaps = 2;
    cfg.settingsFilePath = tmpSettingsPath.string();
    cfg.customDecalsDir = tmpV7Dir.string();
    cfg.customMusicDir = tmpV7Dir.string();

    GameSession session;
    TVR_REQUIRE(session.initialize(cfg));
    TVR_CHECK(session.isDiscReady());
    TVR_CHECK(session.screen() == AppScreen::BootSplash);
    TVR_CHECK(session.bootSplashTexture().valid());
    TVR_CHECK(!session.availableCars().empty());
    TVR_CHECK(!session.availableCourses().empty());
    TVR_CHECK_MSG(session.config().selectedCarId == 1,
                  "sanitizedCarId=" + std::to_string(session.config().selectedCarId));

    AudioEngine audio;
    TVR_CHECK(audio.initialize(48000));

    const float dt90 = 1.0f / 90.0f;

    // Skip BootSplash -> TitleScreen (verify wheel-free 3D GT sculpture + top-right mini music player)
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);
    TVR_CHECK(std::abs(session.menuPanel().panelPose.position.z) <= 1.45f);
    TVR_CHECK(session.menuPanel().windowMovable && session.menuPanel().showWindowChrome);
    TVR_CHECK(session.menuPanel().showMiniMusicPlayer);
    {
        RenderFrameInput f;
        Pose cam;
        session.buildRenderFrame(f, cam);
        TVR_CHECK(f.showShowroomTurntable);
        TVR_CHECK(!f.cars.empty());
        if (!f.cars.empty()) {
            TVR_CHECK(f.cars[0].model != nullptr);
            TVR_CHECK_MSG(f.cars[0].model->spec.id == 0 && f.cars[0].model->spec.isTrophyProp,
                          "titleCarId=" + std::to_string(f.cars[0].model->spec.id));
            TVR_CHECK_MSG(!f.cars[0].renderWheels, "Title GT sculpture must have renderWheels=false");
        }
        TVR_CHECK(f.menuPanel != nullptr && f.menuPanel->kind == MenuPanelKind::Title);
        TVR_CHECK(f.menuPanel->titleLogoArtwork != nullptr && f.menuPanel->titleLogoArtwork->valid());
        const RgbaTexture titlePanelTex = render_internal::buildMenuPanelTexture(*f.menuPanel);
        TVR_CHECK(titlePanelTex.valid());
        if (!f.cars.empty() && f.menuPanel != nullptr) {
            TVR_CHECK_MSG(f.menuPanel->panelPose.position.y >= 1.45f &&
                              f.menuPanel->panelPose.position.y - f.cars[0].bodyPose.position.y >= 0.70f,
                          "panelY=" + std::to_string(f.menuPanel->panelPose.position.y) +
                              " carY=" + std::to_string(f.cars[0].bodyPose.position.y));
        }
        if (!exportUiDir.empty()) {
            std::filesystem::create_directories(exportUiDir);
            writePpm(exportUiDir + "/title_menu.ppm", titlePanelTex);
            writePpm(exportUiDir + "/title_v7.ppm", titlePanelTex);
            writePpm(exportUiDir + "/title_v8.ppm", titlePanelTex);
        }
    }

    // v7: Click Top-Right Mini Music Player buttons (1=Prev, 2=PlayPause, 3=Next, 4=OpenLib)
    {
        auto clickMiniMusicBtn = [&](uint8_t btnId) {
            const MiniMusicBtnRect r = getMiniMusicButtonRect(btnId);
            const float u = (r.minU + r.maxU) * 0.5f;
            const float vGl = 1.0f - (r.minVTopDown + r.maxVTopDown) * 0.5f;
            const Vec3 origin = session.menuPanel().panelPose.transformPoint({0.0f, 0.0f, 0.75f});
            const Vec3 target = curvedPanelWorldPoint(session.menuPanel(), u, vGl);
            VrRawInput hover{};
            hover.rightHand = makeAimHandAt(origin, target, 0.0f);
            session.tick(dt90, hover, nullptr, &audio);
            TVR_CHECK_MSG(session.menuPanel().miniMusicHoveredBtn == btnId,
                          "expectedMiniBtn=" + std::to_string(btnId) + " got=" +
                              std::to_string(session.menuPanel().miniMusicHoveredBtn));
            VrRawInput click{};
            click.rightHand = makeAimHandAt(origin, target, 1.0f);
            session.tick(dt90, click, nullptr, &audio);
            VrRawInput release{};
            release.rightHand = makeAimHandAt(origin, target, 0.0f);
            session.tick(dt90, release, nullptr, &audio);
        };

        const uint32_t initTrack = session.config().selectedMusicTrackIndex;
        clickMiniMusicBtn(3);  // Next
        TVR_CHECK(session.config().selectedMusicTrackIndex != initTrack);
        clickMiniMusicBtn(2);  // Pause
        TVR_CHECK(audio.isMusicPaused() && session.menuPanel().miniMusicPaused);
        clickMiniMusicBtn(2);  // Resume
        TVR_CHECK(!audio.isMusicPaused() && !session.menuPanel().miniMusicPaused);
        clickMiniMusicBtn(1);  // Prev
        TVR_CHECK(session.config().selectedMusicTrackIndex == initTrack);
        clickMiniMusicBtn(4);  // [LIB] -> MusicPlayer
        TVR_CHECK(session.screen() == AppScreen::MusicPlayer);
        pulseSecondaryB(session, audio, dt90);
        TVR_CHECK(session.screen() == AppScreen::TitleScreen);
    }

    // Verify movable & resizable VR menu window (top drag bar + bottom-right resize handle)
    {
        // Place VR hand ray origin 0.75m in front of the cylinder center (on +Z side) so z=0 resize plane is at +0.75m
        const Vec3 rayOrigin = session.menuPanel().panelPose.transformPoint({0.0f, 0.0f, 0.75f});
        const Vec3 barTarget = curvedPanelWorldPoint(session.menuPanel(), 0.50f, 0.95f);  // top-down v=0.05
        VrRawInput hoverBar{};
        hoverBar.rightHand = makeAimHandAt(rayOrigin, barTarget, 0.0f);
        session.tick(dt90, hoverBar, nullptr, &audio);
        TVR_CHECK(session.menuPanel().hitPanel);
        TVR_CHECK(session.menuPanel().titleBarHovered);

        VrRawInput dragBarStart{};
        dragBarStart.rightHand = makeAimHandAt(rayOrigin, barTarget, 1.0f);
        session.tick(dt90, dragBarStart, nullptr, &audio);
        TVR_CHECK(session.menuPanel().titleBarDragging);

        VrRawInput dragBarMove{};
        dragBarMove.rightHand = makeAimHandAt(rayOrigin, barTarget + Vec3{0.35f, 0.14f, 0.0f}, 1.0f);
        session.tick(dt90, dragBarMove, nullptr, &audio);
        TVR_CHECK_MSG(session.menuPanel().windowOffsetMeters.x > 0.05f,
                      "offsetX=" + std::to_string(session.menuPanel().windowOffsetMeters.x));
        TVR_CHECK_MSG(session.menuPanel().windowOffsetMeters.y > 0.02f,
                      "offsetY=" + std::to_string(session.menuPanel().windowOffsetMeters.y));
        TVR_CHECK(std::abs(session.menuPanel().windowYawOffsetRad) > 0.01f);

        // Release drag
        VrRawInput releaseDrag{};
        releaseDrag.rightHand = makeAimHandAt(rayOrigin, barTarget, 0.0f);
        session.tick(dt90, releaseDrag, nullptr, &audio);
        TVR_CHECK(!session.menuPanel().titleBarDragging);

        // Resize corner handle (u >= 0.90, vTopDown >= 0.90 -> GL v <= 0.10)
        const Vec3 movedOrigin = session.menuPanel().panelPose.transformPoint({0.0f, 0.0f, 0.75f});
        const Vec3 cornerTarget = curvedPanelWorldPoint(session.menuPanel(), 0.92f, 0.08f);
        VrRawInput hoverCorner{};
        hoverCorner.rightHand = makeAimHandAt(movedOrigin, cornerTarget, 0.0f);
        session.tick(dt90, hoverCorner, nullptr, &audio);
        TVR_CHECK(session.menuPanel().resizeHandleHovered);

        VrRawInput dragResizeStart{};
        dragResizeStart.rightHand = makeAimHandAt(movedOrigin, cornerTarget, 1.0f);
        session.tick(dt90, dragResizeStart, nullptr, &audio);
        TVR_CHECK(session.menuPanel().resizeDragging);

        const Vec3 expandTarget = session.menuPanel().panelPose.transformPoint(
            {session.menuPanel().panelWidthMeters * 0.72f,
             -session.menuPanel().panelHeightMeters * 0.72f,
             -session.menuPanel().panelRadiusMeters});
        VrRawInput dragResizeExpand{};
        dragResizeExpand.rightHand = makeAimHandAt(movedOrigin, expandTarget, 1.0f);
        session.tick(dt90, dragResizeExpand, nullptr, &audio);
        TVR_CHECK_MSG(session.menuPanel().windowScale > 1.05f &&
                          session.menuPanel().windowScale <= kWindowScaleMax,
                      "windowScale=" + std::to_string(session.menuPanel().windowScale));

        session.tick(dt90, VrRawInput{}, nullptr, &audio);  // release trigger
        TVR_CHECK(!session.menuPanel().resizeDragging);
    }

    // Reset Menu Window from OptionsMenu (index 6 on TitleScreen -> index 11 Reset Menu Window)
    pulseStickDown(session, audio, dt90, 6);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::OptionsMenu);
    pulseStickDown(session, audio, dt90, 11);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.menuPanel().windowOffsetMeters.length() < 1e-4f);
    TVR_CHECK(std::abs(session.menuPanel().windowScale - 1.0f) < 1e-4f);
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> ControlsTutorial (index 5)
    pulseStickDown(session, audio, dt90, 5);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::ControlsTutorial);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::ControlsTutorial);
    TVR_CHECK(std::abs(session.menuPanel().panelPose.position.z) <= 1.45f);
    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/controls_tutorial.ppm",
                 render_internal::buildMenuPanelTexture(session.menuPanel()));
    }
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> Showroom (index 1) -> cycle color -> Back
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::Showroom);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Showroom);
    TVR_CHECK(session.menuPanel().windowMovable && session.menuPanel().showWindowChrome);
    TVR_CHECK(std::abs(session.menuPanel().panelPose.position.z) <= 1.45f);
    TVR_CHECK(!session.menuPanel().infoLines.empty());
    pulseStickDown(session, audio, dt90, 2);
    pulsePrimaryA(session, audio, dt90);  // Cycle paint color
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> CustomizeCar (index 2): real car with wheels, paint, rims, #00..#99 number, Upload Logo picker
    bool pickDecalFired = false;
    session.onRequestPickDecalImage = [&]() { pickDecalFired = true; };

    pulseStickDown(session, audio, dt90, 2);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::CustomizeCar);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Customize);
    pulsePrimaryA(session, audio, dt90);              // 0: toggle custom paint ON
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 1: step paint color with Right stick
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 2: step paint finish
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 3: step rim style -> TE37
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 4: step rim finish -> Bronze
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 5: step decal -> GT Stripes (#1)
    pulseStickDown(session, audio, dt90, 1);
    const int numBefore = session.config().playerCarCustom.customDecalNumber;
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 6: step racing number +1 -> selects builtin #10
    TVR_CHECK(session.config().playerCarCustom.customDecalNumber == (numBefore + 1) % 100);
    TVR_CHECK(session.config().playerCarCustom.builtinDecalIndex == 10);
    pulseStickHoriz(session, audio, dt90, -0.9f);     // 6: step racing number -1 back to #77
    TVR_CHECK(session.config().playerCarCustom.customDecalNumber == numBefore);
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);              // 7: Upload / Pick Own Logo Image...
    TVR_CHECK(pickDecalFired);
    session.onExternalDecalImported(tmpDecalPath.string());
    TVR_CHECK(session.config().playerCarCustom.decalPath == tmpDecalPath.string());
    // Step racing number again so export shows Custom Racing Number #77 + Upload Logo row cleanly
    VrRawInput upFromPick{};
    upFromPick.rightHand.active = true;
    upFromPick.rightHand.thumbstick = {0.0f, 0.9f};
    session.tick(dt90, upFromPick, nullptr, &audio);
    session.tick(dt90, VrRawInput{}, nullptr, &audio);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // #78
    pulseStickHoriz(session, audio, dt90, -0.9f);     // #77

    TVR_CHECK(session.config().playerCarCustom.useCustomPaint);
    TVR_CHECK(session.config().playerCarCustom.rimStyle != RimStyle::Stock);
    TVR_CHECK(session.config().playerCarCustom.rimFinish != RimFinish::Silver);
    TVR_CHECK(session.config().playerCarCustom.builtinDecalIndex == 10);
    {
        RenderFrameInput f;
        Pose cam;
        session.buildRenderFrame(f, cam);
        TVR_CHECK(f.showShowroomTurntable && !f.cars.empty());
        if (!f.cars.empty()) {
            TVR_CHECK(f.cars[0].model != nullptr && !f.cars[0].model->spec.isTrophyProp);
            TVR_CHECK(f.cars[0].renderWheels);
        }
        TVR_CHECK(f.playerCarCustom.useCustomPaint);
        TVR_CHECK(f.playerCarCustom.rimStyle == session.config().playerCarCustom.rimStyle);
        if (!exportUiDir.empty()) {
            const RgbaTexture custCarTex = render_internal::buildMenuPanelTexture(session.menuPanel());
            writePpm(exportUiDir + "/customize_car.ppm", custCarTex);
            writePpm(exportUiDir + "/customize_car_v7.ppm", custCarTex);
            writePpm(exportUiDir + "/customize_car_v8.ppm", custCarTex);
        }
    }
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> CustomizeCockpit (index 3): live first-person in-cab preview, Mirror Charm #1, pendulum swing, L/R stepping
    pulseStickDown(session, audio, dt90, 3);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::CustomizeCockpit);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Customize);
    TVR_CHECK(!session.menuPanel().buttons.empty() &&
              session.menuPanel().buttons[0].label.find("Mirror Charm") != std::string::npos);
    TVR_CHECK(session.config().cockpitCustom.mirrorCharm == MirrorCharmStyle::RedTsurikawa);
    {
        RenderFrameInput cabFrame;
        Pose cabCam;
        session.buildRenderFrame(cabFrame, cabCam);
        TVR_CHECK(cabFrame.course == nullptr);
        TVR_CHECK(cabFrame.cockpitCfg != nullptr);
        TVR_CHECK(cabFrame.cockpitTelemetry != nullptr);
        TVR_CHECK(!cabFrame.cars.empty() && cabFrame.cars[0].isPlayerCockpitCar);
        TVR_CHECK(isFinitePose(cabCam));
        TVR_CHECK_MSG(session.menuPanel().panelPose.position.y >= cabCam.position.y + 0.05f,
                      "cockpitPanelY=" + std::to_string(session.menuPanel().panelPose.position.y) +
                          " camY=" + std::to_string(cabCam.position.y));
        TVR_CHECK_MSG(std::abs(session.menuPanel().panelPose.position.x - cabCam.position.x) <= 0.12f,
                      "cockpitPanelX=" + std::to_string(session.menuPanel().panelPose.position.x) +
                          " camX=" + std::to_string(cabCam.position.x));
        TVR_CHECK(session.menuPanel().panelWidthMeters <= 1.0f &&
                  session.menuPanel().panelHeightMeters <= 0.65f);
    }
    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/customize_cockpit_v7.ppm",
                 render_internal::buildMenuPanelTexture(session.menuPanel()));
    }
    // Step Mirror Charm right -> HeartTsurikawa, tick a few frames & verify pendulum swing responds
    pulseStickHoriz(session, audio, dt90, +0.9f);
    TVR_CHECK(session.config().cockpitCustom.mirrorCharm == MirrorCharmStyle::HeartTsurikawa);
    float maxCharmSwing = 0.0f;
    for (int f = 0; f < 10; ++f) {
        session.tick(dt90, VrRawInput{}, nullptr, &audio);
        maxCharmSwing = std::max(maxCharmSwing,
                                 std::abs(session.cockpitTelemetry().charmSwingRollRad) +
                                     std::abs(session.cockpitTelemetry().charmSwingPitchRad));
    }
    TVR_CHECK_MSG(maxCharmSwing > 0.01f, "maxCharmSwing=" + std::to_string(maxCharmSwing));
    pulseStickHoriz(session, audio, dt90, -0.9f);     // Step back left -> RedTsurikawa
    TVR_CHECK(session.config().cockpitCustom.mirrorCharm == MirrorCharmStyle::RedTsurikawa);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // Leave at HeartTsurikawa for settings round-trip check
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 1: wheel style
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 2: glove style
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 3: switch style
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 4: shift knob style
    pulseStickDown(session, audio, dt90, 1);
    pulseStickHoriz(session, audio, dt90, +0.9f);     // 5: dash trim style
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);              // 6: dash mascot ON
    TVR_CHECK(session.config().cockpitCustom.wheelStyle != SteeringWheelStyle::StockJdm);
    TVR_CHECK(session.config().cockpitCustom.gloveStyle != GloveStyle::ClassicRedBlack);
    TVR_CHECK(session.config().cockpitCustom.switchStyle != SwitchPanelStyle::Stock);
    TVR_CHECK(session.config().cockpitCustom.shiftKnobStyle != ShiftKnobStyle::Stock);
    TVR_CHECK(session.config().cockpitCustom.dashTrimStyle != DashTrimStyle::Stock);
    TVR_CHECK(session.config().cockpitCustom.accDashMascot);
    if (!exportUiDir.empty()) {
        const RgbaTexture custCabTex = render_internal::buildMenuPanelTexture(session.menuPanel());
        writePpm(exportUiDir + "/customize_cockpit.ppm", custCabTex);
        writePpm(exportUiDir + "/customize_cockpit_v8.ppm", custCabTex);
    }
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> MusicPlayer (index 4): paginated 26+ track library, Import picker, custom WAV auto-next
    bool pickMusicFired = false;
    session.onRequestPickMusicFile = [&]() { pickMusicFired = true; };

    pulseStickDown(session, audio, dt90, 4);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::MusicPlayer);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Music);
    TVR_CHECK_MSG(session.musicTracks().size() >= 26,
                  "musicTracks=" + std::to_string(session.musicTracks().size()));
    if (!exportUiDir.empty()) {
        const RgbaTexture musicLibTex = render_internal::buildMenuPanelTexture(session.menuPanel());
        writePpm(exportUiDir + "/music_player.ppm", musicLibTex);
        writePpm(exportUiDir + "/music_library_v7.ppm", musicLibTex);
        writePpm(exportUiDir + "/music_library_v8.ppm", musicLibTex);
    }
    const std::string page0FirstTrack =
        (session.menuPanel().buttons.size() > 6) ? session.menuPanel().buttons[6].label : "";
    const uint32_t trackBefore = session.config().selectedMusicTrackIndex;
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);  // 1: Next Track
    TVR_CHECK(session.config().selectedMusicTrackIndex != trackBefore);
    pulseStickDown(session, audio, dt90, 3);
    pulsePrimaryA(session, audio, dt90);  // 4: Import MP3/WAV from Quest Files...
    TVR_CHECK(pickMusicFired);
    // Advance pagination button (index = buttons.size() - 2)
    const int pageBtnIdx = static_cast<int>(session.menuPanel().buttons.size()) - 2;
    if (pageBtnIdx > 4) {
        pulseStickDown(session, audio, dt90, pageBtnIdx - 4);
        pulsePrimaryA(session, audio, dt90);
        const std::string page1FirstTrack =
            (session.menuPanel().buttons.size() > 6) ? session.menuPanel().buttons[6].label : "";
        TVR_CHECK_MSG(!page1FirstTrack.empty() && page1FirstTrack != page0FirstTrack,
                      "page0=" + page0FirstTrack + " page1=" + page1FirstTrack);
    }
    // Import short WAV -> drain audio -> verify Auto-Next advances track cleanly
    session.onExternalMusicImported(tmpShortWavPath.string());
    session.tick(dt90, VrRawInput{}, nullptr, &audio);
    TVR_CHECK(session.config().selectedCustomMusicPath == tmpShortWavPath.string());
    std::vector<float> drainBuf(1024 * 2, 0.0f);
    for (int blk = 0; blk < 30 && !audio.hasMusicTrackFinished(); ++blk) {
        audio.renderMix(drainBuf.data(), 1024);
    }
    TVR_CHECK(audio.hasMusicTrackFinished());
    session.tick(dt90, VrRawInput{}, nullptr, &audio);
    TVR_CHECK_MSG(session.config().selectedCustomMusicPath != tmpShortWavPath.string(),
                  "Auto-Next should advance past finished custom WAV");
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // v7: Verify user_settings.cfg persistence round-trip
    TVR_CHECK(session.saveSettings());
    TVR_CHECK(std::filesystem::exists(tmpSettingsPath));
    {
        GameConfig cfg2;
        cfg2.extraDiscPaths.push_back(discPath);
        cfg2.settingsFilePath = tmpSettingsPath.string();
        GameSession session2;
        TVR_REQUIRE(session2.initialize(cfg2));
        TVR_CHECK(session2.config().playerCarCustom.useCustomPaint ==
                  session.config().playerCarCustom.useCustomPaint);
        TVR_CHECK(session2.config().playerCarCustom.rimStyle ==
                  session.config().playerCarCustom.rimStyle);
        TVR_CHECK(session2.config().playerCarCustom.customDecalNumber ==
                  session.config().playerCarCustom.customDecalNumber);
        TVR_CHECK(session2.config().cockpitCustom.mirrorCharm ==
                  session.config().cockpitCustom.mirrorCharm);
        TVR_CHECK(session2.config().cockpitCustom.wheelStyle ==
                  session.config().cockpitCustom.wheelStyle);
        session2.shutdown();
    }

    // TitleScreen -> OptionsMenu (index 6) -> Back
    pulseStickDown(session, audio, dt90, 6);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::OptionsMenu);
    TVR_CHECK(std::abs(session.menuPanel().panelPose.position.z) <= 1.45f);
    pulseSecondaryB(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::TitleScreen);

    // TitleScreen -> MainMenu (index 0) -> export MainMenu -> beginRaceLoad() -> Loading
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::MainMenu);
    TVR_CHECK(session.menuPanel().windowMovable && session.menuPanel().showWindowChrome);
    TVR_CHECK(std::abs(session.menuPanel().panelPose.position.z) <= 1.45f);
    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/main_menu.ppm",
                 render_internal::buildMenuPanelTexture(session.menuPanel()));
    }
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::Loading);
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Loading);

    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/loading_screen.ppm",
                 render_internal::buildMenuPanelTexture(session.menuPanel()));
    }

    // Step through non-blocking Loading -> RaceCountdown
    for (int i = 0; i < 60 && session.screen() == AppScreen::Loading; ++i) {
        session.tick(dt90, VrRawInput{}, nullptr, &audio);
    }
    TVR_CHECK(session.screen() == AppScreen::RaceCountdown);

    // Step through 3.0s RaceCountdown with rotated headPose & throttle -> Racing
    VrRawInput countdownVr{};
    countdownVr.headPose = Pose{Quat::fromAxisAngle({0.0f, 1.0f, 0.0f}, 0.65f), {0.1f, 0.2f, 0.0f}};
    countdownVr.rightHand.active = true;
    countdownVr.rightHand.trigger = 1.0f;
    countdownVr.leftHand.active = true;
    for (int i = 0; i < 300 && session.screen() == AppScreen::RaceCountdown; ++i) {
        session.tick(dt90, countdownVr, nullptr, &audio);
    }
    TVR_CHECK(session.screen() == AppScreen::Racing);

    // First Racing tick triggers auto-recenter + shows first-race controls hint
    HapticPulse haptics{};
    session.tick(dt90, countdownVr, &haptics, &audio);
    TVR_CHECK(std::abs(session.vrInput().seatCalibration().yawOffsetRad - 0.65f) < 0.05f);

    for (int f = 1; f < 180; ++f) {
        session.tick(dt90, countdownVr, &haptics, &audio);
    }

    RenderFrameInput frame;
    Pose camAnchor;
    session.buildRenderFrame(frame, camAnchor);
    TVR_CHECK(frame.course != nullptr);
    TVR_CHECK(frame.cars.size() >= 2);
    TVR_CHECK(frame.cockpitCfg != nullptr);
    TVR_CHECK(frame.cockpitTelemetry != nullptr);
    TVR_CHECK(frame.showControlsHintOverlay);
    TVR_CHECK(frame.showRaceHud);
    TVR_CHECK(frame.minimapCars.size() == 4);
    int minimapPlayerCount = 0;
    for (const auto& dot : frame.minimapCars) {
        if (dot.isPlayer) ++minimapPlayerCount;
    }
    TVR_CHECK(minimapPlayerCount == 1);

    const RgbaTexture timingHud = render_internal::buildRaceTimingHudTexture(*frame.cockpitTelemetry);
    TVR_CHECK(timingHud.valid() && timingHud.width == 512 && timingHud.height == 160);
    const render_internal::MinimapBakeData minimapBase = render_internal::bakeCourseMinimapBase(*frame.course);
    TVR_CHECK(minimapBase.valid && minimapBase.baseTex.valid());
    const RgbaTexture minimapHud = render_internal::compositeTrackMinimapTexture(minimapBase, frame.minimapCars);
    TVR_CHECK(minimapHud.valid() && minimapHud.width == 256 && minimapHud.height == 256);
    const RgbaTexture dashHud = render_internal::buildDashTelemetryHudTexture(*frame.cockpitTelemetry);
    TVR_CHECK(dashHud.valid() && dashHud.width == 512 && dashHud.height == 128);
    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/hud_timing.ppm", timingHud);
        writePpm(exportUiDir + "/hud_minimap_gv.ppm", minimapHud);
        writePpm(exportUiDir + "/hud_dash_telemetry.ppm", dashHud);
    }

    TVR_CHECK(isFinitePose(camAnchor));
    TVR_CHECK(isFinitePose(frame.playerCarBodyPose));
    TVR_CHECK(session.cockpitTelemetry().speedKmh > 10.0f);

    for (const auto& carInst : frame.cars) {
        TVR_CHECK(carInst.model != nullptr);
        TVR_CHECK(!carInst.model->spec.isTrophyProp);
        TVR_CHECK(carInst.renderWheels);
        TVR_CHECK(isFinitePose(carInst.bodyPose));
        for (size_t wi = 0; wi < 4; ++wi) {
            const auto& wp = carInst.wheelPoses[wi];
            TVR_CHECK(isFinitePose(wp));
            // #101: Verify flush wheel alignment with bodyPose + wheelOffsets[w] (within suspension travel)
            const Vec3 expectedWheelPos = carInst.bodyPose.transformPoint(carInst.model->wheelOffsets[wi]);
            const float wheelDelta = (wp.position - expectedWheelPos).length();
            TVR_CHECK_MSG(wheelDelta <= 0.08f, "wheelDelta=" + std::to_string(wheelDelta));
        }
    }

    // #101/#105: Left Y (secondaryButton) opens PauseMenu in race, anchored to lastCameraAnchor
    VrRawInput pauseYVr = countdownVr;
    pauseYVr.leftHand.secondaryButton = true;
    session.tick(dt90, pauseYVr, &haptics, &audio);
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);
    TVR_CHECK(session.isInRaceOverlayScreen());
    if (!exportUiDir.empty()) {
        writePpm(exportUiDir + "/pause_menu.ppm",
                 render_internal::buildMenuPanelTexture(session.menuPanel()));
    }
    const float pauseAnchorDist =
        (session.menuPanel().panelPose.position - session.lastCameraAnchor().position).length();
    TVR_CHECK_MSG(pauseAnchorDist <= 1.50f, "pauseAnchorDist=" + std::to_string(pauseAnchorDist));

    // v7 PauseMenu: 1=CustomizeCockpit, 2=CustomizeCar, 3=ControlsTutorial, 4=OptionsMenu, 5=MusicPlayer
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::CustomizeCockpit);
    TVR_CHECK(session.isInRaceOverlayScreen());
    {
        RenderFrameInput pauseCab{};
        Pose pauseCabCam{};
        session.buildRenderFrame(pauseCab, pauseCabCam);
        TVR_CHECK(pauseCab.cockpitCfg != nullptr && pauseCab.cockpitTelemetry != nullptr);
    }
    pulseSecondaryB(session, audio, dt90);  // Back to PauseMenu
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);

    pulseStickDown(session, audio, dt90, 2);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::CustomizeCar);
    {
        RenderFrameInput pauseCar{};
        Pose pauseCarCam{};
        session.buildRenderFrame(pauseCar, pauseCarCam);
        TVR_CHECK(pauseCar.showShowroomTurntable && !pauseCar.cars.empty() && pauseCar.cars[0].renderWheels);
    }
    pulseSecondaryB(session, audio, dt90);  // Back to PauseMenu
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);
    TVR_CHECK(session.isInRaceOverlayScreen());

    pulseStickDown(session, audio, dt90, 3);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::ControlsTutorial);
    TVR_CHECK(session.isInRaceOverlayScreen());
    TVR_CHECK((session.menuPanel().panelPose.position - session.lastCameraAnchor().position).length() <= 1.50f);
    pulsePrimaryA(session, audio, dt90);  // Back to PauseMenu
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);

    pulseStickDown(session, audio, dt90, 4);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::OptionsMenu);
    TVR_CHECK(session.isInRaceOverlayScreen());
    TVR_CHECK((session.menuPanel().panelPose.position - session.lastCameraAnchor().position).length() <= 1.50f);
    pulseSecondaryB(session, audio, dt90);  // Back to PauseMenu
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);

    pulseStickDown(session, audio, dt90, 5);
    pulsePrimaryA(session, audio, dt90);
    TVR_CHECK(session.screen() == AppScreen::MusicPlayer);
    TVR_CHECK(session.isInRaceOverlayScreen());
    TVR_CHECK(session.menuPanel().kind == MenuPanelKind::Music);
    const uint32_t pauseTrackBefore = session.config().selectedMusicTrackIndex;
    pulseStickDown(session, audio, dt90, 1);
    pulsePrimaryA(session, audio, dt90);  // Next Track inside PauseMenu -> MusicPlayer
    TVR_CHECK(session.config().selectedMusicTrackIndex != pauseTrackBefore);
    pulseSecondaryB(session, audio, dt90);  // Back to PauseMenu
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);

    pulseSecondaryB(session, audio, dt90);  // Resume Racing via B
    TVR_CHECK(session.screen() == AppScreen::Racing);
    TVR_CHECK(!session.isInRaceOverlayScreen());

    // Also test Left Menu button opening PauseMenu
    VrRawInput pauseMenuVr = countdownVr;
    pauseMenuVr.leftHand.menuButton = true;
    session.tick(dt90, pauseMenuVr, &haptics, &audio);
    TVR_CHECK(session.screen() == AppScreen::PauseMenu);

    VrMenuPanelState resultsPanel{};
    resultsPanel.visible = true;
    resultsPanel.kind = MenuPanelKind::Results;
    resultsPanel.title = "RACE FINISHED";
    resultsPanel.subtitle = "GRAND VALLEY SPEEDWAY I";
    resultsPanel.infoLines = {"1. P1 RX7 Aspec LM", "2. P2 ROADSTER", "BEST LAP: 1:48.20"};
    resultsPanel.buttons = {{"RACE AGAIN", "", false, false, true}, {"MAIN MENU", "", false, false, true}};
    const RgbaTexture resTex = render_internal::buildMenuPanelTexture(resultsPanel);
    TVR_CHECK(resTex.valid());
    TVR_CHECK_MSG(resTex.width == 1536 && resTex.height == 1024,
                  "menuTex=" + std::to_string(resTex.width) + "x" + std::to_string(resTex.height));

    // 3. v8 Demo Autopilot end-to-end 7-Act choreography check
    {
        GameConfig demoCfg;
        demoCfg.extraDiscPaths.push_back(discPath);
        demoCfg.settingsFilePath = tmpSettingsPath.string();
        demoCfg.demoAutopilotEnabled = true;
        GameSession demoSess;
        TVR_REQUIRE(demoSess.initialize(demoCfg));
        TVR_CHECK(demoSess.isDemoAutopilotActive());

        std::set<std::string> visitedChapters;
        float maxDemoRaceSpeedKmh = 0.0f;
        bool sawAutopilotHandsOnWheel = false;
        for (int step = 0; step < 2100; ++step) {
            demoSess.tick(0.05f, VrRawInput{}, nullptr, &audio);
            visitedChapters.insert(demoSess.demoChapterName());
            TVR_CHECK(isFinitePose(demoSess.demoHeadPose()));
            if (demoSess.demoChapterName() == "06_LiveRaceAutopilot") {
                maxDemoRaceSpeedKmh =
                    std::max(maxDemoRaceSpeedKmh, demoSess.cockpitTelemetry().speedKmh);
                RenderFrameInput rf;
                Pose rfCam;
                demoSess.buildRenderFrame(rf, rfCam);
                if (rf.cockpitTelemetry != nullptr &&
                    rf.cockpitTelemetry->leftHandGrabbed &&
                    rf.cockpitTelemetry->rightHandGrabbed) {
                    sawAutopilotHandsOnWheel = true;
                }
            }
            if (demoSess.isDemoAutopilotComplete()) {
                break;
            }
        }
        const char* expectedChapters[] = {
            "01_Title_Windows",     "02_Showroom",        "03_CustomizeCar",
            "04_LiveCabStudio",     "05_MusicLibrary",    "06_LiveRaceAutopilot",
            "07_Pause_Guide_Finale"};
        for (const char* ch : expectedChapters) {
            TVR_CHECK_MSG(visitedChapters.count(ch) == 1,
                          std::string("Missing demo chapter: ") + ch);
        }
        TVR_CHECK_MSG(maxDemoRaceSpeedKmh > 60.0f,
                      "maxDemoRaceSpeedKmh=" + std::to_string(maxDemoRaceSpeedKmh));
        TVR_CHECK(sawAutopilotHandsOnWheel);
        TVR_CHECK(demoSess.isDemoAutopilotComplete());
        demoSess.shutdown();
    }

    audio.shutdown();
    session.shutdown();
    std::filesystem::remove_all(tmpV7Dir, tmpEc);

    if (failureCount() != 0) {
        std::cerr << "test_game_session FAILED with " << failureCount() << " failures\n";
        return 1;
    }
    std::cout << "test_game_session PASSED (splash=640x480, logo=141x53, menu=1536x1024, v8 demo OK, speed="
              << session.cockpitTelemetry().speedKmh << " km/h)\n";
    return 0;
}
