#include <jni.h>
#include <android/log.h>
#include <EGL/egl.h>
#include <GLES3/gl32.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "math_utils.h"
#include "xr_renderer.h"

#define LOG_TAG "QuestDepthPanels"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int kMaxWebPanels = 4;
constexpr int kSettingsPanelIdx = 4;
constexpr int kTotalPanels = 5;
constexpr int kDefaultPanelWidthPx = 1280;
constexpr int kDefaultPanelHeightPx = 720;
constexpr float kGrabBarHeight = 0.065f;
constexpr float kRooftopAltitude = 120.0f;
constexpr float kPlankWidth = 0.30f;
constexpr float kPlankLength = 2.80f;

struct FloatingPanel {
    int id = -1;
    bool active = false;
    bool isSettings = false;
    GLuint externalTexId = 0;
    Vec3 position{0.0f, 1.35f, -1.4f};
    XrQuaternionf orientation{0.0f, 0.0f, 0.0f, 1.0f};
    float width = 1.05f;
    float height = 0.59f;
    bool hoveredContent = false;
    bool hoveredBar = false;
};

struct Skyscraper {
    float x, z, w, d, h;
    float r, g, b;
};

struct RayHit {
    int panelIdx = -1;
    bool isBar = false;
    float distance = 100.0f;
    Vec3 worldPos{};
    float uvX = 0.0f;
    float uvY = 0.0f;
};

struct ControllerState {
    bool active = false;
    XrPosef aimPose{};
    bool triggerDown = false;
    bool prevTriggerDown = false;
    bool gripDown = false;
    bool prevGripDown = false;
    XrVector2f thumbstick{0.0f, 0.0f};
    int grabbedPanel = -1;
    float grabDistance = 1.2f;
    Vec3 grabOffset{};
    int activeTouchPanel = -1;
};

class QuestApp {
public:
    JavaVM* vm = nullptr;
    jobject activityObj = nullptr;
    jmethodID midCreatePanel = nullptr;
    jmethodID midUpdatePanelTex = nullptr;
    jmethodID midSendTouch = nullptr;
    jmethodID midCreateSettings = nullptr;
    jmethodID midUpdateSettingsTex = nullptr;
    jmethodID midUpdateSettingsState = nullptr;
    jmethodID midSettingsClick = nullptr;

    std::atomic<bool> running{false};
    std::atomic<bool> scenePermissionGranted{false};
    std::atomic<int> pendingSettingsAction{0};
    std::thread renderThread;

    EGLDisplay eglDisplay = EGL_NO_DISPLAY;
    EGLConfig eglConfig = nullptr;
    EGLContext eglContext = EGL_NO_CONTEXT;
    EGLSurface eglDummySurface = EGL_NO_SURFACE;

    XrInstance instance = XR_NULL_HANDLE;
    XrSystemId systemId = XR_NULL_SYSTEM_ID;
    XrSession session = XR_NULL_HANDLE;
    XrSessionState sessionState = XR_SESSION_STATE_UNKNOWN;
    XrSpace appSpace = XR_NULL_HANDLE;
    XrSpace headSpace = XR_NULL_HANDLE;
    XrSpace aimSpaces[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};

    std::vector<XrViewConfigurationView> viewConfigs;
    std::vector<XrSwapchain> colorSwapchains;
    std::vector<std::vector<XrSwapchainImageOpenGLESKHR>> colorImages;
    std::vector<GLuint> depthRbos;
    GLuint fbo = 0;

    bool passthroughSupported = false;
    XrPassthroughFB passthrough = XR_NULL_HANDLE;
    XrPassthroughLayerFB passthroughLayer = XR_NULL_HANDLE;
    PFN_xrCreatePassthroughFB pfnCreatePassthroughFB = nullptr;
    PFN_xrDestroyPassthroughFB pfnDestroyPassthroughFB = nullptr;
    PFN_xrCreatePassthroughLayerFB pfnCreatePassthroughLayerFB = nullptr;
    PFN_xrDestroyPassthroughLayerFB pfnDestroyPassthroughLayerFB = nullptr;

    bool depthApiSupported = false;
    bool depthActive = false;
    bool lastFrameHadDepth = false;
    std::string depthStatusText = "WAIT_PERM";
    int depthRetryCounter = 0;
    int statusRefreshCounter = 0;
    XrEnvironmentDepthProviderMETA depthProvider = XR_NULL_HANDLE;
    XrEnvironmentDepthSwapchainMETA depthSwapchain = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageOpenGLESKHR> depthImages;
    PFN_xrCreateEnvironmentDepthProviderMETA pfnCreateDepthProvider = nullptr;
    PFN_xrDestroyEnvironmentDepthProviderMETA pfnDestroyDepthProvider = nullptr;
    PFN_xrStartEnvironmentDepthProviderMETA pfnStartDepthProvider = nullptr;
    PFN_xrStopEnvironmentDepthProviderMETA pfnStopDepthProvider = nullptr;
    PFN_xrCreateEnvironmentDepthSwapchainMETA pfnCreateDepthSwapchain = nullptr;
    PFN_xrDestroyEnvironmentDepthSwapchainMETA pfnDestroyDepthSwapchain = nullptr;
    PFN_xrEnumerateEnvironmentDepthSwapchainImagesMETA pfnEnumDepthImages = nullptr;
    PFN_xrAcquireEnvironmentDepthImageMETA pfnAcquireDepthImage = nullptr;
    PFN_xrSetEnvironmentDepthHandRemovalMETA pfnSetHandRemoval = nullptr;

    XrActionSet actionSet = XR_NULL_HANDLE;
    XrAction aimPoseAction = XR_NULL_HANDLE;
    XrAction triggerAction = XR_NULL_HANDLE;
    XrAction gripAction = XR_NULL_HANDLE;
    XrAction thumbstickAction = XR_NULL_HANDLE;
    XrAction buttonAAction = XR_NULL_HANDLE;
    XrAction buttonBAction = XR_NULL_HANDLE;
    XrAction buttonXAction = XR_NULL_HANDLE;
    XrAction thumbClickAction = XR_NULL_HANDLE;
    XrPath handPaths[2] = {XR_NULL_PATH, XR_NULL_PATH};

    bool prevButtonA = false;
    bool prevButtonB = false;
    bool prevButtonX = false;
    bool prevThumbClickL = false;

    // Sharper default occlusion parameters (less thick halo around fingers!)
    OcclusionMode occlusionMode = OcclusionMode::Soft;
    float depthBias = 0.030f;   // 3.0 cm
    float softness = 0.022f;    // 2.2 cm smooth anti-aliased edge
    float haloTrim = 0.012f;    // gentle halo trim

