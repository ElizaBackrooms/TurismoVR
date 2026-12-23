#pragma once

#ifndef TURISMO_HOST_BUILD

#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <GLES3/gl32.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "turismo/renderer.h"
#include "turismo/types.h"
#include "turismo/vr_input.h"

namespace turismo {

struct EyeSwapchain {
    XrSwapchain handle = XR_NULL_HANDLE;
    int32_t width = 0;
    int32_t height = 0;
    std::vector<XrSwapchainImageOpenGLESKHR> images;
    std::vector<GLuint> depthBuffers;
    std::vector<GLuint> framebuffers;
};

class OpenXrSession {
public:
    using FrameCallback = std::function<void(
        double predictedDisplayTimeSec,
        const VrRawInput& input,
        const std::array<XrView, 2>& eyeViews,
        const std::array<EyeSwapchain, 2>& swapchains,
        const std::array<uint32_t, 2>& imageIndices)>;

    bool initialize(android_app* app);
    void shutdown();

    void pollEvents(bool& outExitRequested);
    bool isSessionRunning() const { return sessionRunning_; }
    bool isFocused() const { return sessionState_ == XR_SESSION_STATE_FOCUSED; }

    // Runs one OpenXR wait/begin/render/end frame. Returns true if rendered.
    bool renderFrame(
        const std::function<void(double predictedTimeSec, const VrRawInput& rawInput)>& onPrepareFrame,
        const std::function<void(uint32_t eyeIndex, const XrView& xrView, GLuint fbo, int width, int height)>& onRenderEye);

    void applyHaptics(const HapticPulse& pulse);
    float currentRefreshRateHz() const { return currentRefreshRateHz_; }

private:
    bool initEgl();
    void shutdownEgl();
    bool createInstance(android_app* app);
    bool createSession();
    bool createActions();
    bool createSwapchains();
    void destroySwapchains();
    void createPerfSettings();
    void configureDisplayRefreshRate();
    void sampleInput(XrTime predictedTime, VrRawInput& outInput);

    EGLDisplay eglDisplay_ = EGL_NO_DISPLAY;
    EGLConfig eglConfig_ = nullptr;
    EGLContext eglContext_ = EGL_NO_CONTEXT;
    EGLSurface eglSurface_ = EGL_NO_SURFACE;

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSession session_ = XR_NULL_HANDLE;
    XrSpace localSpace_ = XR_NULL_HANDLE;
    XrSpace viewSpace_ = XR_NULL_HANDLE;

    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning_ = false;
    bool hasRefreshRateExt_ = false;
    bool hasPerfSettingsExt_ = false;
    float currentRefreshRateHz_ = 90.0f;

    std::array<XrViewConfigurationView, 2> viewConfigs_{};
    std::array<EyeSwapchain, 2> swapchains_{};

    // OpenXR Actions for Oculus Touch controllers
    XrActionSet actionSet_ = XR_NULL_HANDLE;
    std::array<XrPath, 2> handPaths_{};
    XrAction aimPoseAction_ = XR_NULL_HANDLE;
    XrAction gripPoseAction_ = XR_NULL_HANDLE;
    XrAction thumbstickAction_ = XR_NULL_HANDLE;
    XrAction thumbstickClickAction_ = XR_NULL_HANDLE;
    XrAction triggerAction_ = XR_NULL_HANDLE;
    XrAction squeezeAction_ = XR_NULL_HANDLE;
    XrAction leftXAction_ = XR_NULL_HANDLE;
    XrAction leftYAction_ = XR_NULL_HANDLE;
    XrAction leftMenuAction_ = XR_NULL_HANDLE;
    XrAction rightAAction_ = XR_NULL_HANDLE;
    XrAction rightBAction_ = XR_NULL_HANDLE;
    XrAction hapticAction_ = XR_NULL_HANDLE;
    std::array<XrSpace, 2> aimSpaces_{};
    std::array<XrSpace, 2> gripSpaces_{};
};

}  // namespace turismo

#endif  // TURISMO_HOST_BUILD
