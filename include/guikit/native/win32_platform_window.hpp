#pragma once

#include "guikit/backend/i_platform_window.hpp"
#include "keel/smart_ptr.h"

namespace guikit::native {

/// Native Windows Win32 + WGL OpenGL 3.3 Core `IPlatformWindow` implementation.
///
/// Zero external DLL dependencies (uses only stock system `user32`, `gdi32`, `opengl32`, `shell32`),
/// dynamically probes Per-Monitor DPI v2 and DWM dark titlebar APIs, supports smooth live-resize,
/// UTF-16 <-> UTF-8 text & system clipboard, and `MsgWaitForMultipleObjects` for 0% CPU idle sleep.
class Win32PlatformWindow final : public IPlatformWindow {
public:
    Win32PlatformWindow() noexcept;
    ~Win32PlatformWindow() override;

    Win32PlatformWindow(const Win32PlatformWindow&) = delete;
    Win32PlatformWindow& operator=(const Win32PlatformWindow&) = delete;

    /// Returns true on Windows runtimes where Win32 windowing and `opengl32.dll` are available.
    [[nodiscard]] static bool IsRuntimeAvailable() noexcept;

    bool Create(const PlatformWindowDesc& desc, Context& ui, WindowHostCallbacks callbacks) override;
    void Destroy() noexcept override;

    bool PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) override;
    void WakeUp() noexcept override;

    bool MakeContextCurrent() noexcept override;
    void SwapBuffers() noexcept override;
    void WaitForVBlank() noexcept override;
    [[nodiscard]] GlProcAddressFn GetGlProcAddressFn() const noexcept override;

    [[nodiscard]] keel::i32 GetFramebufferWidth() const noexcept override;
    [[nodiscard]] keel::i32 GetFramebufferHeight() const noexcept override;
    [[nodiscard]] keel::f32 GetDpiScale() const noexcept override;
    [[nodiscard]] keel::f32 GetDisplayPixelsPerMm() const noexcept override;
    [[nodiscard]] bool IsMinimized() const noexcept override;
    [[nodiscard]] bool IsLiveResizeFrame() const noexcept override;

    [[nodiscard]] bool IsVsyncEnabled() const noexcept override;
    void SetVsyncEnabled(bool enabled) noexcept override;

    void SetCursor(CursorType cursor) noexcept override;
    void SetTextInputActive(bool active, Rect caretRectPx) noexcept override;
    void OpenUrl(keel::StringRef url) const noexcept override;

    void SetTitle(keel::StringRef title) noexcept override;
    void SetWindowIcon(PixelRef pixels) noexcept override;
    void Minimize() noexcept override;
    void Maximize() noexcept override;
    void Restore() noexcept override;
    void Focus() noexcept override;
    void AllowForegroundTransfer() noexcept override;
    void RequestClose() noexcept override;
    [[nodiscard]] bool IsMaximized() const noexcept override;
    [[nodiscard]] bool IsFocused() const noexcept override;
    [[nodiscard]] bool SupportsCustomTitleBar() const noexcept override;
    [[nodiscard]] bool IsCustomTitleBar() const noexcept override;
    bool SetCustomTitleBar(bool enabled) noexcept override;
    void SetWindowCornerStyle(WindowCornerStyle style) noexcept override;
    void SetWindowBorderColor(keel::Optional<Color> color) noexcept override;
    void StartSystemMove() noexcept override;
    void StartSystemResize(WindowHitRegion edge) noexcept override;
    [[nodiscard]] bool SupportsMultiWindow() const noexcept override;
    [[nodiscard]] bool SupportsWindowClose() const noexcept override;
    [[nodiscard]] bool HasOuterResizeFrame() const noexcept override;
    [[nodiscard]] keel::f32 GetTopFrameOverlapDp() const noexcept override;

    [[nodiscard]] bool SupportsFileDialogs() const noexcept override;
    FileDialogResult ShowFileDialog(const FileDialogOptions& opts) override;
    MessageBoxChoice ShowMessageBox(const MessageBoxOptions& opts) override;
    [[nodiscard]] bool SupportsFileManagerReveal() const noexcept override;
    bool RevealInFileManager(keel::StringRef path, bool selectItem = true) const noexcept override;

    [[nodiscard]] keel::StringRef GetPlatformName() const noexcept override;

private:
    struct Impl;
    keel::UniquePtr<Impl> m_impl;
};

} // namespace guikit::native
