#include "guikit/native/android_platform_window.hpp"
#include "android_keymap.hpp"
#include "guikit/context.hpp"

#include "keel/array.h"
#include "keel/math.h"
#include "keel/string.h"

#if defined(__ANDROID__) && defined(GUIKIT_NATIVE_HAS_ANDROID) && GUIKIT_NATIVE_HAS_ANDROID
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <fcntl.h>
#include <jni.h>
#include <pthread.h>
#include <unistd.h>
#endif

namespace guikit::native {

#if defined(__ANDROID__) && defined(GUIKIT_NATIVE_HAS_ANDROID) && GUIKIT_NATIVE_HAS_ANDROID

extern "C" int main(int argc, char* argv[]); // keel-lint: ignore

namespace {

constexpr keel::i32 kLooperIdWake  = 1;
constexpr keel::i32 kLooperIdInput = 2;

struct QueuedComposition {
    keel::String text;
    keel::usize cursor{0u};
    keel::usize selectionLen{0u};
};

struct QueuedKeyAction {
    keel::i32 keyCode{0};
    bool pressed{false};
};

struct QueuedDialogResult {
    keel::i32 requestId{0};
    bool accepted{false};
    keel::Array<keel::String> paths;
};

struct PendingDialogCallback {
    keel::i32 requestId{0};
    keel::Function<void(FileDialogResult)> onDone;
};

struct AndroidBridge {
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;

    int wakePipe[2]{-1, -1}; // keel-lint: ignore
    bool pipeInitialized{false};
    bool appThreadStarted{false};
    pthread_t appThread{};

    ANativeActivity* activity{nullptr};
    JavaVM* vm{nullptr};
    jobject activityObj{nullptr};
    AConfiguration* config{nullptr};

    // Optional JNI methods on dev.guikit.app.GuiKitActivity (gracefully null on stock NativeActivity)
    bool hasGuiKitActivity{false};
    jmethodID midShowSoftKeyboard{nullptr};
    jmethodID midGetClipboardText{nullptr};
    jmethodID midSetClipboardText{nullptr};
    jmethodID midIsNightMode{nullptr};
    jmethodID midGetDisplayMetrics{nullptr};
    jmethodID midOpenDocumentDialog{nullptr};
    jmethodID midCreateDocumentDialog{nullptr};
    jmethodID midFlushStagedWrites{nullptr};
    jmethodID midOpenExternalUrl{nullptr};

    ANativeWindow* pendingWindow{nullptr};
    ANativeWindow* activeWindowAck{nullptr};
    AInputQueue* pendingInputQueue{nullptr};
    AInputQueue* activeInputAck{nullptr};

    bool resumed{false};
    bool focused{true};
    bool destroyRequested{false};
    bool configDirty{true};
    bool insetsDirty{false};

    keel::i32 insetLeftPx{0};
    keel::i32 insetTopPx{0};
    keel::i32 insetRightPx{0};
    keel::i32 insetBottomPx{0};
    keel::i32 imeBottomPx{0};

    keel::Array<keel::String> pendingTextCommits;
    keel::Array<QueuedComposition> pendingCompositions;
    keel::Array<QueuedKeyAction> pendingKeyActions;
    bool hasCompositionClear{false};
    keel::Array<QueuedDialogResult> completedDialogs;
    keel::i32 nextDialogRequestId{1};

    void EnsurePipe() noexcept {
        if (pipeInitialized) {
            return;
        }
        if (::pipe(wakePipe) == 0) {
            for (int fd : wakePipe) { // keel-lint: ignore
                const int flags = ::fcntl(fd, F_GETFL, 0); // keel-lint: ignore
                if (flags >= 0) {
                    keel::discard(::fcntl(fd, F_SETFL, flags | O_NONBLOCK));
                }
            }
            pipeInitialized = true;
        }
    }

    void SignalWakeLocked() noexcept {
        if (pipeInitialized && wakePipe[1] >= 0) {
            const char byte = 1;
            keel::discard(::write(wakePipe[1], &byte, 1u));
        }
        pthread_cond_broadcast(&cond);
    }

    void DrainWakePipe() const noexcept {
        if (!pipeInitialized || wakePipe[0] < 0) {
            return;
        }
        char buf[64];
        while (::read(wakePipe[0], buf, sizeof(buf)) > 0) {}
    }

    [[nodiscard]] JNIEnv* AttachThreadEnv() const noexcept {
        if (vm == nullptr) {
            return nullptr;
        }
        JNIEnv* env = nullptr;
        if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK && env != nullptr) {
            return env;
        }
        JavaVMAttachArgs args{};
        args.version = JNI_VERSION_1_6;
        args.name = const_cast<char*>("GuiKitMain");
        args.group = nullptr;
        if (vm->AttachCurrentThread(&env, &args) == JNI_OK) {
            return env;
        }
        return nullptr;
    }
};

AndroidBridge g_bridge{};

[[nodiscard]] bool HasEglExtension(const char* extList, const char* target) noexcept {
    if (extList == nullptr || target == nullptr || target[0] == '\0') {
        return false;
    }
    const keel::StringRef exts(extList);
    const keel::StringRef needle(target);
    keel::usize pos = 0u;
    while (pos < exts.size()) {
        const keel::usize found = exts.find(needle, pos);
        if (found == keel::StringRef::npos) {
            return false;
        }
        const keel::usize end = found + needle.size();
        const bool startOk = (found == 0u || exts[found - 1u] == ' ');
        const bool endOk = (end == exts.size() || exts[end] == ' ');
        if (startOk && endOk) {
            return true;
        }
        pos = end;
    }
    return false;
}

[[nodiscard]] void* LoadAndroidGlSymbol(const char* name) noexcept {
    if (name == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<void*>(::eglGetProcAddress(name));
}

void ResolveGuiKitActivityMethods(JNIEnv* env, jobject activityObj) noexcept {
    g_bridge.hasGuiKitActivity = false;
    g_bridge.midShowSoftKeyboard = nullptr;
    g_bridge.midGetClipboardText = nullptr;
    g_bridge.midSetClipboardText = nullptr;
    g_bridge.midIsNightMode = nullptr;
    g_bridge.midGetDisplayMetrics = nullptr;
    g_bridge.midOpenDocumentDialog = nullptr;
    g_bridge.midCreateDocumentDialog = nullptr;
    g_bridge.midOpenExternalUrl = nullptr;

    if (env == nullptr || activityObj == nullptr) {
        return;
    }
    jclass cls = env->GetObjectClass(activityObj);
    if (cls == nullptr) {
        env->ExceptionClear();
        return;
    }

    auto findOptMethod = [&](const char* name, const char* sig) -> jmethodID {
        jmethodID mid = env->GetMethodID(cls, name, sig);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            return nullptr;
        }
        return mid;
    };

    g_bridge.midShowSoftKeyboard     = findOptMethod("showSoftKeyboard", "(ZIIII)V");
    g_bridge.midGetClipboardText     = findOptMethod("getClipboardText", "()Ljava/lang/String;");
    g_bridge.midSetClipboardText     = findOptMethod("setClipboardText", "(Ljava/lang/String;)V");
    g_bridge.midIsNightMode          = findOptMethod("isNightMode", "()I");
    g_bridge.midGetDisplayMetrics    = findOptMethod("getDisplayMetrics", "([F)Z");
    g_bridge.midOpenDocumentDialog   = findOptMethod("openDocumentDialog", "(ILjava/lang/String;Z)Z");
    g_bridge.midCreateDocumentDialog = findOptMethod("createDocumentDialog", "(ILjava/lang/String;Ljava/lang/String;)Z");
    g_bridge.midFlushStagedWrites    = findOptMethod("flushStagedWrites", "()V");
    g_bridge.midOpenExternalUrl      = findOptMethod("openExternalUrl", "(Ljava/lang/String;)Z");
    g_bridge.hasGuiKitActivity       = (g_bridge.midShowSoftKeyboard != nullptr);

    env->DeleteLocalRef(cls);
}

void* AndroidAppThreadEntry(void* /*arg*/) {
    ALooper* looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_INTENT);
    pthread_mutex_lock(&g_bridge.mutex);
    if (looper != nullptr && g_bridge.pipeInitialized && g_bridge.wakePipe[0] >= 0) {
        ALooper_addFd(looper, g_bridge.wakePipe[0], kLooperIdWake, ALOOPER_EVENT_INPUT, nullptr, nullptr);
    }
    // Wait until initial ANativeWindow is ready (or destroy is requested) before entering user main()
    while (g_bridge.pendingWindow == nullptr && !g_bridge.destroyRequested) {
        pthread_cond_wait(&g_bridge.cond, &g_bridge.mutex);
    }
    const bool abortStart = g_bridge.destroyRequested && g_bridge.pendingWindow == nullptr;
    JavaVM* vm = g_bridge.vm;
    ANativeActivity* act = g_bridge.activity;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (!abortStart) {
        keel::discard(g_bridge.AttachThreadEnv());
        char arg0[] = "guikit_android";
        char* argv[2] = {arg0, nullptr};
        keel::discard(main(1, argv));
    }

    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.appThreadStarted = false;
    act = g_bridge.activity;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (act != nullptr) {
        ANativeActivity_finish(act);
    }
    if (vm != nullptr) {
        keel::discard(vm->DetachCurrentThread());
    }
    return nullptr;
}

