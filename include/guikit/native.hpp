#pragma once

// ==============================================================================
// GuiKit Native Backend Module (X11 / Wayland / Win32 / Android / Emscripten + GLES3 / GL3 / WebGL2)
// Zero SDL3, Zero ThorVG — Built on guikit::core + optional guikit::text
// ==============================================================================

#include "guikit/core.hpp"
#include "guikit/native/android_platform_window.hpp"
#include "guikit/native/emscripten_platform_window.hpp"
#include "guikit/native/gl_es3_canvas.hpp"
#include "guikit/native/wayland_platform_window.hpp"
#include "guikit/native/win32_platform_window.hpp"
#include "guikit/native/x11_platform_window.hpp"

namespace guikit::native {

/// Native windowing platform backends supported by `guikit::native`.
enum class NativePlatform : keel::u8 {
    Auto = 0,
    Headless = 1,
    X11 = 2,
    Wayland = 3,
    Win32 = 4,
    Emscripten = 5,
    Android = 6
};

/// Native GPU/2D rendering backends supported by `guikit::native`.
enum class NativeRenderer : keel::u8 {
    Auto = 0,
    Null = 1,
    OpenGLES3 = 2
};

/// Returns true if the requested platform backend was compiled into `guikit::native`.
[[nodiscard]] bool IsPlatformCompiled(NativePlatform platform) noexcept;

/// Returns true if the requested renderer backend was compiled into `guikit::native`.
[[nodiscard]] bool IsRendererCompiled(NativeRenderer renderer) noexcept;

/// Returns a human-readable summary of the active native backend configuration.
[[nodiscard]] keel::StringRef GetBackendSummary() noexcept;

/// Creates an X11 + EGL `IPlatformWindow` instance (returns `nullptr` on non-X11 builds).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateX11PlatformWindow();

/// Creates a native Wayland + EGL `IPlatformWindow` instance (returns `nullptr` on non-Wayland builds).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateWaylandPlatformWindow();

/// Creates a Win32 + WGL OpenGL 3.3 Core `IPlatformWindow` instance (returns `nullptr` on non-Windows builds).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateWin32PlatformWindow();

/// Creates an Emscripten HTML5 Canvas + WebGL 2.0 `IPlatformWindow` instance (returns `nullptr` on non-WASM builds).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateEmscriptenPlatformWindow();

/// Creates an Android NDK `ANativeActivity` + EGL OpenGL ES 3.0 `IPlatformWindow` instance (returns `nullptr` on non-Android builds).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateAndroidPlatformWindow();

/// Creates a native `IPlatformWindow` matching `platform` (`Auto` probes runtime availability).
[[nodiscard]] keel::UniquePtr<IPlatformWindow> CreateNativePlatformWindow(
    NativePlatform platform = NativePlatform::Auto
);

/// Creates a `GlEs3Canvas` bound to the active GL/ES3 context resolved via `procLoader`.
[[nodiscard]] keel::UniquePtr<ICanvas> CreateGlEs3Canvas(
    GlProcAddressFn procLoader,
    bool loadDefaultFonts = true
);

/// Registers the native `IPlatformWindow` + `GlEs3Canvas` pairing as the default `guikit::MainWindow` platform.
void RegisterNativePlatform(
    NativePlatform platform = NativePlatform::Auto,
    NativeRenderer renderer = NativeRenderer::Auto
) noexcept;

#if !defined(GUIKIT_NATIVE_BUILDING_LIBRARY)
namespace detail {
struct NativeBackendAutoRegistrar {
    NativeBackendAutoRegistrar() noexcept {
        if (GetDefaultPlatform().createWindow == nullptr) {
            RegisterNativePlatform();
        }
    }
};
inline const NativeBackendAutoRegistrar g_nativeBackendAutoRegistrar{};
} // namespace detail
#endif

} // namespace guikit::native