    // Plank Walk high-altitude game state
    bool plankGameActive = false;
    bool isFalling = false;
    float fallOffsetY = 0.0f;   // meters fallen downward (world rises upward by this)
    float fallVelocity = 0.0f;  // m/s
    float lastFrameSec = 0.0f;
    std::vector<Skyscraper> city;

    ControllerState controllers[2];
    FloatingPanel panels[kTotalPanels];
    XrRenderer renderer;

    void BuildCity() {
        city.clear();
        // Surround the rooftop canyon with dramatic skyscrapers below y = 0
        const float ringDist[] = {18.0f, 34.0f, 56.0f, 82.0f};
        int seed = 1337;
        auto randf = [&]() {
            seed = seed * 1103515245 + 12345;
            return static_cast<float>((seed >> 16) & 0x7FFF) / 32767.0f;
        };
        for (int rIdx = 0; rIdx < 4; ++rIdx) {
            float R = ringDist[rIdx];
            int count = 8 + rIdx * 4;
            for (int i = 0; i < count; ++i) {
                float ang = (static_cast<float>(i) / count) * 6.2831853f + randf() * 0.28f;
                float dist = R + randf() * 10.0f;
                Skyscraper b;
                b.x = std::sin(ang) * dist;
                b.z = -std::cos(ang) * dist - 6.0f;
                b.w = 8.0f + randf() * 12.0f;
                b.d = 8.0f + randf() * 12.0f;
                b.h = 55.0f + randf() * 95.0f;
                b.r = 0.14f + randf() * 0.10f;
                b.g = 0.17f + randf() * 0.10f;
                b.b = 0.24f + randf() * 0.12f;
                city.push_back(b);
            }
        }
    }

    void ResetPlankFall() {
        isFalling = false;
        fallOffsetY = 0.0f;
        fallVelocity = 0.0f;
        PushSettingsState();
    }