// --- ANativeActivity Lifecycle Callbacks (run on Android main Java UI thread) ---

void OnStart(ANativeActivity* /*activity*/) {}

void OnResume(ANativeActivity* /*activity*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.resumed = true;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnPause(ANativeActivity* /*activity*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.resumed = false;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnStop(ANativeActivity* /*activity*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.resumed = false;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnWindowFocusChanged(ANativeActivity* /*activity*/, int focused) { // keel-lint: ignore
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.focused = (focused != 0);
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnConfigurationChanged(ANativeActivity* activity) {
    pthread_mutex_lock(&g_bridge.mutex);
    if (g_bridge.config != nullptr && activity != nullptr && activity->assetManager != nullptr) {
        AConfiguration_fromAssetManager(g_bridge.config, activity->assetManager);
    }
    g_bridge.configDirty = true;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnNativeWindowCreated(ANativeActivity* /*activity*/, ANativeWindow* window) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingWindow = window;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnNativeWindowResized(ANativeActivity* /*activity*/, ANativeWindow* /*window*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.configDirty = true;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnNativeWindowDestroyed(ANativeActivity* /*activity*/, ANativeWindow* /*window*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingWindow = nullptr;
    g_bridge.SignalWakeLocked();
    // Wait until the render thread detaches its EGLSurface from this ANativeWindow
    while (g_bridge.appThreadStarted && g_bridge.activeWindowAck != nullptr) {
        pthread_cond_wait(&g_bridge.cond, &g_bridge.mutex);
    }
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnInputQueueCreated(ANativeActivity* /*activity*/, AInputQueue* queue) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingInputQueue = queue;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnInputQueueDestroyed(ANativeActivity* /*activity*/, AInputQueue* /*queue*/) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingInputQueue = nullptr;
    g_bridge.SignalWakeLocked();
    while (g_bridge.appThreadStarted && g_bridge.activeInputAck != nullptr) {
        pthread_cond_wait(&g_bridge.cond, &g_bridge.mutex);
    }
    pthread_mutex_unlock(&g_bridge.mutex);
}

void OnDestroy(ANativeActivity* activity) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.destroyRequested = true;
    g_bridge.pendingWindow = nullptr;
    g_bridge.pendingInputQueue = nullptr;
    const bool waitThread = g_bridge.appThreadStarted;
    const pthread_t threadToJoin = g_bridge.appThread;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);

    if (waitThread) {
        keel::discard(pthread_join(threadToJoin, nullptr));
    }

    pthread_mutex_lock(&g_bridge.mutex);
    if (activity != nullptr && activity->env != nullptr && g_bridge.activityObj != nullptr) {
        activity->env->DeleteGlobalRef(g_bridge.activityObj);
        g_bridge.activityObj = nullptr;
    }
    if (g_bridge.config != nullptr) {
        AConfiguration_delete(g_bridge.config);
        g_bridge.config = nullptr;
    }
    g_bridge.activity = nullptr;
    g_bridge.hasGuiKitActivity = false;
    pthread_mutex_unlock(&g_bridge.mutex);
}

} // namespace

extern "C" JNIEXPORT void ANativeActivity_onCreate(
    ANativeActivity* activity,
    void* /*savedState*/,
    size_t /*savedStateSize*/ // keel-lint: ignore
) {
    if (activity == nullptr) {
        return;
    }

    activity->callbacks->onStart                 = &OnStart;
    activity->callbacks->onResume                = &OnResume;
    activity->callbacks->onPause                 = &OnPause;
    activity->callbacks->onStop                  = &OnStop;
    activity->callbacks->onDestroy               = &OnDestroy;
    activity->callbacks->onWindowFocusChanged    = &OnWindowFocusChanged;
    activity->callbacks->onNativeWindowCreated   = &OnNativeWindowCreated;
    activity->callbacks->onNativeWindowResized   = &OnNativeWindowResized;
    activity->callbacks->onNativeWindowDestroyed = &OnNativeWindowDestroyed;
    activity->callbacks->onInputQueueCreated     = &OnInputQueueCreated;
    activity->callbacks->onInputQueueDestroyed   = &OnInputQueueDestroyed;
    activity->callbacks->onConfigurationChanged  = &OnConfigurationChanged;

    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.EnsurePipe();
    g_bridge.activity = activity;
    g_bridge.vm = activity->vm;
    g_bridge.destroyRequested = false;

    if (activity->env != nullptr) {
        if (g_bridge.activityObj != nullptr) {
            activity->env->DeleteGlobalRef(g_bridge.activityObj);
        }
        g_bridge.activityObj = activity->env->NewGlobalRef(activity->clazz);
        ResolveGuiKitActivityMethods(activity->env, g_bridge.activityObj);
    }

    if (g_bridge.config == nullptr) {
        g_bridge.config = AConfiguration_new();
    }
    if (g_bridge.config != nullptr && activity->assetManager != nullptr) {
        AConfiguration_fromAssetManager(g_bridge.config, activity->assetManager);
    }
    g_bridge.configDirty = true;

    if (!g_bridge.appThreadStarted) {
        pthread_attr_t attr{};
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
        if (pthread_create(&g_bridge.appThread, &attr, &AndroidAppThreadEntry, nullptr) == 0) {
            g_bridge.appThreadStarted = true;
        }
        pthread_attr_destroy(&attr);
    } else {
        g_bridge.SignalWakeLocked();
    }
    pthread_mutex_unlock(&g_bridge.mutex);
}

// --- JNI Native Callbacks from dev.guikit.app.GuiKitActivity ---

extern "C" JNIEXPORT void JNICALL Java_dev_guikit_app_GuiKitActivity_nativeOnWindowInsetsChanged(
    JNIEnv* /*env*/,
    jclass /*cls*/,
    jint leftPx,
    jint topPx,
    jint rightPx,
    jint bottomPx,
    jint imeBottomPx
) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.insetLeftPx   = keel::max(0, keel::as<keel::i32>(leftPx));
    g_bridge.insetTopPx    = keel::max(0, keel::as<keel::i32>(topPx));
    g_bridge.insetRightPx  = keel::max(0, keel::as<keel::i32>(rightPx));
    g_bridge.insetBottomPx = keel::max(0, keel::as<keel::i32>(bottomPx));
    g_bridge.imeBottomPx   = keel::max(0, keel::as<keel::i32>(imeBottomPx));
    g_bridge.insetsDirty   = true;
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

