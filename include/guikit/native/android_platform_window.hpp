#pragma once

#include "guikit/backend/i_platform_window.hpp"
#include "keel/smart_ptr.h"

namespace guikit::native {

/// Native Android NDK (`ANativeActivity` + `ALooper` + `AInputQueue` + `EGL` + OpenGL ES 3.0) `IPlatformWindow`.
///
/// Zero SDL3 and zero ThorVG dependencies: binds directly to Android NDK system libraries
/// (`android`, `EGL`, `GLESv3`, `log`), sleeps at 0% CPU in `ALooper_pollOnce` when idle,
/// preserves the live `EGLContext` across screen rotations and backgrounding via
/// `EGL_KHR_surfaceless_context` / `1x1 Pbuffer`, routes multi-touch and physical/Bluetooth
/// keyboards, and bridges IME soft keyboard, clipboard, system Dark/Light theme, `WindowInsets`
/// safe areas, and Storage Access Framework file dialogs via optional `GuiKitActivity` JNI hooks.
class AndroidPlatformWindow final : public IPlatformWindow {
public:
    AndroidPlatformWindow() noexcept;
    ~AndroidPlatformWindow() override;

    AndroidPlatformWindow(const AndroidPlatformWindow&) = delete;
    AndroidPlatformWindow& operator=(const AndroidPlatformWindow&) = delete;

    /// Returns true on Android builds when an `ANativeActivity` runtime session is active.
    [[nodiscard]] static bool IsRuntimeAvailable() noexcept;

    bool Create(const PlatformWindowDesc& desc, Context& ui, WindowHostCallbacks callbacks) override;
    void Destroy() noexcept override;

    bool PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) override;
    void WakeUp() noexcept override;

    bool MakeContextCurrent() noexcept override;
    void SwapBuffers() noexcept override;
    [[nodiscard]] GlProcAddressFn GetGlProcAddressFn() const noexcept override;

    [[nodiscard]] keel::i32 GetFramebufferWidth() const noexcept override;
    [[nodiscard]] keel::i32 GetFramebufferHeight() const noexcept override;
    [[nodiscard]] keel::f32 GetDpiScale() const noexcept override;
    [[nodiscard]] keel::f32 GetDisplayPixelsPerMm() const noexcept override;
    [[nodiscard]] bool IsMinimized() const noexcept override;
    [[nodiscard]] bool ShouldRenderFrame() const noexcept override;

    [[nodiscard]] bool IsVsyncEnabled() const noexcept override;
    void SetVsyncEnabled(bool enabled) noexcept override;

    void SetCursor(CursorType cursor) noexcept override;
    void SetTextInputActive(bool active, Rect caretRectPx) noexcept override;
    void OpenUrl(keel::StringRef url) const noexcept override;

    void SetTitle(keel::StringRef title) noexcept override;
    void RequestClose() noexcept override;
    [[nodiscard]] bool IsFocused() const noexcept override;
    [[nodiscard]] bool SupportsCustomTitleBar() const noexcept override;

    [[nodiscard]] bool SupportsFileDialogs() const noexcept override;
    FileDialogResult ShowFileDialog(const FileDialogOptions& opts) override;
    void ShowFileDialogAsync(
        const FileDialogOptions& opts,
        keel::Function<void(FileDialogResult)> onDone
    ) override;
    MessageBoxChoice ShowMessageBox(const MessageBoxOptions& opts) override;

    [[nodiscard]] keel::Optional<ThemeMode> QuerySystemTheme() const noexcept override;
    [[nodiscard]] keel::StringRef GetPlatformName() const noexcept override;

private:
    struct Impl;
    keel::UniquePtr<Impl> m_impl;
};

} // namespace guikit::native