    JNIEnv* GetJniEnv() {
        JNIEnv* env = nullptr;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
            vm->AttachCurrentThread(&env, nullptr);
        }
        return env;
    }

    void PushSettingsState() {
        if (!vm || !activityObj || !midUpdateSettingsState) return;
        JNIEnv* env = GetJniEnv();
        jstring jstatus = env->NewStringUTF(depthStatusText.c_str());
        float alt = std::max(0.0f, kRooftopAltitude - fallOffsetY);
        env->CallVoidMethod(
            activityObj, midUpdateSettingsState,
            static_cast<jint>(occlusionMode),
            depthBias,
            haloTrim,
            plankGameActive ? JNI_TRUE : JNI_FALSE,
            alt,
            jstatus,
            lastFrameHadDepth ? JNI_TRUE : JNI_FALSE);
        env->DeleteLocalRef(jstatus);
    }

    bool InitEGL() {
        eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (eglDisplay == EGL_NO_DISPLAY) return false;
        EGLint major = 0, minor = 0;
        if (!eglInitialize(eglDisplay, &major, &minor)) return false;

        const EGLint configAttribs[] = {
            EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
            EGL_DEPTH_SIZE, 24, EGL_SAMPLE_BUFFERS, 0,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE
        };
        EGLint numConfigs = 0;
        eglChooseConfig(eglDisplay, configAttribs, &eglConfig, 1, &numConfigs);
        if (numConfigs == 0) return false;

        const EGLint ctxAttribs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        eglContext = eglCreateContext(eglDisplay, eglConfig, EGL_NO_CONTEXT, ctxAttribs);
        if (eglContext == EGL_NO_CONTEXT) return false;

        const EGLint pbAttribs[] = {EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE};
        eglDummySurface = eglCreatePbufferSurface(eglDisplay, eglConfig, pbAttribs);
        eglMakeCurrent(eglDisplay, eglDummySurface, eglDummySurface, eglContext);
        return true;
    }

    bool InitOpenXR() {
        PFN_xrInitializeLoaderKHR pfnInitLoader = nullptr;
        xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR",
                              reinterpret_cast<PFN_xrVoidFunction*>(&pfnInitLoader));
        if (pfnInitLoader) {
            XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
            loaderInfo.applicationVM = vm;
            loaderInfo.applicationContext = activityObj;
            pfnInitLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo));
        }

        uint32_t extCount = 0;
        xrEnumerateInstanceExtensionProperties(nullptr, 0, &extCount, nullptr);
        std::vector<XrExtensionProperties> exts(extCount, {XR_TYPE_EXTENSION_PROPERTIES});
        xrEnumerateInstanceExtensionProperties(nullptr, extCount, &extCount, exts.data());

        auto hasExt = [&](const char* name) {
            for (const auto& e : exts) if (strcmp(e.extensionName, name) == 0) return true;
            return false;
        };

        std::vector<const char*> enabledExts = {
            XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
            XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME
        };
        if (hasExt(XR_FB_PASSTHROUGH_EXTENSION_NAME)) {
            enabledExts.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);
            passthroughSupported = true;
        }
        if (hasExt(XR_META_ENVIRONMENT_DEPTH_EXTENSION_NAME)) {
            enabledExts.push_back(XR_META_ENVIRONMENT_DEPTH_EXTENSION_NAME);
            depthApiSupported = true;
        } else {
            depthStatusText = "NO_EXT";
        }

        XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
        androidInfo.applicationVM = vm;
        androidInfo.applicationActivity = activityObj;

        XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
        createInfo.next = &androidInfo;
        strcpy(createInfo.applicationInfo.applicationName, "QuestDepthPanels");
        createInfo.applicationInfo.applicationVersion = 4;
        strcpy(createInfo.applicationInfo.engineName, "OpenXR-Custom");
        createInfo.applicationInfo.engineVersion = 4;
        createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        createInfo.enabledExtensionCount = static_cast<uint32_t>(enabledExts.size());
        createInfo.enabledExtensionNames = enabledExts.data();

        if (XR_FAILED(xrCreateInstance(&createInfo, &instance))) return false;

        XrSystemGetInfo sysInfo{XR_TYPE_SYSTEM_GET_INFO};
        sysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        if (XR_FAILED(xrGetSystem(instance, &sysInfo, &systemId))) return false;

        if (depthApiSupported) {
            XrSystemEnvironmentDepthPropertiesMETA depthProps{
                XR_TYPE_SYSTEM_ENVIRONMENT_DEPTH_PROPERTIES_META};
            XrSystemProperties sysProps{XR_TYPE_SYSTEM_PROPERTIES};
            sysProps.next = &depthProps;
            xrGetSystemProperties(instance, systemId, &sysProps);
            depthApiSupported = (depthProps.supportsEnvironmentDepth == XR_TRUE);
            if (!depthApiSupported) depthStatusText = "UNSUPP";
        }

        PFN_xrGetOpenGLESGraphicsRequirementsKHR pfnGetReqs = nullptr;
        xrGetInstanceProcAddr(instance, "xrGetOpenGLESGraphicsRequirementsKHR",
                              reinterpret_cast<PFN_xrVoidFunction*>(&pfnGetReqs));
        XrGraphicsRequirementsOpenGLESKHR reqs{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
        if (pfnGetReqs) pfnGetReqs(instance, systemId, &reqs);

        XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};
        binding.display = eglDisplay;
        binding.config = eglConfig;
        binding.context = eglContext;

        XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};
        sessionInfo.next = &binding;
        sessionInfo.systemId = systemId;
        if (XR_FAILED(xrCreateSession(instance, &sessionInfo, &session))) return false;

        XrPosef identity{{0, 0, 0, 1}, {0, 0, 0}};
        XrReferenceSpaceCreateInfo spaceInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR;
        spaceInfo.poseInReferenceSpace = identity;
        if (XR_FAILED(xrCreateReferenceSpace(session, &spaceInfo, &appSpace))) {
            spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
            xrCreateReferenceSpace(session, &spaceInfo, &appSpace);
        }
        spaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        xrCreateReferenceSpace(session, &spaceInfo, &headSpace);

        if (passthroughSupported) {
            xrGetInstanceProcAddr(instance, "xrCreatePassthroughFB", reinterpret_cast<PFN_xrVoidFunction*>(&pfnCreatePassthroughFB));
            xrGetInstanceProcAddr(instance, "xrDestroyPassthroughFB", reinterpret_cast<PFN_xrVoidFunction*>(&pfnDestroyPassthroughFB));
            xrGetInstanceProcAddr(instance, "xrCreatePassthroughLayerFB", reinterpret_cast<PFN_xrVoidFunction*>(&pfnCreatePassthroughLayerFB));
            xrGetInstanceProcAddr(instance, "xrDestroyPassthroughLayerFB", reinterpret_cast<PFN_xrVoidFunction*>(&pfnDestroyPassthroughLayerFB));
            InitPassthrough();
        }

        if (depthApiSupported) {
            xrGetInstanceProcAddr(instance, "xrCreateEnvironmentDepthProviderMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnCreateDepthProvider));
            xrGetInstanceProcAddr(instance, "xrDestroyEnvironmentDepthProviderMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnDestroyDepthProvider));
            xrGetInstanceProcAddr(instance, "xrStartEnvironmentDepthProviderMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnStartDepthProvider));
            xrGetInstanceProcAddr(instance, "xrStopEnvironmentDepthProviderMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnStopDepthProvider));
            xrGetInstanceProcAddr(instance, "xrCreateEnvironmentDepthSwapchainMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnCreateDepthSwapchain));
            xrGetInstanceProcAddr(instance, "xrDestroyEnvironmentDepthSwapchainMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnDestroyDepthSwapchain));
            xrGetInstanceProcAddr(instance, "xrEnumerateEnvironmentDepthSwapchainImagesMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnEnumDepthImages));
            xrGetInstanceProcAddr(instance, "xrAcquireEnvironmentDepthImageMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnAcquireDepthImage));
            xrGetInstanceProcAddr(instance, "xrSetEnvironmentDepthHandRemovalMETA", reinterpret_cast<PFN_xrVoidFunction*>(&pfnSetHandRemoval));
        }

        BuildCity();
        InitSwapchains();
        InitActions();
        return true;
    }

    void InitPassthrough() {
        if (!pfnCreatePassthroughFB || !pfnCreatePassthroughLayerFB) return;
        XrPassthroughCreateInfoFB ptInfo{XR_TYPE_PASSTHROUGH_CREATE_INFO_FB};
        ptInfo.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
        if (XR_SUCCEEDED(pfnCreatePassthroughFB(session, &ptInfo, &passthrough))) {
            XrPassthroughLayerCreateInfoFB layerInfo{XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB};
            layerInfo.passthrough = passthrough;
            layerInfo.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
            layerInfo.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
            pfnCreatePassthroughLayerFB(session, &layerInfo, &passthroughLayer);
        }
    }

    void TryStartDepthProvider() {
        if (!depthApiSupported || depthActive) return;
        if (!scenePermissionGranted.load()) {
            depthStatusText = "NO_PERM";
            return;
        }
        if (sessionState != XR_SESSION_STATE_VISIBLE &&
            sessionState != XR_SESSION_STATE_FOCUSED &&
            sessionState != XR_SESSION_STATE_READY &&
            sessionState != XR_SESSION_STATE_SYNCHRONIZED) {
            return;
        }
        if (!pfnCreateDepthProvider || !pfnCreateDepthSwapchain || !pfnStartDepthProvider) return;

        if (depthProvider == XR_NULL_HANDLE) {
            XrEnvironmentDepthProviderCreateInfoMETA providerInfo{
                XR_TYPE_ENVIRONMENT_DEPTH_PROVIDER_CREATE_INFO_META};
            if (XR_FAILED(pfnCreateDepthProvider(session, &providerInfo, &depthProvider))) return;
        }
        if (pfnSetHandRemoval) {
            XrEnvironmentDepthHandRemovalSetInfoMETA handRemoval{
                XR_TYPE_ENVIRONMENT_DEPTH_HAND_REMOVAL_SET_INFO_META};
            handRemoval.enabled = XR_FALSE;
            pfnSetHandRemoval(depthProvider, &handRemoval);
        }
        if (depthSwapchain == XR_NULL_HANDLE) {
            XrEnvironmentDepthSwapchainCreateInfoMETA scInfo{
                XR_TYPE_ENVIRONMENT_DEPTH_SWAPCHAIN_CREATE_INFO_META};
            if (XR_FAILED(pfnCreateDepthSwapchain(depthProvider, &scInfo, &depthSwapchain))) return;
            uint32_t imgCount = 0;
            pfnEnumDepthImages(depthSwapchain, 0, &imgCount, nullptr);
            depthImages.resize(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
            pfnEnumDepthImages(depthSwapchain, imgCount, &imgCount,
                               reinterpret_cast<XrSwapchainImageBaseHeader*>(depthImages.data()));
        }
        if (XR_SUCCEEDED(pfnStartDepthProvider(depthProvider))) {
            depthActive = true;
            depthStatusText = "ACTIVE";
            PushSettingsState();
        }
    }

    void InitSwapchains() {
        uint32_t viewCount = 0;
        xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                          0, &viewCount, nullptr);
        viewConfigs.resize(viewCount, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
        xrEnumerateViewConfigurationViews(instance, systemId, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
                                          viewCount, &viewCount, viewConfigs.data());

        colorSwapchains.resize(viewCount, XR_NULL_HANDLE);
        colorImages.resize(viewCount);
        depthRbos.resize(viewCount, 0);

        for (uint32_t i = 0; i < viewCount; ++i) {
            XrSwapchainCreateInfo scInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
            scInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
            scInfo.format = GL_SRGB8_ALPHA8;
            scInfo.sampleCount = 1;
            scInfo.width = viewConfigs[i].recommendedImageRectWidth;
            scInfo.height = viewConfigs[i].recommendedImageRectHeight;
            scInfo.faceCount = 1;
            scInfo.arraySize = 1;
            scInfo.mipCount = 1;
            xrCreateSwapchain(session, &scInfo, &colorSwapchains[i]);

            uint32_t imgCount = 0;
            xrEnumerateSwapchainImages(colorSwapchains[i], 0, &imgCount, nullptr);
            colorImages[i].resize(imgCount, {XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
            xrEnumerateSwapchainImages(colorSwapchains[i], imgCount, &imgCount,
                                       reinterpret_cast<XrSwapchainImageBaseHeader*>(colorImages[i].data()));

            glGenRenderbuffers(1, &depthRbos[i]);
            glBindRenderbuffer(GL_RENDERBUFFER, depthRbos[i]);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, scInfo.width, scInfo.height);
        }
        glGenFramebuffers(1, &fbo);
    }

    void InitActions() {
        XrActionSetCreateInfo setInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
        strcpy(setInfo.actionSetName, "mr_panels_actions");
        strcpy(setInfo.localizedActionSetName, "MR Panels Controls");
        xrCreateActionSet(instance, &setInfo, &actionSet);

        xrStringToPath(instance, "/user/hand/left", &handPaths[0]);
        xrStringToPath(instance, "/user/hand/right", &handPaths[1]);

        auto createAction = [&](const char* name, const char* locName, XrActionType type, bool bothHands) {
            XrAction a = XR_NULL_HANDLE;
            XrActionCreateInfo ai{XR_TYPE_ACTION_CREATE_INFO};
            ai.actionType = type;
            strcpy(ai.actionName, name);
            strcpy(ai.localizedActionName, locName);
            if (bothHands) {
                ai.countSubactionPaths = 2;
                ai.subactionPaths = handPaths;
            }
            xrCreateAction(actionSet, &ai, &a);
            return a;
        };

        aimPoseAction = createAction("aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT, true);
        triggerAction = createAction("trigger", "Trigger", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
        gripAction = createAction("grip", "Grip", XR_ACTION_TYPE_BOOLEAN_INPUT, true);
        thumbstickAction = createAction("thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, true);
        buttonAAction = createAction("button_a", "Action A", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
        buttonBAction = createAction("button_b", "Occlusion Mode", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
        buttonXAction = createAction("button_x", "Toggle Settings", XR_ACTION_TYPE_BOOLEAN_INPUT, false);
        thumbClickAction = createAction("thumb_click", "Depth Bias", XR_ACTION_TYPE_BOOLEAN_INPUT, false);

        auto bindPath = [&](XrAction action, const char* pathStr) {
            XrPath p = XR_NULL_PATH;
            xrStringToPath(instance, pathStr, &p);
            return XrActionSuggestedBinding{action, p};
        };

        std::vector<XrActionSuggestedBinding> bindings = {
            bindPath(aimPoseAction, "/user/hand/left/input/aim/pose"),
            bindPath(aimPoseAction, "/user/hand/right/input/aim/pose"),
            bindPath(triggerAction, "/user/hand/left/input/trigger/value"),
            bindPath(triggerAction, "/user/hand/right/input/trigger/value"),
            bindPath(gripAction, "/user/hand/left/input/squeeze/value"),
            bindPath(gripAction, "/user/hand/right/input/squeeze/value"),
            bindPath(thumbstickAction, "/user/hand/left/input/thumbstick"),
            bindPath(thumbstickAction, "/user/hand/right/input/thumbstick"),
            bindPath(buttonAAction, "/user/hand/right/input/a/click"),
            bindPath(buttonBAction, "/user/hand/right/input/b/click"),
            bindPath(buttonXAction, "/user/hand/left/input/x/click"),
            bindPath(thumbClickAction, "/user/hand/left/input/thumbstick/click")
        };

        XrPath profilePath = XR_NULL_PATH;
        xrStringToPath(instance, "/interaction_profiles/oculus/touch_controller", &profilePath);
        XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = profilePath;
        suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
        suggested.suggestedBindings = bindings.data();
        xrSuggestInteractionProfileBindings(instance, &suggested);

        XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attachInfo.countActionSets = 1;
        attachInfo.actionSets = &actionSet;
        xrAttachSessionActionSets(session, &attachInfo);

        for (int i = 0; i < 2; ++i) {
            XrActionSpaceCreateInfo spaceInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            spaceInfo.action = aimPoseAction;
            spaceInfo.subactionPath = handPaths[i];
            spaceInfo.poseInActionSpace = {{0, 0, 0, 1}, {0, 0, 0}};
            xrCreateActionSpace(session, &spaceInfo, &aimSpaces[i]);
        }
    }

    void InitSettingsPanel() {
        auto& s = panels[kSettingsPanelIdx];
        s.id = kSettingsPanelIdx;
        s.active = true;
        s.isSettings = true;
        s.externalTexId = renderer.CreateExternalTexture();
        s.width = 0.78f;
        s.height = 0.50f;
        s.position = {0.0f, 0.92f, -1.05f};
        s.orientation = QuatLookAtYUp({0.0f, 0.0f, 1.0f});

        JNIEnv* env = GetJniEnv();
        env->CallVoidMethod(activityObj, midCreateSettings, static_cast<jint>(s.externalTexId));
        PushSettingsState();
    }

    int SpawnPanelInFront(const char* url, float yawOffsetDeg = 0.0f) {
        int slot = -1;
        for (int i = 0; i < kMaxWebPanels; ++i) {
            if (!panels[i].active) { slot = i; break; }
        }
        if (slot < 0) return -1;

        auto& p = panels[slot];
        p.id = slot;
        p.active = true;
        p.isSettings = false;
        p.externalTexId = renderer.CreateExternalTexture();
        p.width = 1.05f;
        p.height = 0.59f;

        float angle = yawOffsetDeg * (3.14159265f / 180.0f);
        float dist = 1.25f;
        p.position = {std::sin(angle) * dist, 1.46f, -std::cos(angle) * dist};
        p.orientation = QuatLookAtYUp({-p.position.x, 0.0f, -p.position.z});

        JNIEnv* env = GetJniEnv();
        jstring jurl = env->NewStringUTF(url);
        env->CallVoidMethod(activityObj, midCreatePanel, slot,
                            static_cast<jint>(p.externalTexId),
                            kDefaultPanelWidthPx, kDefaultPanelHeightPx, jurl);
        env->DeleteLocalRef(jurl);
        return slot;
    }

    void ApplyPendingSettingsAction() {
        int act = pendingSettingsAction.exchange(0);
        if (act == 0) return;
        switch (act) {
            case 1: occlusionMode = OcclusionMode::Soft; break;
            case 2: occlusionMode = OcclusionMode::Hard; break;
            case 3: occlusionMode = OcclusionMode::Off; break;
            case 4: occlusionMode = OcclusionMode::DebugView; break;
            case 5: depthBias = std::max(0.0f, depthBias - 0.005f); break;
            case 6: depthBias = std::min(0.15f, depthBias + 0.005f); break;
            case 10: haloTrim = std::max(0.0f, haloTrim - 0.005f); break;
            case 11: haloTrim = std::min(0.06f, haloTrim + 0.005f); break;
            case 12:
                plankGameActive = !plankGameActive;
                ResetPlankFall();
                if (plankGameActive) {
                    // Position settings panel off to the left side of the rooftop ledge
                    panels[kSettingsPanelIdx].position = {-0.88f, 1.15f, -0.75f};
                    panels[kSettingsPanelIdx].orientation = QuatLookAtYUp({0.88f, 0.0f, 0.75f});
                } else {
                    panels[kSettingsPanelIdx].position = {0.0f, 0.92f, -1.05f};
                    panels[kSettingsPanelIdx].orientation = QuatLookAtYUp({0.0f, 0.0f, 1.0f});
                }
                break;
            case 13:
                ResetPlankFall();
                break;
            case 7:
                plankGameActive = false;
                SpawnPanelInFront("https://m.youtube.com", -20.0f);
                break;
            default: break;
        }
        PushSettingsState();
    }

    RayHit IntersectPanels(const Vec3& origin, const Vec3& dir) {
        RayHit best;
        for (int i = 0; i < kTotalPanels; ++i) {
            const auto& p = panels[i];
            if (!p.active) continue;
            if (plankGameActive && !p.isSettings) continue;

            XrQuaternionf invQ = QuatConjugate(p.orientation);
            Vec3 localOrigin = Rotate(invQ, origin - p.position);
            Vec3 localDir = Rotate(invQ, dir);

            if (std::fabs(localDir.z) < 1e-5f) continue;
            float t = -localOrigin.z / localDir.z;
            if (t <= 0.05f || t >= best.distance) continue;

            Vec3 hitLocal = localOrigin + localDir * t;
            float halfW = p.width * 0.5f;
            float halfH = p.height * 0.5f;

            if (hitLocal.x >= -halfW && hitLocal.x <= halfW &&
                hitLocal.y >= -halfH && hitLocal.y <= halfH) {
                best.panelIdx = i;
                best.isBar = false;
                best.distance = t;
                best.worldPos = origin + dir * t;
                best.uvX = (hitLocal.x + halfW) / p.width;
                best.uvY = 1.0f - (hitLocal.y + halfH) / p.height;
                continue;
            }
            float barMinY = halfH + 0.01f;
            float barMaxY = barMinY + kGrabBarHeight;
            if (hitLocal.x >= -halfW * 0.8f && hitLocal.x <= halfW * 0.8f &&
                hitLocal.y >= barMinY && hitLocal.y <= barMaxY) {
                best.panelIdx = i;
                best.isBar = true;
                best.distance = t;
                best.worldPos = origin + dir * t;
            }
        }
        return best;
    }

    void UpdatePlankPhysics(XrTime predictedDisplayTime) {
        if (!plankGameActive) return;

        float nowSec = static_cast<float>(predictedDisplayTime) * 1e-9f;
        float dt = (lastFrameSec > 0.0f) ? std::clamp(nowSec - lastFrameSec, 0.0f, 0.05f) : 0.016f;
        lastFrameSec = nowSec;

        XrSpaceLocation headLoc{XR_TYPE_SPACE_LOCATION};
        xrLocateSpace(headSpace, appSpace, predictedDisplayTime, &headLoc);
        if (!(headLoc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) return;

        float hx = headLoc.pose.position.x;
        float hz = headLoc.pose.position.z;

        // Safe zones: rooftop ledge (z >= -0.05 && |x| <= 1.55 && z <= 1.5) OR wooden plank
        bool onLedge = (hz >= -0.05f && hz <= 1.5f && std::fabs(hx) <= 1.55f);
        bool onPlank = (hz >= -kPlankLength && hz <= 0.05f && std::fabs(hx) <= (kPlankWidth * 0.5f + 0.08f));

        if (!isFalling && !onLedge && !onPlank) {
            isFalling = true;
            fallVelocity = 0.0f;
        }

        if (isFalling) {
            fallVelocity += 9.81f * dt;
            fallOffsetY += fallVelocity * dt;
            if (fallOffsetY >= kRooftopAltitude) {
                fallOffsetY = kRooftopAltitude;
                fallVelocity = 0.0f;
            }
        }
    }

    void RenderPlankScene(const Mat4& vp, const DepthRenderParams& baseDepth) {
        // BODY-ONLY OCCLUSION: hands, arms, legs, feet inside 2.15 m from head cut cleanly through the world
        DepthRenderParams bodyDepth = baseDepth;
        bodyDepth.maxBodyDist = 2.15f;

        float yShift = fallOffsetY; // World rushes UP when player falls down!

        // Sky dome uses bodyDepth with writeDepth=false so your real hands/legs punch straight through to Passthrough!
        float skyCol[4] = {0.10f, 0.16f, 0.28f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -15.0f + yShift, -12.0f}, {220.0f, 220.0f, 220.0f}, skyCol, 3, bodyDepth, false);

        // Rooftop concrete ledge behind the player (body occlusion ON so feet/legs appear over it!)
        float concCol[4] = {0.36f, 0.38f, 0.42f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -0.35f + yShift, 0.85f}, {3.2f, 0.70f, 1.70f}, concCol, 2, bodyDepth);

        // Steel I-beam mount under plank
        float steelCol[4] = {0.18f, 0.20f, 0.24f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -0.10f + yShift, -0.35f}, {kPlankWidth * 1.15f, 0.12f, 0.70f}, steelCol, 0, bodyDepth);

        // The wooden plank extending out over the 120m drop (top surface right at y = 0.0 real floor!)
        float woodCol[4] = {0.48f, 0.30f, 0.16f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -0.025f + yShift, -kPlankLength * 0.5f},
                              {kPlankWidth, 0.05f, kPlankLength}, woodCol, 1, bodyDepth);

        // Subtle warning safety strips along the plank edges
        float warnCol[4] = {0.95f, 0.62f, 0.12f, 0.95f};
        renderer.DrawWorldBox(vp, {-kPlankWidth * 0.48f, 0.002f + yShift, -kPlankLength * 0.5f},
                              {0.015f, 0.005f, kPlankLength}, warnCol, 1, bodyDepth);
        renderer.DrawWorldBox(vp, { kPlankWidth * 0.48f, 0.002f + yShift, -kPlankLength * 0.5f},
                              {0.015f, 0.005f, kPlankLength}, warnCol, 1, bodyDepth);

        // Tower wall going straight down 120 m beneath the ledge
        float towerCol[4] = {0.18f, 0.21f, 0.27f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -60.5f + yShift, 3.0f}, {8.5f, 120.0f, 6.0f}, towerCol, 0, bodyDepth);

        // Procedural skyscraper canyon below & around the plank (also body-occluded so hands/legs stand out in front!)
        for (const auto& b : city) {
            float col[4] = {b.r, b.g, b.b, 1.0f};
            float cy = -kRooftopAltitude + b.h * 0.5f + yShift;
            renderer.DrawWorldBox(vp, {b.x, cy, b.z}, {b.w, b.h, b.d}, col, 0, bodyDepth);
        }

        // Distant street floor also uses bodyDepth so your real body shows cleanly everywhere
        float groundCol[4] = {0.07f, 0.09f, 0.13f, 1.0f};
        renderer.DrawWorldBox(vp, {0.0f, -kRooftopAltitude - 0.5f + yShift, -12.0f},
                              {220.0f, 1.0f, 220.0f}, groundCol, 0, bodyDepth, true);
    }

    void ProcessInput(XrTime predictedDisplayTime) {
        XrActiveActionSet activeSet{actionSet, XR_NULL_PATH};
        XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
        syncInfo.countActiveActionSets = 1;
        syncInfo.activeActionSets = &activeSet;
        if (XR_FAILED(xrSyncActions(session, &syncInfo))) return;

        for (int i = 0; i < kTotalPanels; ++i) {
            panels[i].hoveredContent = false;
            panels[i].hoveredBar = false;
        }

        auto getBtn = [&](XrAction act) {
            XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
            XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
            gi.action = act;
            xrGetActionStateBoolean(session, &gi, &st);
            return st.currentState == XR_TRUE;
        };

        bool btnA = getBtn(buttonAAction);
        if (btnA && !prevButtonA) {
            if (plankGameActive) ResetPlankFall();
            else SpawnPanelInFront("https://www.google.com", 20.0f);
        }
        prevButtonA = btnA;

        bool btnB = getBtn(buttonBAction);
        if (btnB && !prevButtonB) {
            int next = (static_cast<int>(occlusionMode) + 1) % 4;
            occlusionMode = static_cast<OcclusionMode>(next);
            PushSettingsState();
        }
        prevButtonB = btnB;

        bool btnX = getBtn(buttonXAction);
        if (btnX && !prevButtonX) {
            panels[kSettingsPanelIdx].active = !panels[kSettingsPanelIdx].active;
        }
        prevButtonX = btnX;

        bool tc = getBtn(thumbClickAction);
        if (tc && !prevThumbClickL) {
            depthBias += 0.015f;
            if (depthBias > 0.12f) depthBias = 0.01f;
            PushSettingsState();
        }
        prevThumbClickL = tc;

        JNIEnv* env = GetJniEnv();
        for (int h = 0; h < 2; ++h) {
            auto& c = controllers[h];
            c.prevTriggerDown = c.triggerDown;
            c.prevGripDown = c.gripDown;

            XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
            xrLocateSpace(aimSpaces[h], appSpace, predictedDisplayTime, &loc);
            c.active = (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) &&
                       (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
            if (!c.active) continue;
            c.aimPose = loc.pose;

            XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
            gi.subactionPath = handPaths[h];

            XrActionStateBoolean trig{XR_TYPE_ACTION_STATE_BOOLEAN};
            gi.action = triggerAction;
            xrGetActionStateBoolean(session, &gi, &trig);
            c.triggerDown = (trig.currentState == XR_TRUE);

            XrActionStateBoolean grip{XR_TYPE_ACTION_STATE_BOOLEAN};
            gi.action = gripAction;
            xrGetActionStateBoolean(session, &gi, &grip);
            c.gripDown = (grip.currentState == XR_TRUE);

            XrActionStateVector2f stick{XR_TYPE_ACTION_STATE_VECTOR2F};
            gi.action = thumbstickAction;
            xrGetActionStateVector2f(session, &gi, &stick);
            c.thumbstick = stick.currentState;

            Vec3 origin{c.aimPose.position.x, c.aimPose.position.y, c.aimPose.position.z};
            Vec3 dir = Normalize(Rotate(c.aimPose.orientation, {0.0f, 0.0f, -1.0f}));

            if (c.grabbedPanel >= 0) {
                auto& p = panels[c.grabbedPanel];
                if (!c.gripDown) {
                    c.grabbedPanel = -1;
                } else {
                    c.grabDistance = std::clamp(c.grabDistance + c.thumbstick.y * 0.025f, 0.35f, 4.5f);
                    p.width = std::clamp(p.width + c.thumbstick.x * 0.015f, 0.35f, 2.8f);
                    p.height = p.width * (p.isSettings ? (660.0f / 1024.0f) : (9.0f / 16.0f));
                    p.position = origin + dir * c.grabDistance + c.grabOffset;
                    p.orientation = QuatLookAtYUp(origin - p.position);
                    p.hoveredBar = true;
                    continue;
                }
            }

            RayHit hit = IntersectPanels(origin, dir);
            if (hit.panelIdx >= 0) {
                auto& p = panels[hit.panelIdx];
                if (c.gripDown && !c.prevGripDown) {
                    c.grabbedPanel = hit.panelIdx;
                    c.grabDistance = hit.distance;
                    c.grabOffset = p.position - hit.worldPos;
                    continue;
                }
                if (hit.isBar) {
                    p.hoveredBar = true;
                } else {
                    p.hoveredContent = true;
                    if (p.isSettings) {
                        if (c.triggerDown && !c.prevTriggerDown) {
                            env->CallVoidMethod(activityObj, midSettingsClick, hit.uvX, hit.uvY);
                        }
                    } else {
                        float px = hit.uvX * kDefaultPanelWidthPx;
                        float py = hit.uvY * kDefaultPanelHeightPx;
                        if (c.triggerDown && !c.prevTriggerDown) {
                            c.activeTouchPanel = hit.panelIdx;
                            env->CallVoidMethod(activityObj, midSendTouch, hit.panelIdx, 0, px, py);
                        } else if (c.triggerDown && c.activeTouchPanel == hit.panelIdx) {
                            env->CallVoidMethod(activityObj, midSendTouch, hit.panelIdx, 2, px, py);
                        } else if (!c.triggerDown && c.prevTriggerDown && c.activeTouchPanel == hit.panelIdx) {
                            env->CallVoidMethod(activityObj, midSendTouch, hit.panelIdx, 1, px, py);
                            c.activeTouchPanel = -1;
                        }
                    }
                }
            } else if (!c.triggerDown && c.prevTriggerDown && c.activeTouchPanel >= 0) {
                env->CallVoidMethod(activityObj, midSendTouch, c.activeTouchPanel, 1, 0.0f, 0.0f);
                c.activeTouchPanel = -1;
            }
        }
    }

    void PollEvents() {
        XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
        while (xrPollEvent(instance, &ev) == XR_SUCCESS) {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                auto* sc = reinterpret_cast<XrEventDataSessionStateChanged*>(&ev);
                sessionState = sc->state;
                if (sessionState == XR_SESSION_STATE_READY) {
                    XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
                    beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    xrBeginSession(session, &beginInfo);
                    InitSettingsPanel();
                    SpawnPanelInFront("https://m.youtube.com", 0.0f);
                } else if (sessionState == XR_SESSION_STATE_STOPPING) {
                    xrEndSession(session);
                } else if (sessionState == XR_SESSION_STATE_EXITING ||
                           sessionState == XR_SESSION_STATE_LOSS_PENDING) {
                    running = false;
                }
            }
            ev = {XR_TYPE_EVENT_DATA_BUFFER};
        }
    }

    void RenderFrame() {
        XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState frameState{XR_TYPE_FRAME_STATE};
        if (XR_FAILED(xrWaitFrame(session, &waitInfo, &frameState))) return;

        XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
        xrBeginFrame(session, &beginInfo);

        ApplyPendingSettingsAction();
        UpdatePlankPhysics(frameState.predictedDisplayTime);

        if (!depthActive && ++depthRetryCounter >= 45) {
            depthRetryCounter = 0;
            TryStartDepthProvider();
        }

        JNIEnv* env = GetJniEnv();
        if (!plankGameActive) {
            for (int i = 0; i < kMaxWebPanels; ++i) {
                if (panels[i].active) env->CallVoidMethod(activityObj, midUpdatePanelTex, i);
            }
        }
        if (panels[kSettingsPanelIdx].active) {
            env->CallVoidMethod(activityObj, midUpdateSettingsTex);
        }

        std::vector<XrCompositionLayerBaseHeader*> layers;
        XrCompositionLayerPassthroughFB ptLayer{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};
        if (passthroughSupported && passthroughLayer != XR_NULL_HANDLE) {
            ptLayer.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            ptLayer.layerHandle = passthroughLayer;
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&ptLayer));
        }

        XrCompositionLayerProjection projLayer{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        std::vector<XrCompositionLayerProjectionView> projViews;

        if (frameState.shouldRender == XR_TRUE) {
            ProcessInput(frameState.predictedDisplayTime);

            XrEnvironmentDepthImageMETA depthImg{XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_META};
            depthImg.views[0].type = XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_VIEW_META;
            depthImg.views[1].type = XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_VIEW_META;
            bool hasDepthFrame = false;
            if (depthActive && pfnAcquireDepthImage) {
                XrEnvironmentDepthImageAcquireInfoMETA acq{
                    XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_ACQUIRE_INFO_META};
                acq.space = appSpace;
                acq.displayTime = frameState.predictedDisplayTime;
                if (XR_SUCCEEDED(pfnAcquireDepthImage(depthProvider, &acq, &depthImg)) &&
                    depthImg.swapchainIndex < depthImages.size()) {
                    hasDepthFrame = true;
                }
            }

            if (hasDepthFrame != lastFrameHadDepth || isFalling || ++statusRefreshCounter >= 45) {
                lastFrameHadDepth = hasDepthFrame;
                statusRefreshCounter = 0;
                PushSettingsState();
            }

            XrViewState viewState{XR_TYPE_VIEW_STATE};
            uint32_t viewCount = static_cast<uint32_t>(viewConfigs.size());
            std::vector<XrView> views(viewCount, {XR_TYPE_VIEW});
            XrViewLocateInfo locateInfo{XR_TYPE_VIEW_LOCATE_INFO};
            locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
            locateInfo.displayTime = frameState.predictedDisplayTime;
            locateInfo.space = appSpace;
            xrLocateViews(session, &locateInfo, &viewState, viewCount, &viewCount, views.data());

            projViews.resize(viewCount, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW});

            for (uint32_t i = 0; i < viewCount; ++i) {
                uint32_t imgIdx = 0;
                XrSwapchainImageAcquireInfo acqInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
                xrAcquireSwapchainImage(colorSwapchains[i], &acqInfo, &imgIdx);
                XrSwapchainImageWaitInfo waitImg{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
                waitImg.timeout = XR_INFINITE_DURATION;
                xrWaitSwapchainImage(colorSwapchains[i], &waitImg);

                uint32_t w = viewConfigs[i].recommendedImageRectWidth;
                uint32_t h = viewConfigs[i].recommendedImageRectHeight;

                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                                       colorImages[i][imgIdx].image, 0);
                glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER,
                                          depthRbos[i]);
                glViewport(0, 0, w, h);

                glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
                glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                glEnable(GL_DEPTH_TEST);
                glEnable(GL_BLEND);
                glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

                Mat4 view = Mat4::InverseRigid(views[i].pose);
                Mat4 proj = Mat4::ProjectionFromFov(views[i].fov, 0.05f, 260.0f);
                Mat4 vp = Mat4::Mul(proj, view);

                DepthRenderParams depthParams;
                depthParams.enabled = hasDepthFrame;
                depthParams.mode = occlusionMode;
                depthParams.depthBias = depthBias;
                depthParams.softness = softness;
                depthParams.haloTrim = haloTrim;
                depthParams.eyeIndex = static_cast<int>(i);
                if (hasDepthFrame) {
                    depthParams.textureArrayId = depthImages[depthImg.swapchainIndex].image;
                    depthParams.nearZ = depthImg.nearZ;
                    depthParams.farZ = depthImg.farZ;
                    depthParams.isInfiniteFar = std::isinf(depthImg.farZ) || (depthImg.farZ <= depthImg.nearZ);
                    Mat4 dView = Mat4::InverseRigid(depthImg.views[i].pose);
                    Mat4 dProj = Mat4::ProjectionFromFov(depthImg.views[i].fov,
                                                         depthImg.nearZ, depthImg.farZ);
                    depthParams.reprojectionMatrix = Mat4::Mul(dProj, dView);
                }

                if (plankGameActive) {
                    RenderPlankScene(vp, depthParams);
                }

                for (int pIdx = 0; pIdx < kTotalPanels; ++pIdx) {
                    const auto& p = panels[pIdx];
                    if (!p.active) continue;
                    if (plankGameActive && !p.isSettings) continue;

                    DepthRenderParams pDepth = p.isSettings ? DepthRenderParams{} : depthParams;
                    Mat4 rot = Mat4::FromQuat(p.orientation);
                    Mat4 trans = Mat4::Translation(p.position);
                    Mat4 contentModel = Mat4::Mul(Mat4::Mul(trans, rot),
                                                  Mat4::Scale({p.width, p.height, 1.0f}));
                    renderer.DrawPanel(vp, contentModel, p.externalTexId, false,
                                       p.hoveredContent, pDepth);

                    Vec3 barOffset = Rotate(p.orientation, {0.0f, p.height * 0.5f + kGrabBarHeight * 0.5f + 0.01f, 0.0f});
                    Mat4 barModel = Mat4::Mul(Mat4::Mul(Mat4::Translation(p.position + barOffset), rot),
                                              Mat4::Scale({p.width * 0.72f, kGrabBarHeight, 1.0f}));
                    renderer.DrawPanel(vp, barModel, p.externalTexId, true,
                                       p.hoveredBar, pDepth);
                }

                for (int cIdx = 0; cIdx < 2; ++cIdx) {
                    const auto& c = controllers[cIdx];
                    if (!c.active) continue;
                    Vec3 start{c.aimPose.position.x, c.aimPose.position.y, c.aimPose.position.z};
                    Vec3 dir = Normalize(Rotate(c.aimPose.orientation, {0.0f, 0.0f, -1.0f}));
                    RayHit hit = IntersectPanels(start, dir);
                    float rayLen = (hit.panelIdx >= 0) ? hit.distance : 2.5f;
                    Vec3 end = start + dir * rayLen;
                    float rayColor[4] = {0.42f, 0.72f, 1.0f, (hit.panelIdx >= 0) ? 0.95f : 0.40f};
                    renderer.DrawLine(vp, start, end, rayColor, DepthRenderParams{});
                    if (hit.panelIdx >= 0) {
                        float dotColor[4] = {1.0f, 1.0f, 1.0f, 0.95f};
                        renderer.DrawDot(vp, end, 0.016f, dotColor, DepthRenderParams{});
                    }
                }

                XrSwapchainImageReleaseInfo relInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
                xrReleaseSwapchainImage(colorSwapchains[i], &relInfo);

                projViews[i].pose = views[i].pose;
                projViews[i].fov = views[i].fov;
                projViews[i].subImage.swapchain = colorSwapchains[i];
                projViews[i].subImage.imageRect.offset = {0, 0};
                projViews[i].subImage.imageRect.extent = {static_cast<int32_t>(w), static_cast<int32_t>(h)};
            }

            projLayer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            projLayer.space = appSpace;
            projLayer.viewCount = static_cast<uint32_t>(projViews.size());
            projLayer.views = projViews.data();
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&projLayer));
        }

        XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
        endInfo.displayTime = frameState.predictedDisplayTime;
        endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
        endInfo.layerCount = static_cast<uint32_t>(layers.size());
        endInfo.layers = layers.empty() ? nullptr : layers.data();
        xrEndFrame(session, &endInfo);
    }

    void Run() {
        if (!InitEGL() || !renderer.Init() || !InitOpenXR()) return;
        while (running.load()) {
            PollEvents();
            if (sessionState == XR_SESSION_STATE_READY ||
                sessionState == XR_SESSION_STATE_SYNCHRONIZED ||
                sessionState == XR_SESSION_STATE_VISIBLE ||
                sessionState == XR_SESSION_STATE_FOCUSED) {
                RenderFrame();
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
        Cleanup();
    }

    void Cleanup() {
        if (depthActive && pfnStopDepthProvider) pfnStopDepthProvider(depthProvider);
        if (depthSwapchain && pfnDestroyDepthSwapchain) pfnDestroyDepthSwapchain(depthSwapchain);
        if (depthProvider && pfnDestroyDepthProvider) pfnDestroyDepthProvider(depthProvider);
        if (passthroughLayer && pfnDestroyPassthroughLayerFB) pfnDestroyPassthroughLayerFB(passthroughLayer);
        if (passthrough && pfnDestroyPassthroughFB) pfnDestroyPassthroughFB(passthrough);
        renderer.Shutdown();
        if (fbo) glDeleteFramebuffers(1, &fbo);
        for (auto r : depthRbos) if (r) glDeleteRenderbuffers(1, &r);
        for (auto sc : colorSwapchains) if (sc) xrDestroySwapchain(sc);
        if (session) xrDestroySession(session);
        if (instance) xrDestroyInstance(instance);
        if (eglDisplay != EGL_NO_DISPLAY) {
            eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (eglDummySurface) eglDestroySurface(eglDisplay, eglDummySurface);
            if (eglContext) eglDestroyContext(eglDisplay, eglContext);
            eglTerminate(eglDisplay);
        }
    }
};

QuestApp gApp;

} // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_questdepth_panels_MainActivity_nativeInit(JNIEnv* env, jobject thiz) {
    env->GetJavaVM(&gApp.vm);
    gApp.activityObj = env->NewGlobalRef(thiz);
    jclass cls = env->GetObjectClass(thiz);
    gApp.midCreatePanel = env->GetMethodID(cls, "createWebPanel", "(IIIILjava/lang/String;)V");
    gApp.midUpdatePanelTex = env->GetMethodID(cls, "updateWebPanelTexture", "(I)V");
    gApp.midSendTouch = env->GetMethodID(cls, "sendTouchToPanel", "(IIFF)V");
    gApp.midCreateSettings = env->GetMethodID(cls, "createSettingsPanel", "(I)V");
    gApp.midUpdateSettingsTex = env->GetMethodID(cls, "updateSettingsTexture", "()V");
    gApp.midUpdateSettingsState = env->GetMethodID(cls, "updateSettingsState", "(IFFZFLjava/lang/String;Z)V");
    gApp.midSettingsClick = env->GetMethodID(cls, "handleSettingsClick", "(FF)V");

    if (!gApp.running.exchange(true)) {
        gApp.renderThread = std::thread([]() { gApp.Run(); });
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_questdepth_panels_MainActivity_nativeOnScenePermissionResult(
    JNIEnv*, jobject, jboolean granted) {
    gApp.scenePermissionGranted.store(granted == JNI_TRUE);
    if (granted == JNI_TRUE) {
        gApp.depthRetryCounter = 60;
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_questdepth_panels_MainActivity_nativeSettingsAction(JNIEnv*, jobject, jint actionId) {
    gApp.pendingSettingsAction.store(actionId);
}

extern "C" JNIEXPORT void JNICALL
Java_com_questdepth_panels_MainActivity_nativeDestroy(JNIEnv* env, jobject) {
    gApp.running.store(false);
    if (gApp.renderThread.joinable()) gApp.renderThread.join();
    if (gApp.activityObj) {
        env->DeleteGlobalRef(gApp.activityObj);
        gApp.activityObj = nullptr;
    }
}