extern "C" JNIEXPORT void JNICALL Java_dev_guikit_app_GuiKitActivity_nativeOnTextInput(
    JNIEnv* env,
    jclass /*cls*/,
    jstring text
) {
    if (env == nullptr || text == nullptr) {
        return;
    }
    const char* utf8 = env->GetStringUTFChars(text, nullptr);
    if (utf8 != nullptr) {
        pthread_mutex_lock(&g_bridge.mutex);
        if (utf8[0] != '\0') {
            g_bridge.pendingTextCommits.push_back(keel::String::from(utf8));
        } else {
            g_bridge.hasCompositionClear = true;
        }
        g_bridge.SignalWakeLocked();
        pthread_mutex_unlock(&g_bridge.mutex);
        env->ReleaseStringUTFChars(text, utf8);
    }
}

extern "C" JNIEXPORT void JNICALL Java_dev_guikit_app_GuiKitActivity_nativeOnTextComposition(
    JNIEnv* env,
    jclass /*cls*/,
    jstring preedit,
    jint cursorByte,
    jint selectionBytes
) {
    if (env == nullptr) {
        return;
    }
    keel::String str;
    if (preedit != nullptr) {
        const char* utf8 = env->GetStringUTFChars(preedit, nullptr);
        if (utf8 != nullptr) {
            str = keel::String::from(utf8);
            env->ReleaseStringUTFChars(preedit, utf8);
        }
    }
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingCompositions.push_back(QueuedComposition{
        .text = keel::move(str),
        .cursor = keel::as<keel::usize>(keel::max(0, keel::as<keel::i32>(cursorByte))),
        .selectionLen = keel::as<keel::usize>(keel::max(0, keel::as<keel::i32>(selectionBytes)))
    });
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

extern "C" JNIEXPORT void JNICALL Java_dev_guikit_app_GuiKitActivity_nativeOnKeyAction(
    JNIEnv* /*env*/,
    jclass /*cls*/,
    jint keyCode,
    jboolean pressed
) {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.pendingKeyActions.push_back(QueuedKeyAction{
        .keyCode = keel::as<keel::i32>(keyCode),
        .pressed = (pressed == JNI_TRUE)
    });
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

extern "C" JNIEXPORT void JNICALL Java_dev_guikit_app_GuiKitActivity_nativeOnFileDialogResult(
    JNIEnv* env,
    jclass /*cls*/,
    jint requestId,
    jobjectArray pathsArray
) {
    QueuedDialogResult out{};
    out.requestId = keel::as<keel::i32>(requestId);
    if (env != nullptr && pathsArray != nullptr) {
        const jsize count = env->GetArrayLength(pathsArray);
        for (jsize i = 0; i < count; ++i) {
            auto jpath = static_cast<jstring>(env->GetObjectArrayElement(pathsArray, i));
            if (jpath != nullptr) {
                const char* utf8 = env->GetStringUTFChars(jpath, nullptr);
                if (utf8 != nullptr && utf8[0] != '\0') {
                    out.paths.push_back(keel::String::from(utf8));
                }
                if (utf8 != nullptr) {
                    env->ReleaseStringUTFChars(jpath, utf8);
                }
                env->DeleteLocalRef(jpath);
            }
        }
        out.accepted = !out.paths.empty();
    }
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.completedDialogs.push_back(keel::move(out));
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
}

// ==============================================================================
// AndroidPlatformWindow::Impl (Android NDK + EGL + OpenGL ES 3.0)
// ==============================================================================

struct AndroidPlatformWindow::Impl {
    PlatformWindowDesc desc{};
    WindowHostCallbacks callbacks{};
    Context* boundUi{nullptr};

    ALooper* looper{nullptr};
    ANativeWindow* window{nullptr};
    AInputQueue* inputQueue{nullptr};

    EGLDisplay eglDisplay{EGL_NO_DISPLAY};
    EGLConfig eglConfig{nullptr};
    EGLContext eglContext{EGL_NO_CONTEXT};
    EGLSurface eglSurface{EGL_NO_SURFACE};
    EGLSurface fallbackPbuffer{EGL_NO_SURFACE};
    bool surfacelessSupported{false};

    keel::i32 width{1};
    keel::i32 height{1};
    keel::f32 dpiScale{2.0f};
    keel::f32 displayPxPerMm{(160.0f * 2.0f) / 25.4f};

    bool vsyncEnabled{true};
    bool resumed{false};
    bool focused{true};
    bool shouldClose{false};
    bool textInputActive{false};
    Rect lastCaretRectPx{};

    keel::Array<PendingDialogCallback> pendingDialogCallbacks;

    void UpdateMetricsLocked() noexcept {
        keel::f32 density = 0.0f;
        keel::f32 xdpi = 0.0f;
        keel::f32 ydpi = 0.0f;

        JNIEnv* env = g_bridge.AttachThreadEnv();
        if (env != nullptr && g_bridge.activityObj != nullptr && g_bridge.midGetDisplayMetrics != nullptr) {
            jfloatArray arr = env->NewFloatArray(3);
            if (arr != nullptr) {
                const jboolean ok = env->CallBooleanMethod(g_bridge.activityObj, g_bridge.midGetDisplayMetrics, arr);
                if (!env->ExceptionCheck() && ok == JNI_TRUE) {
                    jfloat vals[3]{};
                    env->GetFloatArrayRegion(arr, 0, 3, vals);
                    density = vals[0];
                    xdpi = vals[1];
                    ydpi = vals[2];
                } else {
                    env->ExceptionClear();
                }
                env->DeleteLocalRef(arr);
            }
        }

        if (density <= 0.1f && g_bridge.config != nullptr) {
            const int32_t dpi = AConfiguration_getDensity(g_bridge.config); // keel-lint: ignore
            if (dpi > 0 && dpi != ACONFIGURATION_DENSITY_NONE && dpi != ACONFIGURATION_DENSITY_ANY) {
                density = keel::as<keel::f32>(dpi) / 160.0f;
                xdpi = keel::as<keel::f32>(dpi);
                ydpi = keel::as<keel::f32>(dpi);
            }
        }
        if (density <= 0.1f) {
            density = 2.0f;
        }
        dpiScale = desc.highDpi ? keel::clamp(density, 0.75f, 6.0f) : 1.0f;

        const keel::f32 avgDpi = (xdpi > 40.0f && ydpi > 40.0f) ? (0.5f * (xdpi + ydpi)) : (160.0f * density);
        displayPxPerMm = keel::clamp(avgDpi / 25.4f, 2.0f, 30.0f);
    }

    void ApplyInsetsToContext(Context& ui, keel::i32 lPx, keel::i32 tPx, keel::i32 rPx, keel::i32 bPx, keel::i32 imePx) const noexcept {
        const keel::f32 invScale = 1.0f / keel::max(0.1f, dpiScale);
        Padding safe{};
        safe.left   = keel::as<keel::f32>(lPx) * invScale;
        safe.top    = keel::as<keel::f32>(tPx) * invScale;
        safe.right  = keel::as<keel::f32>(rPx) * invScale;
        safe.bottom = keel::as<keel::f32>(bPx) * invScale;
        ui.SetSafeAreaInsets(safe);
        ui.SetKeyboardOcclusionHeight(keel::as<keel::f32>(imePx) * invScale);
    }

    bool ChooseConfig(keel::i32 msaaSamples, EGLConfig& outCfg) const noexcept {
        const EGLint sampleBuffers = (msaaSamples > 1) ? 1 : 0;
        const EGLint samples = (msaaSamples > 1) ? msaaSamples : 0;
        const EGLint attribs[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_STENCIL_SIZE, 8,
            EGL_SAMPLE_BUFFERS, sampleBuffers,
            EGL_SAMPLES, samples,
            EGL_NONE
        };
        EGLint numConfigs = 0;
        return ::eglChooseConfig(eglDisplay, attribs, &outCfg, 1, &numConfigs) == EGL_TRUE && numConfigs > 0;
    }

    bool InitEglContext() noexcept {
        eglDisplay = ::eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (eglDisplay == EGL_NO_DISPLAY) {
            return false;
        }
        EGLint major = 0;
        EGLint minor = 0;
        if (::eglInitialize(eglDisplay, &major, &minor) != EGL_TRUE) {
            eglDisplay = EGL_NO_DISPLAY;
            return false;
        }

        const keel::i32 reqSamples = (desc.msaaSamples > 1) ? desc.msaaSamples : 0;
        if (!ChooseConfig(reqSamples, eglConfig)) {
            if (reqSamples == 0 || !ChooseConfig(0, eglConfig)) {
                ::eglTerminate(eglDisplay);
                eglDisplay = EGL_NO_DISPLAY;
                return false;
            }
        }

        const EGLint ctxAttribs[] = {
            EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL_NONE
        };
        eglContext = ::eglCreateContext(eglDisplay, eglConfig, EGL_NO_CONTEXT, ctxAttribs);
        if (eglContext == EGL_NO_CONTEXT) {
            ::eglTerminate(eglDisplay);
            eglDisplay = EGL_NO_DISPLAY;
            return false;
        }

        const char* exts = ::eglQueryString(eglDisplay, EGL_EXTENSIONS);
        surfacelessSupported = HasEglExtension(exts, "EGL_KHR_surfaceless_context");
        if (!surfacelessSupported) {
            const EGLint pbAttribs[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
            fallbackPbuffer = ::eglCreatePbufferSurface(eglDisplay, eglConfig, pbAttribs);
        }
        return true;
    }

    bool BindCurrentFallback() noexcept {
        if (eglDisplay == EGL_NO_DISPLAY || eglContext == EGL_NO_CONTEXT) {
            return false;
        }
        const EGLSurface surf = surfacelessSupported ? EGL_NO_SURFACE : fallbackPbuffer;
        return ::eglMakeCurrent(eglDisplay, surf, surf, eglContext) == EGL_TRUE;
    }

    void DetachWindowSurface() noexcept {
        if (eglDisplay != EGL_NO_DISPLAY && eglSurface != EGL_NO_SURFACE) {
            keel::discard(BindCurrentFallback());
            ::eglDestroySurface(eglDisplay, eglSurface);
            eglSurface = EGL_NO_SURFACE;
        }
        window = nullptr;
    }

    bool AttachWindowSurface(ANativeWindow* newWin, Context* ui) noexcept {
        if (newWin == window && eglSurface != EGL_NO_SURFACE) {
            return true;
        }
        DetachWindowSurface();
        if (newWin == nullptr || eglDisplay == EGL_NO_DISPLAY || eglContext == EGL_NO_CONTEXT) {
            return false;
        }

        EGLint nativeFormat = 0;
        if (::eglGetConfigAttrib(eglDisplay, eglConfig, EGL_NATIVE_VISUAL_ID, &nativeFormat) == EGL_TRUE && nativeFormat != 0) {
            keel::discard(ANativeWindow_setBuffersGeometry(newWin, 0, 0, nativeFormat));
        }

        eglSurface = ::eglCreateWindowSurface(eglDisplay, eglConfig, newWin, nullptr);
        if (eglSurface == EGL_NO_SURFACE) {
            return false;
        }
        if (::eglMakeCurrent(eglDisplay, eglSurface, eglSurface, eglContext) != EGL_TRUE) {
            ::eglDestroySurface(eglDisplay, eglSurface);
            eglSurface = EGL_NO_SURFACE;
            return false;
        }
        keel::discard(::eglSwapInterval(eglDisplay, vsyncEnabled ? 1 : 0));
        window = newWin;

        EGLint w = ANativeWindow_getWidth(window);
        EGLint h = ANativeWindow_getHeight(window);
        ::eglQuerySurface(eglDisplay, eglSurface, EGL_WIDTH, &w);
        ::eglQuerySurface(eglDisplay, eglSurface, EGL_HEIGHT, &h);
        if (w > 0 && h > 0) {
            const bool sizeChanged = (w != width || h != height);
            width = keel::as<keel::i32>(w);
            height = keel::as<keel::i32>(h);
            if (ui != nullptr) {
                ui->InvalidateAll();
                ui->RequestRepaint(3);
            }
            if (sizeChanged && callbacks.onResize) {
                callbacks.onResize(width, height);
            }
        }
        return true;
    }

    void SyncInputQueue(AInputQueue* targetQueue) noexcept {
        if (targetQueue == inputQueue) {
            return;
        }
        if (inputQueue != nullptr) {
            AInputQueue_detachLooper(inputQueue);
            inputQueue = nullptr;
        }
        if (targetQueue != nullptr && looper != nullptr) {
            AInputQueue_attachLooper(targetQueue, looper, kLooperIdInput, nullptr, nullptr);
            inputQueue = targetQueue;
        }
    }

    void SyncBridgeState(Context& ui) {
        keel::Array<keel::String> commits;
        keel::Array<QueuedComposition> compositions;
        keel::Array<QueuedKeyAction> keyActions;
        bool clearComp = false;
        keel::Array<QueuedDialogResult> doneDialogs;
        bool applyInsets = false;
        keel::i32 inL = 0, inT = 0, inR = 0, inB = 0, inIme = 0;

        pthread_mutex_lock(&g_bridge.mutex);
        g_bridge.DrainWakePipe();

        if (g_bridge.destroyRequested) {
            shouldClose = true;
        }

        const bool prevResumed = resumed;
        resumed = g_bridge.resumed;
        const bool prevFocused = focused;
        focused = g_bridge.focused;

        if (g_bridge.configDirty) {
            g_bridge.configDirty = false;
            UpdateMetricsLocked();
            ui.InvalidateAll();
            ui.RequestRepaint(2);
        }

        if (g_bridge.insetsDirty) {
            g_bridge.insetsDirty = false;
            applyInsets = true;
            inL   = g_bridge.insetLeftPx;
            inT   = g_bridge.insetTopPx;
            inR   = g_bridge.insetRightPx;
            inB   = g_bridge.insetBottomPx;
            inIme = g_bridge.imeBottomPx;
        }

        if (g_bridge.pendingInputQueue != inputQueue) {
            SyncInputQueue(g_bridge.pendingInputQueue);
            g_bridge.activeInputAck = inputQueue;
            pthread_cond_broadcast(&g_bridge.cond);
        }

        if (g_bridge.pendingWindow != window) {
            if (g_bridge.pendingWindow == nullptr) {
                ui.OnTouchCancel();
                DetachWindowSurface();
            } else {
                keel::discard(AttachWindowSurface(g_bridge.pendingWindow, &ui));
            }
            g_bridge.activeWindowAck = window;
            pthread_cond_broadcast(&g_bridge.cond);
        } else if (window != nullptr && eglSurface != EGL_NO_SURFACE) {
            EGLint curW = width;
            EGLint curH = height;
            ::eglQuerySurface(eglDisplay, eglSurface, EGL_WIDTH, &curW);
            ::eglQuerySurface(eglDisplay, eglSurface, EGL_HEIGHT, &curH);
            if (curW > 0 && curH > 0 && (curW != width || curH != height)) {
                width = keel::as<keel::i32>(curW);
                height = keel::as<keel::i32>(curH);
                ui.InvalidateAll();
                ui.RequestRepaint(3);
                if (callbacks.onResize) {
                    callbacks.onResize(width, height);
                }
            }
        }

        if (!g_bridge.pendingTextCommits.empty()) {
            commits = keel::move(g_bridge.pendingTextCommits);
            g_bridge.pendingTextCommits.clear();
        }
        if (!g_bridge.pendingCompositions.empty()) {
            compositions = keel::move(g_bridge.pendingCompositions);
            g_bridge.pendingCompositions.clear();
        }
        if (!g_bridge.pendingKeyActions.empty()) {
            keyActions = keel::move(g_bridge.pendingKeyActions);
            g_bridge.pendingKeyActions.clear();
        }
        clearComp = g_bridge.hasCompositionClear;
        g_bridge.hasCompositionClear = false;

        if (!g_bridge.completedDialogs.empty()) {
            doneDialogs = keel::move(g_bridge.completedDialogs);
            g_bridge.completedDialogs.clear();
        }
        pthread_mutex_unlock(&g_bridge.mutex);

        if (prevFocused && !focused) {
            ui.OnTouchCancel();
            ui.OnFocusLost();
        } else if (!prevFocused && focused) {
            ui.InvalidateAll();
            ui.RequestRepaint(2);
        }
        if (!prevResumed && resumed) {
            ui.InvalidateAll();
            ui.RequestRepaint(3);
        }

        if (applyInsets) {
            ApplyInsetsToContext(ui, inL, inT, inR, inB, inIme);
        }
        if (clearComp) {
            ui.OnTextComposition("", 0u, 0u);
        }
        for (const auto& comp : compositions) {
            ui.OnTextComposition(comp.text.as_ref(), comp.cursor, comp.selectionLen);
        }
        for (const auto& txt : commits) {
            ui.OnTextInput(txt.as_ref());
        }
        for (const auto& ka : keyActions) {
            const Key mapped = android_detail::MapAndroidKeyCode(ka.keyCode);
            if (mapped != Key::None) {
                if (ka.pressed) {
                    ui.OnKeyDown(mapped, {});
                } else {
                    ui.OnKeyUp(mapped, {});
                }
            }
        }
        if (!doneDialogs.empty()) {
            ui.ResetMouseButtonsAfterModalDialog();
            for (auto& d : doneDialogs) {
                for (keel::usize i = 0u; i < pendingDialogCallbacks.size(); ++i) {
                    if (pendingDialogCallbacks[i].requestId == d.requestId) {
                        auto cb = keel::move(pendingDialogCallbacks[i].onDone);
                        pendingDialogCallbacks.remove_at(i);
                        if (cb) {
                            cb(FileDialogResult{
                                .accepted = d.accepted,
                                .supported = true,
                                .paths = keel::move(d.paths)
                            });
                        }
                        break;
                    }
                }
            }
            ui.InvalidateAll();
            ui.RequestRepaint(2);
        }
    }

    void DrainInputQueue(Context& ui) {
        if (inputQueue == nullptr) {
            return;
        }
        AInputEvent* event = nullptr;
        while (AInputQueue_getEvent(inputQueue, &event) >= 0 && event != nullptr) {
            if (AInputQueue_preDispatchEvent(inputQueue, event) != 0) {
                continue;
            }
            int32_t handled = 0; // keel-lint: ignore
            const int32_t evType = AInputEvent_getType(event); // keel-lint: ignore

            if (evType == AINPUT_EVENT_TYPE_MOTION) {
                const int32_t source = AInputEvent_getSource(event); // keel-lint: ignore
                if ((source & AINPUT_SOURCE_CLASS_POINTER) != 0) {
                    const int32_t actionFull = AMotionEvent_getAction(event); // keel-lint: ignore
                    const int32_t actionMasked = actionFull & AMOTION_EVENT_ACTION_MASK; // keel-lint: ignore
                    const size_t ptrIdx = static_cast<size_t>( // keel-lint: ignore
                        (actionFull & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT
                    );
                    const size_t ptrCount = AMotionEvent_getPointerCount(event); // keel-lint: ignore

                    switch (actionMasked) {
                        case AMOTION_EVENT_ACTION_DOWN:
                        case AMOTION_EVENT_ACTION_POINTER_DOWN:
                            if (ptrIdx < ptrCount) {
                                const keel::i64 pid = AMotionEvent_getPointerId(event, ptrIdx);
                                const Vec2 pos{
                                    AMotionEvent_getX(event, ptrIdx),
                                    AMotionEvent_getY(event, ptrIdx)
                                };
                                ui.OnTouchDown(pid, pos);
                                handled = 1;
                            }
                            break;

                        case AMOTION_EVENT_ACTION_MOVE:
                            for (size_t i = 0u; i < ptrCount; ++i) { // keel-lint: ignore
                                const keel::i64 pid = AMotionEvent_getPointerId(event, i);
                                const Vec2 pos{
                                    AMotionEvent_getX(event, i),
                                    AMotionEvent_getY(event, i)
                                };
                                ui.OnTouchMove(pid, pos);
                            }
                            handled = 1;
                            break;

                        case AMOTION_EVENT_ACTION_UP:
                        case AMOTION_EVENT_ACTION_POINTER_UP:
                            if (ptrIdx < ptrCount) {
                                const keel::i64 pid = AMotionEvent_getPointerId(event, ptrIdx);
                                const Vec2 pos{
                                    AMotionEvent_getX(event, ptrIdx),
                                    AMotionEvent_getY(event, ptrIdx)
                                };
                                ui.OnTouchUp(pid, pos);
                                handled = 1;
                            }
                            break;

                        case AMOTION_EVENT_ACTION_CANCEL:
                            ui.OnTouchCancel();
                            handled = 1;
                            break;

                        case AMOTION_EVENT_ACTION_HOVER_MOVE:
                            if (ptrCount > 0u) {
                                ui.OnMouseMove({AMotionEvent_getX(event, 0u), AMotionEvent_getY(event, 0u)});
                                handled = 1;
                            }
                            break;

                        case AMOTION_EVENT_ACTION_SCROLL:
                            if (ptrCount > 0u) {
                                ui.OnMouseMove({AMotionEvent_getX(event, 0u), AMotionEvent_getY(event, 0u)});
                                const keel::f32 hScroll = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_HSCROLL, 0u);
                                const keel::f32 vScroll = AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_VSCROLL, 0u);
                                if (hScroll != 0.0f || vScroll != 0.0f) {
                                    ui.OnMouseWheel(hScroll, vScroll);
                                }
                                handled = 1;
                            }
                            break;

                        default:
                            break;
                    }
                }
            } else if (evType == AINPUT_EVENT_TYPE_KEY) {
                const int32_t keyAction = AKeyEvent_getAction(event); // keel-lint: ignore
                const keel::i32 keyCode = keel::as<keel::i32>(AKeyEvent_getKeyCode(event));
                const keel::i32 meta    = keel::as<keel::i32>(AKeyEvent_getMetaState(event));
                const KeyModifiers mods = android_detail::MapAndroidMetaState(meta);
                const Key mapped        = android_detail::MapAndroidKeyCode(keyCode);

                if (keyCode == android_detail::kKeycodeBack) {
                    const bool interceptBack =
                        ui.GetOpenPopupId().IsValid() ||
                        ui.HasOpenPopover() ||
                        ui.HasModalAboveCurrentScope() ||
                        ui.WantsTextInput() ||
                        ui.GetFocusedId().IsValid();
                    if (interceptBack) {
                        if (keyAction == AKEY_EVENT_ACTION_DOWN) {
                            ui.OnKeyDown(Key::Escape, mods);
                        } else if (keyAction == AKEY_EVENT_ACTION_UP) {
                            ui.OnKeyUp(Key::Escape, mods);
                        }
                        handled = 1;
                    }
                } else if (mapped != Key::None) {
                    ui.SetKeyModifiers(mods);
                    if (keyAction == AKEY_EVENT_ACTION_DOWN) {
                        ui.OnKeyDown(mapped, mods);
                        handled = 1;
                    } else if (keyAction == AKEY_EVENT_ACTION_UP) {
                        ui.OnKeyUp(mapped, mods);
                        handled = 1;
                    }
                }
            }

            AInputQueue_finishEvent(inputQueue, event, handled);
        }
    }
};

AndroidPlatformWindow::AndroidPlatformWindow() noexcept = default;
AndroidPlatformWindow::~AndroidPlatformWindow() { Destroy(); }

bool AndroidPlatformWindow::IsRuntimeAvailable() noexcept {
    pthread_mutex_lock(&g_bridge.mutex);
    const bool ok = (g_bridge.activity != nullptr);
    pthread_mutex_unlock(&g_bridge.mutex);
    return ok;
}

bool AndroidPlatformWindow::Create(
    const PlatformWindowDesc& desc,
    Context& ui,
    WindowHostCallbacks callbacks
) {
    Destroy();
    m_impl = keel::make_unique<Impl>();
    m_impl->desc = desc;
    m_impl->callbacks = keel::move(callbacks);
    m_impl->boundUi = &ui;
    m_impl->vsyncEnabled = desc.vsync;
    m_impl->looper = ALooper_forThread();
    if (m_impl->looper == nullptr) {
        m_impl->looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_INTENT);
    }

    if (!m_impl->InitEglContext()) {
        Destroy();
        return false;
    }

    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.EnsurePipe();
    if (m_impl->looper != nullptr && g_bridge.pipeInitialized && g_bridge.wakePipe[0] >= 0) {
        ALooper_addFd(m_impl->looper, g_bridge.wakePipe[0], kLooperIdWake, ALOOPER_EVENT_INPUT, nullptr, nullptr);
    }
    m_impl->resumed = g_bridge.resumed;
    m_impl->focused = g_bridge.focused;
    m_impl->UpdateMetricsLocked();
    ANativeWindow* initWin = g_bridge.pendingWindow;
    AInputQueue* initQueue = g_bridge.pendingInputQueue;
    const keel::i32 inL = g_bridge.insetLeftPx;
    const keel::i32 inT = g_bridge.insetTopPx;
    const keel::i32 inR = g_bridge.insetRightPx;
    const keel::i32 inB = g_bridge.insetBottomPx;
    const keel::i32 inIme = g_bridge.imeBottomPx;
    g_bridge.configDirty = false;
    g_bridge.insetsDirty = false;
    pthread_mutex_unlock(&g_bridge.mutex);

    m_impl->ApplyInsetsToContext(ui, inL, inT, inR, inB, inIme);

    if (initWin != nullptr) {
        keel::discard(m_impl->AttachWindowSurface(initWin, &ui));
    } else {
        keel::discard(m_impl->BindCurrentFallback());
    }

    pthread_mutex_lock(&g_bridge.mutex);
    m_impl->SyncInputQueue(initQueue);
    g_bridge.activeWindowAck = m_impl->window;
    g_bridge.activeInputAck = m_impl->inputQueue;
    pthread_cond_broadcast(&g_bridge.cond);
    pthread_mutex_unlock(&g_bridge.mutex);

    ui.SetClipboardCallbacks(
        []() -> keel::String {
            keel::String out;
            pthread_mutex_lock(&g_bridge.mutex);
            JNIEnv* env = g_bridge.AttachThreadEnv();
            jobject actObj = g_bridge.activityObj;
            jmethodID mid = g_bridge.midGetClipboardText;
            pthread_mutex_unlock(&g_bridge.mutex);

            if (env != nullptr && actObj != nullptr && mid != nullptr) {
                auto jstr = static_cast<jstring>(env->CallObjectMethod(actObj, mid));
                if (!env->ExceptionCheck() && jstr != nullptr) {
                    const char* utf8 = env->GetStringUTFChars(jstr, nullptr);
                    if (utf8 != nullptr) {
                        out = keel::String::from(utf8);
                        env->ReleaseStringUTFChars(jstr, utf8);
                    }
                    env->DeleteLocalRef(jstr);
                } else {
                    env->ExceptionClear();
                }
            }
            return out;
        },
        [](keel::StringRef text) {
            pthread_mutex_lock(&g_bridge.mutex);
            JNIEnv* env = g_bridge.AttachThreadEnv();
            jobject actObj = g_bridge.activityObj;
            jmethodID mid = g_bridge.midSetClipboardText;
            pthread_mutex_unlock(&g_bridge.mutex);

            if (env != nullptr && actObj != nullptr && mid != nullptr) {
                const keel::String owned = keel::String::from(text);
                jstring jstr = env->NewStringUTF(owned.c_str());
                if (jstr != nullptr) {
                    env->CallVoidMethod(actObj, mid, jstr);
                    if (env->ExceptionCheck()) {
                        env->ExceptionClear();
                    }
                    env->DeleteLocalRef(jstr);
                }
            }
        }
    );

    return true;
}

void AndroidPlatformWindow::Destroy() noexcept {
    if (!m_impl) {
        return;
    }
    if (m_impl->textInputActive) {
        SetTextInputActive(false, Rect{});
    }
    if (m_impl->boundUi != nullptr) {
        m_impl->boundUi->SetClipboardCallbacks({}, {});
        m_impl->boundUi = nullptr;
    }

    pthread_mutex_lock(&g_bridge.mutex);
    JNIEnv* env = g_bridge.AttachThreadEnv();
    jobject actObj = g_bridge.activityObj;
    jmethodID midFlush = g_bridge.midFlushStagedWrites;
    m_impl->SyncInputQueue(nullptr);
    g_bridge.activeInputAck = nullptr;
    m_impl->DetachWindowSurface();
    g_bridge.activeWindowAck = nullptr;
    pthread_cond_broadcast(&g_bridge.cond);
    pthread_mutex_unlock(&g_bridge.mutex);

    if (env != nullptr && actObj != nullptr && midFlush != nullptr) {
        env->CallVoidMethod(actObj, midFlush);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    }

    if (m_impl->eglDisplay != EGL_NO_DISPLAY) {
        ::eglMakeCurrent(m_impl->eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (m_impl->fallbackPbuffer != EGL_NO_SURFACE) {
            ::eglDestroySurface(m_impl->eglDisplay, m_impl->fallbackPbuffer);
            m_impl->fallbackPbuffer = EGL_NO_SURFACE;
        }
        if (m_impl->eglContext != EGL_NO_CONTEXT) {
            ::eglDestroyContext(m_impl->eglDisplay, m_impl->eglContext);
            m_impl->eglContext = EGL_NO_CONTEXT;
        }
        ::eglTerminate(m_impl->eglDisplay);
        m_impl->eglDisplay = EGL_NO_DISPLAY;
    }
    m_impl.reset();
}

bool AndroidPlatformWindow::PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) {
    if (!m_impl) {
        return false;
    }

    m_impl->SyncBridgeState(ui);
    m_impl->DrainInputQueue(ui);
    if (m_impl->shouldClose) {
        return false;
    }

    // When paused/stopped or without an active ANativeWindow, sleep at 0% CPU until woken
    while (!m_impl->shouldClose && (!m_impl->resumed || m_impl->window == nullptr || m_impl->eglSurface == EGL_NO_SURFACE)) {
        int events = 0; // keel-lint: ignore
        keel::discard(ALooper_pollOnce(-1, nullptr, &events, nullptr));
        m_impl->SyncBridgeState(ui);
        m_impl->DrainInputQueue(ui);
    }
    if (m_impl->shouldClose) {
        return false;
    }

    if (reactiveMode && !ui.NeedsRepaint()) {
        const int timeoutMs = (sleepTimeoutMs <= 0) ? -1 : sleepTimeoutMs; // keel-lint: ignore
        int events = 0; // keel-lint: ignore
        if (ALooper_pollOnce(timeoutMs, nullptr, &events, nullptr) >= 0) {
            m_impl->SyncBridgeState(ui);
            m_impl->DrainInputQueue(ui);
        }
    }

    return !m_impl->shouldClose;
}

void AndroidPlatformWindow::WakeUp() noexcept {
    pthread_mutex_lock(&g_bridge.mutex);
    g_bridge.SignalWakeLocked();
    pthread_mutex_unlock(&g_bridge.mutex);
    if (m_impl && m_impl->looper != nullptr) {
        ALooper_wake(m_impl->looper);
    }
}

bool AndroidPlatformWindow::MakeContextCurrent() noexcept {
    if (!m_impl || m_impl->eglDisplay == EGL_NO_DISPLAY || m_impl->eglContext == EGL_NO_CONTEXT) {
        return false;
    }
    if (m_impl->eglSurface != EGL_NO_SURFACE) {
        return ::eglMakeCurrent(m_impl->eglDisplay, m_impl->eglSurface, m_impl->eglSurface, m_impl->eglContext) == EGL_TRUE;
    }
    return m_impl->BindCurrentFallback();
}

void AndroidPlatformWindow::SwapBuffers() noexcept {
    if (!m_impl || m_impl->eglDisplay == EGL_NO_DISPLAY || m_impl->eglSurface == EGL_NO_SURFACE) {
        return;
    }
    if (::eglSwapBuffers(m_impl->eglDisplay, m_impl->eglSurface) != EGL_TRUE) {
        const EGLint err = ::eglGetError();
        if (err == EGL_BAD_SURFACE || err == EGL_BAD_NATIVE_WINDOW) {
            m_impl->DetachWindowSurface();
        }
    }
}

GlProcAddressFn AndroidPlatformWindow::GetGlProcAddressFn() const noexcept {
    return &LoadAndroidGlSymbol;
}

keel::i32 AndroidPlatformWindow::GetFramebufferWidth() const noexcept {
    return m_impl ? m_impl->width : 0;
}

keel::i32 AndroidPlatformWindow::GetFramebufferHeight() const noexcept {
    return m_impl ? m_impl->height : 0;
}

keel::f32 AndroidPlatformWindow::GetDpiScale() const noexcept {
    return m_impl ? m_impl->dpiScale : 1.0f;
}

keel::f32 AndroidPlatformWindow::GetDisplayPixelsPerMm() const noexcept {
    return m_impl ? m_impl->displayPxPerMm : (96.0f / 25.4f);
}

bool AndroidPlatformWindow::IsMinimized() const noexcept {
    return !m_impl || !m_impl->resumed || m_impl->window == nullptr || m_impl->eglSurface == EGL_NO_SURFACE;
}

bool AndroidPlatformWindow::ShouldRenderFrame() const noexcept {
    return m_impl && m_impl->resumed && m_impl->window != nullptr && m_impl->eglSurface != EGL_NO_SURFACE;
}

bool AndroidPlatformWindow::IsVsyncEnabled() const noexcept {
    return !m_impl || m_impl->vsyncEnabled;
}

void AndroidPlatformWindow::SetVsyncEnabled(bool enabled) noexcept {
    if (!m_impl) {
        return;
    }
    m_impl->vsyncEnabled = enabled;
    if (m_impl->eglDisplay != EGL_NO_DISPLAY && m_impl->eglSurface != EGL_NO_SURFACE) {
        keel::discard(::eglSwapInterval(m_impl->eglDisplay, enabled ? 1 : 0));
    }
}

void AndroidPlatformWindow::SetCursor(CursorType /*cursor*/) noexcept {}

void AndroidPlatformWindow::SetTextInputActive(bool active, Rect caretRectPx) noexcept {
    if (!m_impl) {
        return;
    }
    const bool stateChanged = (active != m_impl->textInputActive);
    const bool caretChanged = active && (
        keel::abs(caretRectPx.x - m_impl->lastCaretRectPx.x) > 1.0f ||
        keel::abs(caretRectPx.y - m_impl->lastCaretRectPx.y) > 1.0f ||
        keel::abs(caretRectPx.w - m_impl->lastCaretRectPx.w) > 1.0f ||
        keel::abs(caretRectPx.h - m_impl->lastCaretRectPx.h) > 1.0f
    );
    if (!stateChanged && !caretChanged) {
        return;
    }
    m_impl->textInputActive = active;
    m_impl->lastCaretRectPx = active ? caretRectPx : Rect{};

    pthread_mutex_lock(&g_bridge.mutex);
    JNIEnv* env = g_bridge.AttachThreadEnv();
    jobject actObj = g_bridge.activityObj;
    jmethodID mid = g_bridge.midShowSoftKeyboard;
    ANativeActivity* rawAct = g_bridge.activity;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (env != nullptr && actObj != nullptr && mid != nullptr) {
        env->CallVoidMethod(
            actObj,
            mid,
            active ? JNI_TRUE : JNI_FALSE,
            keel::round_i32(caretRectPx.x),
            keel::round_i32(caretRectPx.y),
            keel::max(1, keel::round_i32(caretRectPx.w)),
            keel::max(1, keel::round_i32(caretRectPx.h))
        );
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
    } else if (stateChanged && rawAct != nullptr) {
        if (active) {
            ANativeActivity_showSoftInput(rawAct, ANATIVEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT);
        } else {
            ANativeActivity_hideSoftInput(rawAct, ANATIVEACTIVITY_HIDE_SOFT_INPUT_NOT_ALWAYS);
        }
    }
}

void AndroidPlatformWindow::OpenUrl(keel::StringRef url) const noexcept {
    if (url.empty()) {
        return;
    }
    pthread_mutex_lock(&g_bridge.mutex);
    JNIEnv* env = g_bridge.AttachThreadEnv();
    jobject actObj = g_bridge.activityObj;
    jmethodID mid = g_bridge.midOpenExternalUrl;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (env != nullptr && actObj != nullptr && mid != nullptr) {
        const keel::String owned = keel::String::from(url);
        jstring jurl = env->NewStringUTF(owned.c_str());
        if (jurl != nullptr) {
            keel::discard(env->CallBooleanMethod(actObj, mid, jurl));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            }
            env->DeleteLocalRef(jurl);
        }
    }
}

