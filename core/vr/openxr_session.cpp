#ifndef TURISMO_HOST_BUILD

#include "openxr_session.h"

#include <EGL/eglext.h>
#include <android/log.h>

#include <algorithm>
#include <cstring>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "TurismoVR", __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, "TurismoVR", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "TurismoVR", __VA_ARGS__)

namespace turismo {

namespace {

Pose xrPoseToTurismoPose(const XrPosef& p) {
    return {
        Quat{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w}.normalized(),
        Vec3{p.position.x, p.position.y, p.position.z}
    };
}

}  // namespace

bool OpenXrSession::initialize(android_app* app) {
    if (!app || !app->activity) {
        return false;
    }

    PFN_xrInitializeLoaderKHR initLoader = nullptr;
    if (XR_SUCCEEDED(xrGetInstanceProcAddr(
            XR_NULL_HANDLE, "xrInitializeLoaderKHR",
            reinterpret_cast<PFN_xrVoidFunction*>(&initLoader))) &&
        initLoader != nullptr) {
        XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
        loaderInfo.applicationVM = app->activity->vm;
        loaderInfo.applicationContext = app->activity->clazz;
        if (XR_FAILED(initLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)))) {
            LOGE("xrInitializeLoaderKHR failed");
            return false;
        }
    }

    if (!initEgl()) {
        return false;
    }
    if (!createInstance(app)) {
        shutdown();
        return false;
    }
    if (!createSession()) {
        shutdown();
        return false;
    }
    if (!createActions()) {
        shutdown();
        return false;
    }
    if (!createSwapchains()) {
        shutdown();
        return false;
    }

    configureDisplayRefreshRate();
    LOGI("OpenXR session initialized (refresh=%.1f Hz)", currentRefreshRateHz_);
    return true;
}

void OpenXrSession::shutdown() {
    destroySwapchains();

    for (auto& s : aimSpaces_) {
        if (s != XR_NULL_HANDLE) { xrDestroySpace(s); s = XR_NULL_HANDLE; }
    }
    for (auto& s : gripSpaces_) {
        if (s != XR_NULL_HANDLE) { xrDestroySpace(s); s = XR_NULL_HANDLE; }
    }
    if (actionSet_ != XR_NULL_HANDLE) {
        xrDestroyActionSet(actionSet_);
        actionSet_ = XR_NULL_HANDLE;
    }
    if (viewSpace_ != XR_NULL_HANDLE) {
        xrDestroySpace(viewSpace_);
        viewSpace_ = XR_NULL_HANDLE;
    }
    if (localSpace_ != XR_NULL_HANDLE) {
        xrDestroySpace(localSpace_);
        localSpace_ = XR_NULL_HANDLE;
    }
    if (session_ != XR_NULL_HANDLE) {
        xrDestroySession(session_);
        session_ = XR_NULL_HANDLE;
    }
    if (instance_ != XR_NULL_HANDLE) {
        xrDestroyInstance(instance_);
        instance_ = XR_NULL_HANDLE;
    }

    sessionRunning_ = false;
    sessionState_ = XR_SESSION_STATE_UNKNOWN;
    shutdownEgl();
}

bool OpenXrSession::initEgl() {
    eglDisplay_ = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (eglDisplay_ == EGL_NO_DISPLAY) {
        LOGE("eglGetDisplay failed");
        return false;
    }
    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(eglDisplay_, &major, &minor)) {
        LOGE("eglInitialize failed");
        return false;
    }

    const EGLint configAttribs[] = {
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 0,
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
        EGL_NONE
    };
    EGLint numConfigs = 0;
    if (!eglChooseConfig(eglDisplay_, configAttribs, &eglConfig_, 1, &numConfigs) || numConfigs < 1) {
        LOGE("eglChooseConfig failed");
        return false;
    }

    const EGLint ctxAttribs32[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_CONTEXT_MINOR_VERSION, 2,
        EGL_NONE
    };
    eglContext_ = eglCreateContext(eglDisplay_, eglConfig_, EGL_NO_CONTEXT, ctxAttribs32);
    if (eglContext_ == EGL_NO_CONTEXT) {
        const EGLint ctxAttribs30[] = {
            EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL_NONE
        };
        eglContext_ = eglCreateContext(eglDisplay_, eglConfig_, EGL_NO_CONTEXT, ctxAttribs30);
    }
    if (eglContext_ == EGL_NO_CONTEXT) {
        LOGE("eglCreateContext failed");
        return false;
    }

    const EGLint pbufferAttribs[] = {
        EGL_WIDTH, 16,
        EGL_HEIGHT, 16,
        EGL_NONE
    };
    eglSurface_ = eglCreatePbufferSurface(eglDisplay_, eglConfig_, pbufferAttribs);
    if (eglSurface_ == EGL_NO_SURFACE) {
        LOGE("eglCreatePbufferSurface failed");
        return false;
    }
    if (!eglMakeCurrent(eglDisplay_, eglSurface_, eglSurface_, eglContext_)) {
        LOGE("eglMakeCurrent failed");
        return false;
    }
    return true;
}