void AndroidPlatformWindow::SetTitle(keel::StringRef /*title*/) noexcept {}

void AndroidPlatformWindow::RequestClose() noexcept {
    if (!m_impl) {
        return;
    }
    if (!m_impl->callbacks.onCloseRequested || m_impl->callbacks.onCloseRequested()) {
        m_impl->shouldClose = true;
        WakeUp();
    }
}

bool AndroidPlatformWindow::IsFocused() const noexcept {
    return m_impl && m_impl->focused && m_impl->resumed;
}

bool AndroidPlatformWindow::SupportsCustomTitleBar() const noexcept {
    return false;
}

bool AndroidPlatformWindow::SupportsFileDialogs() const noexcept {
    pthread_mutex_lock(&g_bridge.mutex);
    const bool ok = (g_bridge.midOpenDocumentDialog != nullptr && g_bridge.midCreateDocumentDialog != nullptr);
    pthread_mutex_unlock(&g_bridge.mutex);
    return ok;
}

FileDialogResult AndroidPlatformWindow::ShowFileDialog(const FileDialogOptions& /*opts*/) {
    // Android Storage Access Framework (SAF) intents are asynchronous; use ShowFileDialogAsync.
    return FileDialogResult{.accepted = false, .supported = false, .paths = {}};
}

void AndroidPlatformWindow::ShowFileDialogAsync(
    const FileDialogOptions& opts,
    keel::Function<void(FileDialogResult)> onDone
) {
    if (!m_impl || opts.kind == FileDialogKind::SelectFolder) {
        if (onDone) {
            onDone(FileDialogResult{.accepted = false, .supported = false, .paths = {}});
        }
        return;
    }

    pthread_mutex_lock(&g_bridge.mutex);
    JNIEnv* env = g_bridge.AttachThreadEnv();
    jobject actObj = g_bridge.activityObj;
    jmethodID midOpen = g_bridge.midOpenDocumentDialog;
    jmethodID midSave = g_bridge.midCreateDocumentDialog;
    const keel::i32 reqId = g_bridge.nextDialogRequestId++;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (env == nullptr || actObj == nullptr || (opts.kind == FileDialogKind::SaveFile ? midSave : midOpen) == nullptr) {
        if (onDone) {
            onDone(FileDialogResult{.accepted = false, .supported = false, .paths = {}});
        }
        return;
    }

    m_impl->pendingDialogCallbacks.push_back(PendingDialogCallback{
        .requestId = reqId,
        .onDone = keel::move(onDone)
    });

    jstring jmime = env->NewStringUTF("*/*");
    jboolean launched = JNI_FALSE;
    if (opts.kind == FileDialogKind::SaveFile) {
        const keel::String defName = keel::String::from(opts.defaultName.empty() ? keel::StringRef("document.txt") : opts.defaultName);
        jstring jname = env->NewStringUTF(defName.c_str());
        launched = env->CallBooleanMethod(actObj, midSave, reqId, jmime, jname);
        if (jname != nullptr) env->DeleteLocalRef(jname);
    } else {
        const jboolean allowMultiple = (opts.kind == FileDialogKind::OpenFiles) ? JNI_TRUE : JNI_FALSE;
        launched = env->CallBooleanMethod(actObj, midOpen, reqId, jmime, allowMultiple);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        launched = JNI_FALSE;
    }
    if (jmime != nullptr) {
        env->DeleteLocalRef(jmime);
    }

    if (launched != JNI_TRUE && !m_impl->pendingDialogCallbacks.empty()) {
        auto cb = keel::move(m_impl->pendingDialogCallbacks.back().onDone);
        m_impl->pendingDialogCallbacks.pop_back();
        if (cb) {
            cb(FileDialogResult{.accepted = false, .supported = false, .paths = {}});
        }
    }
}