void OpenXrSession::shutdownEgl() {
    if (eglDisplay_ != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (eglSurface_ != EGL_NO_SURFACE) {
            eglDestroySurface(eglDisplay_, eglSurface_);
            eglSurface_ = EGL_NO_SURFACE;
        }
        if (eglContext_ != EGL_NO_CONTEXT) {
            eglDestroyContext(eglDisplay_, eglContext_);
            eglContext_ = EGL_NO_CONTEXT;
        }
        eglTerminate(eglDisplay_);
        eglDisplay_ = EGL_NO_DISPLAY;
    }
}

bool OpenXrSession::createInstance(android_app* app) {
    uint32_t extCount = 0;
    if (XR_FAILED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr))) {
        return false;
    }
    std::vector<XrExtensionProperties> exts(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
    if (XR_FAILED(xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data()))) {
        return false;
    }

    auto hasExtension = [&](const char* name) {
        return std::any_of(exts.begin(), exts.end(), [&](const XrExtensionProperties& e) {
            return std::strcmp(e.extensionName, name) == 0;
        });
    };

    std::vector<const char*> enabledExts;
    enabledExts.push_back(XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME);
    enabledExts.push_back(XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME);
    hasRefreshRateExt_ = hasExtension(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    if (hasRefreshRateExt_) {
        enabledExts.push_back(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
    }
    hasPerfSettingsExt_ = hasExtension(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    if (hasPerfSettingsExt_) {
        enabledExts.push_back(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
    }

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = app->activity->vm;
    androidInfo.applicationActivity = app->activity->clazz;

    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    createInfo.next = &androidInfo;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
    createInfo.enabledExtensionNames = enabledExts.data();
    std::strncpy(createInfo.applicationInfo.applicationName, "TurismoVR", XR_MAX_APPLICATION_NAME_SIZE - 1);
    createInfo.applicationInfo.applicationVersion = 1;
    std::strncpy(createInfo.applicationInfo.engineName, "TurismoVR", XR_MAX_ENGINE_NAME_SIZE - 1);
    createInfo.applicationInfo.engineVersion = 1;
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;

    if (XR_FAILED(xrCreateInstance(&createInfo, &instance_))) {
        LOGE("xrCreateInstance failed");
        return false;
    }
    return true;
}

bool OpenXrSession::createSession() {
    XrSystemGetInfo sysInfo{XR_TYPE_SYSTEM_GET_INFO};
    sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    if (XR_FAILED(xrGetSystem(instance_, &sysInfo, &systemId_))) {
        LOGE("xrGetSystem failed");
        return false;
    }

    PFN_xrGetOpenGLESGraphicsRequirementsKHR getReqs = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(
            instance_, "xrGetOpenGLESGraphicsRequirementsKHR",
            reinterpret_cast<PFN_xrVoidFunction*>(&getReqs))) ||
        getReqs == nullptr) {
        LOGE("xrGetOpenGLESGraphicsRequirementsKHR unavailable");
        return false;
    }

    XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    if (XR_FAILED(getReqs(instance_, systemId_, &reqs))) {
        LOGE("xrGetOpenGLESGraphicsRequirementsKHR failed");
        return false;
    }

    XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
    binding.display = eglDisplay_;
    binding.config = eglConfig_;
    binding.context = eglContext_;

    XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
    sessionInfo.next = &binding;
    sessionInfo.systemId = systemId_;
    if (XR_FAILED(xrCreateSession(instance_, &sessionInfo, &session_))) {
        LOGE("xrCreateSession failed");
        return false;
    }

    XrReferenceSpaceCreateInfo localInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    localInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    localInfo.poseInReferenceSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    if (XR_FAILED(xrCreateReferenceSpace(session_, &localInfo, &localSpace_))) {
        LOGE("xrCreateReferenceSpace(LOCAL) failed");
        return false;
    }

    XrReferenceSpaceCreateInfo viewInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    viewInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    viewInfo.poseInReferenceSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
    if (XR_FAILED(xrCreateReferenceSpace(session_, &viewInfo, &viewSpace_))) {
        LOGE("xrCreateReferenceSpace(VIEW) failed");
        return false;
    }
    return true;
}

bool OpenXrSession::createActions() {
    XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
    std::strncpy(setInfo.actionSetName, "driving", XR_MAX_ACTION_SET_NAME_SIZE - 1);
    std::strncpy(setInfo.localizedActionSetName, "Driving", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE - 1);
    setInfo.priority = 0;
    if (XR_FAILED(xrCreateActionSet(instance_, &setInfo, &actionSet_))) {
        return false;
    }

    xrStringToPath(instance_, "/user/hand/left", &handPaths_[0]);
    xrStringToPath(instance_, "/user/hand/right", &handPaths_[1]);

    auto makeAction = [&](const char* name, const char* locName, XrActionType type,
                          uint32_t subPathCount, const XrPath* subPaths, XrAction& out) {
        XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
        info.actionType = type;
        std::strncpy(info.actionName, name, XR_MAX_ACTION_NAME_SIZE - 1);
        std::strncpy(info.localizedActionName, locName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE - 1);
        info.countSubactionPaths = subPathCount;
        info.subactionPaths = subPaths;
        return XR_SUCCEEDED(xrCreateAction(actionSet_, &info, &out));
    };

    if (!makeAction("aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT, 2, handPaths_.data(), aimPoseAction_) ||
        !makeAction("grip_pose", "Grip Pose", XR_ACTION_TYPE_POSE_INPUT, 2, handPaths_.data(), gripPoseAction_) ||
        !makeAction("thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, 2, handPaths_.data(), thumbstickAction_) ||
        !makeAction("thumbstick_click", "Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT, 2, handPaths_.data(), thumbstickClickAction_) ||
        !makeAction("trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT, 2, handPaths_.data(), triggerAction_) ||
        !makeAction("squeeze", "Grip", XR_ACTION_TYPE_FLOAT_INPUT, 2, handPaths_.data(), squeezeAction_) ||
        !makeAction("x_button", "X Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 0, nullptr, leftXAction_) ||
        !makeAction("y_button", "Y Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 0, nullptr, leftYAction_) ||
        !makeAction("menu_button", "Menu Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 0, nullptr, leftMenuAction_) ||
        !makeAction("a_button", "A Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 0, nullptr, rightAAction_) ||
        !makeAction("b_button", "B Button", XR_ACTION_TYPE_BOOLEAN_INPUT, 0, nullptr, rightBAction_) ||
        !makeAction("haptic", "Haptic", XR_ACTION_TYPE_VIBRATION_OUTPUT, 2, handPaths_.data(), hapticAction_)) {
        return false;
    }

    auto pathOf = [&](const char* str) {
        XrPath p = XR_NULL_PATH;
        xrStringToPath(instance_, str, &p);
        return p;
    };

    std::vector<XrActionSuggestedBinding> bindings = {
        {aimPoseAction_, pathOf("/user/hand/left/input/aim/pose")},
        {aimPoseAction_, pathOf("/user/hand/right/input/aim/pose")},
        {gripPoseAction_, pathOf("/user/hand/left/input/grip/pose")},
        {gripPoseAction_, pathOf("/user/hand/right/input/grip/pose")},
        {thumbstickAction_, pathOf("/user/hand/left/input/thumbstick")},
        {thumbstickAction_, pathOf("/user/hand/right/input/thumbstick")},
        {thumbstickClickAction_, pathOf("/user/hand/left/input/thumbstick/click")},
        {thumbstickClickAction_, pathOf("/user/hand/right/input/thumbstick/click")},
        {triggerAction_, pathOf("/user/hand/left/input/trigger/value")},
        {triggerAction_, pathOf("/user/hand/right/input/trigger/value")},
        {squeezeAction_, pathOf("/user/hand/left/input/squeeze/value")},
        {squeezeAction_, pathOf("/user/hand/right/input/squeeze/value")},
        {leftXAction_, pathOf("/user/hand/left/input/x/click")},
        {leftYAction_, pathOf("/user/hand/left/input/y/click")},
        {leftMenuAction_, pathOf("/user/hand/left/input/menu/click")},
        {rightAAction_, pathOf("/user/hand/right/input/a/click")},
        {rightBAction_, pathOf("/user/hand/right/input/b/click")},
        {hapticAction_, pathOf("/user/hand/left/output/haptic")},
        {hapticAction_, pathOf("/user/hand/right/output/haptic")},
    };

    XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
    suggested.interactionProfile = pathOf("/interaction_profiles/oculus/touch_controller");
    suggested.suggestedBindings = bindings.data();
    suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
    if (XR_FAILED(xrSuggestInteractionProfileBindings(instance_, &suggested))) {
        LOGW("xrSuggestInteractionProfileBindings failed for oculus touch");
    }

    XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = 1;
    attachInfo.actionSets = &actionSet_;
    if (XR_FAILED(xrAttachSessionActionSets(session_, &attachInfo))) {
        return false;
    }

    for (size_t i = 0; i < 2; ++i) {
        XrActionSpaceCreateInfo aimInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        aimInfo.action = aimPoseAction_;
        aimInfo.subactionPath = handPaths_[i];
        aimInfo.poseInActionSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        xrCreateActionSpace(session_, &aimInfo, &aimSpaces_[i]);

        XrActionSpaceCreateInfo gripInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        gripInfo.action = gripPoseAction_;
        gripInfo.subactionPath = handPaths_[i];
        gripInfo.poseInActionSpace = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        xrCreateActionSpace(session_, &gripInfo, &gripSpaces_[i]);
    }
    return true;
}

bool OpenXrSession::createSwapchains() {
    uint32_t viewCount = 0;
    xrEnumerateViewConfigurationViews(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                      0, &viewCount, nullptr);
    if (viewCount < 2) {
        return false;
    }
    std::vector<XrViewConfigurationView> configs(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    xrEnumerateViewConfigurationViews(instance_, systemId_, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                      viewCount, &viewCount, configs.data());
    viewConfigs_[0] = configs[0];
    viewConfigs_[1] = configs[1];

    uint32_t fmtCount = 0;
    xrEnumerateSwapchainFormats(session_, 0, &fmtCount, nullptr);
    std::vector<int64_t> formats(fmtCount);
    xrEnumerateSwapchainFormats(session_, fmtCount, &fmtCount, formats.data());

    int64_t chosenFormat = GL_RGBA8;
    for (int64_t preferred : {int64_t{GL_SRGB8_ALPHA8}, int64_t{GL_RGBA8}}) {
        if (std::find(formats.begin(), formats.end(), preferred) != formats.end()) {
            chosenFormat = preferred;
            break;
        }
    }

    for (uint32_t eye = 0; eye < 2; ++eye) {
        auto& sc = swapchains_[eye];
        const uint32_t recW = viewConfigs_[eye].recommendedImageRectWidth;
        const uint32_t recH = viewConfigs_[eye].recommendedImageRectHeight;
        auto round16 = [](uint32_t v) -> int32_t {
            return static_cast<int32_t>(((v + 8u) / 16u) * 16u);
        };
        sc.width = std::min<int32_t>(
            1680, std::max<int32_t>(16, round16(static_cast<uint32_t>(recW * 0.85f))));
        sc.height = std::min<int32_t>(
            1760, std::max<int32_t>(16, round16(static_cast<uint32_t>(recH * 0.85f))));
        LOGI("Eye %u swapchain: recommended=%ux%u scaled=%dx%d", eye, recW, recH, sc.width, sc.height);

        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
        info.format = chosenFormat;
        info.sampleCount = 1;
        info.width = static_cast<uint32_t>(sc.width);
        info.height = static_cast<uint32_t>(sc.height);
        info.faceCount = 1;
        info.arraySize = 1;
        info.mipCount = 1;
        if (XR_FAILED(xrCreateSwapchain(session_, &info, &sc.handle))) {
            return false;
        }

        uint32_t imgCount = 0;
        xrEnumerateSwapchainImages(sc.handle, 0, &imgCount, nullptr);
        sc.images.resize(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
        xrEnumerateSwapchainImages(
            sc.handle, imgCount, &imgCount,
            reinterpret_cast<XrSwapchainImageBaseHeader*>(sc.images.data()));

        sc.depthBuffers.resize(imgCount, 0);
        sc.framebuffers.resize(imgCount, 0);
        glGenRenderbuffers(static_cast<GLsizei>(imgCount), sc.depthBuffers.data());
        glGenFramebuffers(static_cast<GLsizei>(imgCount), sc.framebuffers.data());

        for (uint32_t i = 0; i < imgCount; ++i) {
            glBindRenderbuffer(GL_RENDERBUFFER, sc.depthBuffers[i]);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, sc.width, sc.height);

            glBindFramebuffer(GL_FRAMEBUFFER, sc.framebuffers[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                   sc.images[i].image, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                      sc.depthBuffers[i]);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    return true;
}

void OpenXrSession::destroySwapchains() {
    for (auto& sc : swapchains_) {
        if (!sc.framebuffers.empty()) {
            glDeleteFramebuffers(static_cast<GLsizei>(sc.framebuffers.size()), sc.framebuffers.data());
            sc.framebuffers.clear();
        }
        if (!sc.depthBuffers.empty()) {
            glDeleteRenderbuffers(static_cast<GLsizei>(sc.depthBuffers.size()), sc.depthBuffers.data());
            sc.depthBuffers.clear();
        }
        sc.images.clear();
        if (sc.handle != XR_NULL_HANDLE) {
            xrDestroySwapchain(sc.handle);
            sc.handle = XR_NULL_HANDLE;
        }
    }
}

void OpenXrSession::createPerfSettings() {
    if (!hasPerfSettingsExt_ || instance_ == XR_NULL_HANDLE || session_ == XR_NULL_HANDLE) {
        return;
    }
    PFN_xrPerfSettingsSetPerformanceLevelEXT setPerfLevel = nullptr;
    xrGetInstanceProcAddr(instance_, "xrPerfSettingsSetPerformanceLevelEXT",
                          reinterpret_cast<PFN_xrVoidFunction*>(&setPerfLevel));
    if (!setPerfLevel) {
        return;
    }
    const XrResult cpuRes = setPerfLevel(
        session_, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
    const XrResult gpuRes = setPerfLevel(
        session_, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
    LOGI("XR_EXT_performance_settings sustained_high cpu=%d gpu=%d",
         static_cast<int>(cpuRes), static_cast<int>(gpuRes));
}

void OpenXrSession::configureDisplayRefreshRate() {
    if (!hasRefreshRateExt_) {
        return;
    }
    PFN_xrEnumerateDisplayRefreshRatesFB enumRates = nullptr;
    PFN_xrRequestDisplayRefreshRateFB requestRate = nullptr;
    xrGetInstanceProcAddr(instance_, "xrEnumerateDisplayRefreshRatesFB",
                          reinterpret_cast<PFN_xrVoidFunction*>(&enumRates));
    xrGetInstanceProcAddr(instance_, "xrRequestDisplayRefreshRateFB",
                          reinterpret_cast<PFN_xrVoidFunction*>(&requestRate));
    if (!enumRates || !requestRate) {
        return;
    }

    uint32_t count = 0;
    if (XR_FAILED(enumRates(session_, 0, &count, nullptr)) || count == 0) {
        return;
    }
    std::vector<float> rates(count);
    if (XR_FAILED(enumRates(session_, count, &count, rates.data()))) {
        return;
    }

    float chosen = rates[0];
    for (float preferred : {90.0f, 120.0f}) {
        auto it = std::find_if(rates.begin(), rates.end(), [&](float r) {
            return std::abs(r - preferred) < 0.5f;
        });
        if (it != rates.end()) {
            chosen = *it;
            break;
        }
    }
    if (XR_SUCCEEDED(requestRate(session_, chosen))) {
        currentRefreshRateHz_ = chosen;
    }
}

void OpenXrSession::pollEvents(bool& outExitRequested) {
    outExitRequested = false;
    if (instance_ == XR_NULL_HANDLE) {
        return;
    }

    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance_, &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            auto* stateEvt = reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
            sessionState_ = stateEvt->state;
            switch (sessionState_) {
                case XR_SESSION_STATE_READY: {
                    XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
                    beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    if (XR_SUCCEEDED(xrBeginSession(session_, &beginInfo))) {
                        sessionRunning_ = true;
                        createPerfSettings();
                    }
                    break;
                }
                case XR_SESSION_STATE_STOPPING:
                    if (sessionRunning_) {
                        xrEndSession(session_);
                        sessionRunning_ = false;
                    }
                    break;
                case XR_SESSION_STATE_EXITING:
                case XR_SESSION_STATE_LOSS_PENDING:
                    sessionRunning_ = false;
                    outExitRequested = true;
                    break;
                default:
                    break;
            }
        } else if (event.type == XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB) {
            auto* rateEvt = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB*>(&event);
            currentRefreshRateHz_ = rateEvt->toDisplayRefreshRate;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void OpenXrSession::sampleInput(XrTime predictedTime, VrRawInput& outInput) {
    outInput = VrRawInput{};
    outInput.predictedDisplayTimeSec = static_cast<double>(predictedTime) * 1e-9;

    XrSpaceLocation headLoc{XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(xrLocateSpace(viewSpace_, localSpace_, predictedTime, &headLoc)) &&
        (headLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) {
        outInput.headPose = xrPoseToTurismoPose(headLoc.pose);
    }

    if (sessionState_ != XR_SESSION_STATE_FOCUSED) {
        return;
    }

    XrActiveActionSet activeSet{actionSet_, XR_NULL_PATH};
    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeSet;
    if (XR_FAILED(xrSyncActions(session_, &syncInfo))) {
        return;
    }

    auto getBool = [&](XrAction act, XrPath subPath) -> bool {
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = act;
        info.subactionPath = subPath;
        XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (XR_SUCCEEDED(xrGetActionStateBoolean(session_, &info, &state)) && state.isActive) {
            return state.currentState != XR_FALSE;
        }
        return false;
    };

    auto getFloat = [&](XrAction act, XrPath subPath) -> float {
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = act;
        info.subactionPath = subPath;
        XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
        if (XR_SUCCEEDED(xrGetActionStateFloat(session_, &info, &state)) && state.isActive) {
            return state.currentState;
        }
        return 0.0f;
    };

    auto getVec2 = [&](XrAction act, XrPath subPath) -> Vec2 {
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = act;
        info.subactionPath = subPath;
        XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (XR_SUCCEEDED(xrGetActionStateVector2f(session_, &info, &state)) && state.isActive) {
            return {state.currentState.x, state.currentState.y};
        }
        return {};
    };

    for (size_t i = 0; i < 2; ++i) {
        HandState& hand = (i == 0) ? outInput.leftHand : outInput.rightHand;
        const XrPath sub = handPaths_[i];

        XrSpaceLocation aimLoc{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(aimSpaces_[i], localSpace_, predictedTime, &aimLoc)) &&
            (aimLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            hand.aimPose = xrPoseToTurismoPose(aimLoc.pose);
            hand.active = true;
        }
        XrSpaceLocation gripLoc{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(gripSpaces_[i], localSpace_, predictedTime, &gripLoc)) &&
            (gripLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
            hand.gripPose = xrPoseToTurismoPose(gripLoc.pose);
            hand.active = true;
        }

        hand.thumbstick = getVec2(thumbstickAction_, sub);
        hand.thumbstickClick = getBool(thumbstickClickAction_, sub);
        hand.trigger = getFloat(triggerAction_, sub);
        hand.grip = getFloat(squeezeAction_, sub);

        if (i == 0) {
            hand.primaryButton = getBool(leftXAction_, XR_NULL_PATH);
            hand.secondaryButton = getBool(leftYAction_, XR_NULL_PATH);
            hand.menuButton = getBool(leftMenuAction_, XR_NULL_PATH);
        } else {
            hand.primaryButton = getBool(rightAAction_, XR_NULL_PATH);
            hand.secondaryButton = getBool(rightBAction_, XR_NULL_PATH);
        }
    }
}

bool OpenXrSession::renderFrame(
    const std::function<void(double predictedTimeSec, const VrRawInput& rawInput)>& onPrepareFrame,
    const std::function<void(uint32_t eyeIndex, const XrView& xrView, GLuint fbo, int width, int height)>& onRenderEye) {
    if (!sessionRunning_) {
        return false;
    }

    XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(session_, &waitInfo, &frameState))) {
        return false;
    }

    XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(session_, &beginInfo))) {
        return false;
    }

    std::array<XrCompositionLayerProjectionView, 2> projViews{};
    XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
    bool rendered = false;

    if (frameState.shouldRender) {
        VrRawInput rawInput;
        sampleInput(frameState.predictedDisplayTime, rawInput);
        if (onPrepareFrame) {
            onPrepareFrame(rawInput.predictedDisplayTimeSec, rawInput);
        }

        XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
        locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        locateInfo.displayTime = frameState.predictedDisplayTime;
        locateInfo.space = localSpace_;

        XrViewState viewState{XR_TYPE_VIEW_STATE};
        std::array<XrView, 2> views{XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};
        uint32_t viewCount = 0;
        if (XR_SUCCEEDED(xrLocateViews(session_, &locateInfo, &viewState, 2, &viewCount, views.data())) &&
            viewCount == 2 &&
            (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT)) {
            for (uint32_t eye = 0; eye < 2; ++eye) {
                auto& sc = swapchains_[eye];
                XrSwapchainImageAcquireInfo acqInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                uint32_t imgIdx = 0;
                if (XR_FAILED(xrAcquireSwapchainImage(sc.handle, &acqInfo, &imgIdx))) {
                    continue;
                }
                XrSwapchainImageWaitInfo imgWait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                imgWait.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(sc.handle, &imgWait);

                if (onRenderEye) {
                    onRenderEye(eye, views[eye], sc.framebuffers[imgIdx], sc.width, sc.height);
                }

                // Discard Adreno depth tile memory before releasing swapchain image.
                glBindFramebuffer(GL_FRAMEBUFFER, sc.framebuffers[imgIdx]);
                const GLenum discardAttachments[1] = {GL_DEPTH_ATTACHMENT};
                glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, discardAttachments);
                glBindFramebuffer(GL_FRAMEBUFFER, 0);

                XrSwapchainImageReleaseInfo relInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(sc.handle, &relInfo);

                projViews[eye] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
                projViews[eye].pose = views[eye].pose;
                projViews[eye].fov = views[eye].fov;
                projViews[eye].subImage.swapchain = sc.handle;
                projViews[eye].subImage.imageRect.offset = {0, 0};
                projViews[eye].subImage.imageRect.extent = {sc.width, sc.height};
            }

            projLayer.space = localSpace_;
            projLayer.viewCount = 2;
            projLayer.views = projViews.data();
            rendered = true;
        }
    }

    const XrCompositionLayerBaseHeader* layers[] = {
        reinterpret_cast<const XrCompositionLayerBaseHeader*>(&projLayer)
    };
    XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
    endInfo.displayTime = frameState.predictedDisplayTime;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    endInfo.layerCount = rendered ? 1 : 0;
    endInfo.layers = rendered ? layers : nullptr;
    xrEndFrame(session_, &endInfo);
    return rendered;
}

void OpenXrSession::applyHaptics(const HapticPulse& pulse) {
    if (sessionState_ != XR_SESSION_STATE_FOCUSED || hapticAction_ == XR_NULL_HANDLE) {
        return;
    }
    const float amps[2] = {pulse.leftAmplitude, pulse.rightAmplitude};
    for (size_t i = 0; i < 2; ++i) {
        if (amps[i] <= 0.01f) {
            continue;
        }
        XrHapticActionInfo actionInfo{XR_TYPE_HAPTIC_ACTION_INFO};
        actionInfo.action = hapticAction_;
        actionInfo.subactionPath = handPaths_[i];

        XrHapticVibration vib{XR_TYPE_HAPTIC_VIBRATION};
        vib.amplitude = std::clamp(amps[i], 0.0f, 1.0f);
        vib.duration = static_cast<XrDuration>(std::max(0.01f, pulse.durationSec) * 1e9f);
        vib.frequency = pulse.frequencyHz;
        xrApplyHapticFeedback(session_, &actionInfo,
                              reinterpret_cast<const XrHapticBaseHeader*>(&vib));
    }
}

}  // namespace turismo

#endif  // TURISMO_HOST_BUILD