MessageBoxChoice AndroidPlatformWindow::ShowMessageBox(const MessageBoxOptions& /*opts*/) {
    return MessageBoxChoice::Ok;
}

keel::Optional<ThemeMode> AndroidPlatformWindow::QuerySystemTheme() const noexcept {
    pthread_mutex_lock(&g_bridge.mutex);
    JNIEnv* env = g_bridge.AttachThreadEnv();
    jobject actObj = g_bridge.activityObj;
    jmethodID mid = g_bridge.midIsNightMode;
    keel::i32 uiMode = (g_bridge.config != nullptr) ? keel::as<keel::i32>(AConfiguration_getUiModeNight(g_bridge.config)) : 0;
    pthread_mutex_unlock(&g_bridge.mutex);

    if (env != nullptr && actObj != nullptr && mid != nullptr) {
        const jint res = env->CallIntMethod(actObj, mid);
        if (!env->ExceptionCheck()) {
            if (res == 1) return ThemeMode::Dark;
            if (res == 0) return ThemeMode::Light;
        } else {
            env->ExceptionClear();
        }
    }
    if (uiMode == ACONFIGURATION_UI_MODE_NIGHT_YES) return ThemeMode::Dark;
    if (uiMode == ACONFIGURATION_UI_MODE_NIGHT_NO)  return ThemeMode::Light;
    return keel::kNullOpt;
}

keel::StringRef AndroidPlatformWindow::GetPlatformName() const noexcept {
    return "Android";
}

#else // Non-Android builds

struct AndroidPlatformWindow::Impl {};

AndroidPlatformWindow::AndroidPlatformWindow() noexcept = default;
AndroidPlatformWindow::~AndroidPlatformWindow() = default;

bool AndroidPlatformWindow::IsRuntimeAvailable() noexcept { return false; }
bool AndroidPlatformWindow::Create(const PlatformWindowDesc&, Context&, WindowHostCallbacks) { return false; }
void AndroidPlatformWindow::Destroy() noexcept {}
bool AndroidPlatformWindow::PumpEvents(Context&, bool, keel::i32) { return false; }
void AndroidPlatformWindow::WakeUp() noexcept {}
bool AndroidPlatformWindow::MakeContextCurrent() noexcept { return false; }
void AndroidPlatformWindow::SwapBuffers() noexcept {}
GlProcAddressFn AndroidPlatformWindow::GetGlProcAddressFn() const noexcept { return nullptr; }
keel::i32 AndroidPlatformWindow::GetFramebufferWidth() const noexcept { return 0; }
keel::i32 AndroidPlatformWindow::GetFramebufferHeight() const noexcept { return 0; }
keel::f32 AndroidPlatformWindow::GetDpiScale() const noexcept { return 1.0f; }
keel::f32 AndroidPlatformWindow::GetDisplayPixelsPerMm() const noexcept { return 96.0f / 25.4f; }
bool AndroidPlatformWindow::IsMinimized() const noexcept { return false; }
bool AndroidPlatformWindow::ShouldRenderFrame() const noexcept { return false; }
bool AndroidPlatformWindow::IsVsyncEnabled() const noexcept { return true; }
void AndroidPlatformWindow::SetVsyncEnabled(bool) noexcept {}
void AndroidPlatformWindow::SetCursor(CursorType) noexcept {}
void AndroidPlatformWindow::SetTextInputActive(bool, Rect) noexcept {}
void AndroidPlatformWindow::OpenUrl(keel::StringRef) const noexcept {}
void AndroidPlatformWindow::SetTitle(keel::StringRef) noexcept {}
void AndroidPlatformWindow::RequestClose() noexcept {}
bool AndroidPlatformWindow::IsFocused() const noexcept { return false; }
bool AndroidPlatformWindow::SupportsCustomTitleBar() const noexcept { return false; }
bool AndroidPlatformWindow::SupportsFileDialogs() const noexcept { return false; }
FileDialogResult AndroidPlatformWindow::ShowFileDialog(const FileDialogOptions&) { return {}; }
void AndroidPlatformWindow::ShowFileDialogAsync(
    const FileDialogOptions&,
    keel::Function<void(FileDialogResult)> onDone
) {
    if (onDone) {
        onDone(FileDialogResult{.accepted = false, .supported = false, .paths = {}});
    }
}
MessageBoxChoice AndroidPlatformWindow::ShowMessageBox(const MessageBoxOptions&) { return MessageBoxChoice::Cancel; }
keel::Optional<ThemeMode> AndroidPlatformWindow::QuerySystemTheme() const noexcept { return keel::kNullOpt; }
keel::StringRef AndroidPlatformWindow::GetPlatformName() const noexcept { return "Android (disabled)"; }

#endif

} // namespace guikit::native
