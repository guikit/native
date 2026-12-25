#include "guikit/native/win32_platform_window.hpp"
#include "scancode_keymap.hpp"
#include "keel/fs.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <imm.h>
#ifdef IsMinimized
#undef IsMinimized
#endif
#ifdef IsMaximized
#undef IsMaximized
#endif
#ifdef DrawText
#undef DrawText
#endif

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

#include "guikit/backend/vector_backend.hpp"
#include "guikit/context.hpp"
#include "guikit/core/assets.hpp"
#include "keel/array.h"
#include "keel/dynlib.h"
#include "keel/format.h"
#include "keel/math.h"
#include "keel/memory.h"
#include "keel/string.h"
#include "keel/time.h"
#include "keel/utf8.h"

namespace guikit::native {

namespace {

static constexpr wchar_t kWindowClassName[] = L"GuiKitNativeWin32WindowClass";
static constexpr wchar_t kDummyClassName[]  = L"GuiKitNativeWglDummyClass";
static constexpr UINT_PTR kLiveResizeTimerId = 1u;
static constexpr UINT kMsgLiveResizeRender   = WM_APP + 1u;

// WGL extension constants (avoiding dependency on external wglext.h)
static constexpr keel::i32 kWglDrawToWindowArb          = 0x2001;
static constexpr keel::i32 kWglSupportOpenGlArb         = 0x2010;
static constexpr keel::i32 kWglDoubleBufferArb          = 0x2011;
static constexpr keel::i32 kWglPixelTypeArb             = 0x2013;
static constexpr keel::i32 kWglColorBitsArb             = 0x2014;
static constexpr keel::i32 kWglAlphaBitsArb             = 0x201B;
static constexpr keel::i32 kWglStencilBitsArb           = 0x2023;
static constexpr keel::i32 kWglAccelerationArb          = 0x2003;
static constexpr keel::i32 kWglFullAccelerationArb      = 0x2027;
static constexpr keel::i32 kWglTypeRgbaArb              = 0x202B;
static constexpr keel::i32 kWglSwapMethodArb            = 0x2007;
static constexpr keel::i32 kWglSwapCopyArb              = 0x2029;
static constexpr keel::i32 kWglSampleBuffersArb         = 0x2041;
static constexpr keel::i32 kWglSamplesArb               = 0x2042;
static constexpr keel::i32 kWglContextMajorVersionArb   = 0x2091;
static constexpr keel::i32 kWglContextMinorVersionArb   = 0x2092;
static constexpr keel::i32 kWglContextProfileMaskArb    = 0x9126;
static constexpr keel::i32 kWglContextCoreProfileBitArb = 0x00000001;

using PfnWglChoosePixelFormatArb = BOOL(WINAPI*)(HDC, const int*, const FLOAT*, UINT, int*, UINT*); // keel-lint: ignore
using PfnWglCreateContextAttribsArb = HGLRC(WINAPI*)(HDC, HGLRC, const int*); // keel-lint: ignore
using PfnWglSwapIntervalExt = BOOL(WINAPI*)(int); // keel-lint: ignore
using PfnGlFinish = void(APIENTRY*)();

using PfnSetProcessDpiAwarenessContext = BOOL(WINAPI*)(HANDLE);
using PfnSetProcessDpiAwareness = HRESULT(WINAPI*)(keel::i32);
using PfnSetProcessDPIAware = BOOL(WINAPI*)();
using PfnGetDpiForWindow = UINT(WINAPI*)(HWND);
using PfnGetDpiForSystem = UINT(WINAPI*)();
using PfnAdjustWindowRectExForDpi = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
using PfnDwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
using PfnDwmGetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
struct Win32DwmMargins {
    keel::i32 cxLeftWidth;
    keel::i32 cxRightWidth;
    keel::i32 cyTopHeight;
    keel::i32 cyBottomHeight;
};
using PfnDwmExtendFrameIntoClientArea = HRESULT(WINAPI*)(HWND, const Win32DwmMargins*);
using PfnDwmFlush = HRESULT(WINAPI*)();
using PfnDwmGetCompositionTimingInfo = HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*);
using PfnDwmIsCompositionEnabled = HRESULT(WINAPI*)(BOOL*);
using PfnImmGetContext = HIMC(WINAPI*)(HWND);
using PfnImmReleaseContext = BOOL(WINAPI*)(HWND, HIMC);
using PfnImmGetCompositionStringW = LONG(WINAPI*)(HIMC, DWORD, LPVOID, DWORD);
using PfnImmSetCompositionWindow = BOOL(WINAPI*)(HIMC, LPCOMPOSITIONFORM);
using PfnImmSetCandidateWindow = BOOL(WINAPI*)(HIMC, LPCANDIDATEFORM);

HMODULE g_opengl32Module{nullptr};

template <typename Fn, typename RawProc>
[[nodiscard]] inline Fn CastWin32Proc(RawProc raw) noexcept {
    Fn out = nullptr;
    void* ptr = reinterpret_cast<void*>(raw);
    if (ptr) {
        keel::mem_copy(&out, &ptr, sizeof(out));
    }
    return out;
}

void* WglProcLoaderThunk(const char* name) noexcept {
    if (!name) return nullptr;
    PROC raw = ::wglGetProcAddress(name);
    const keel::usize addr = reinterpret_cast<keel::usize>(raw);
    if (addr == 0u || addr == 1u || addr == 2u || addr == 3u || addr == keel::Limits<keel::usize>::kMax) {
        if (!g_opengl32Module) {
            g_opengl32Module = ::GetModuleHandleW(L"opengl32.dll");
            if (!g_opengl32Module) {
                g_opengl32Module = ::LoadLibraryW(L"opengl32.dll");
            }
        }
        if (g_opengl32Module) {
            raw = ::GetProcAddress(g_opengl32Module, name);
        } else {
            raw = nullptr;
        }
    }
    return reinterpret_cast<void*>(raw);
}

[[nodiscard]] keel::Array<wchar_t> Utf8ToWideZ(keel::StringRef utf8) {
    keel::Array<wchar_t> out;
    if (utf8.empty()) {
        out.push_back(L'\0');
        return out;
    }
    const keel::i32 req = ::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), keel::as<keel::i32>(utf8.size()), nullptr, 0
    );
    if (req <= 0) {
        out.push_back(L'\0');
        return out;
    }
    out.resize(keel::as<keel::usize>(req) + 1u, L'\0');
    keel::discard(::MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), keel::as<keel::i32>(utf8.size()), out.data(), req
    ));
    out[keel::as<keel::usize>(req)] = L'\0';
    return out;
}

[[nodiscard]] keel::String WideToUtf8(const wchar_t* wide, keel::i32 wideLen = -1) {
    if (!wide || (wideLen == 0)) {
        return {};
    }
    const keel::i32 req = ::WideCharToMultiByte(
        CP_UTF8, 0, wide, wideLen, nullptr, 0, nullptr, nullptr
    );
    if (req <= 0) {
        return {};
    }
    keel::Array<char> buf(keel::as<keel::usize>(req), '\0');
    const keel::i32 written = ::WideCharToMultiByte(
        CP_UTF8, 0, wide, wideLen, buf.data(), req, nullptr, nullptr
    );
    if (written <= 0) {
        return {};
    }
    keel::usize outLen = keel::as<keel::usize>(written);
    if (wideLen < 0 && outLen > 0u && buf[outLen - 1u] == '\0') {
        --outLen;
    }
    return keel::String::from(keel::StringRef(buf.data(), outLen));
}

void EnableBestProcessDpiAwareness() noexcept {
    static bool s_done = false;
    if (s_done) return;
    s_done = true;

    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto setCtx = CastWin32Proc<PfnSetProcessDpiAwarenessContext>(
            ::GetProcAddress(user32, "SetProcessDpiAwarenessContext")
        );
        if (setCtx) {
            // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
            if (setCtx(reinterpret_cast<HANDLE>(keel::as<keel::isize>(-4)))) {
                return;
            }
        }
    }

    if (auto shcore = keel::DynLib::open("shcore.dll")) {
        auto setAware = shcore->symbol<PfnSetProcessDpiAwareness>("SetProcessDpiAwareness");
        if (setAware && setAware(2 /*PROCESS_PER_MONITOR_DPI_AWARE*/) == S_OK) {
            return;
        }
    }

    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto setLegacy = CastWin32Proc<PfnSetProcessDPIAware>(
            ::GetProcAddress(user32, "SetProcessDPIAware")
        );
        if (setLegacy) {
            keel::discard(setLegacy());
        }
    }
}

[[nodiscard]] UINT QueryWindowDpi(HWND hwnd) noexcept {
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        if (hwnd) {
            auto getDpiForWin = CastWin32Proc<PfnGetDpiForWindow>(
                ::GetProcAddress(user32, "GetDpiForWindow")
            );
            if (getDpiForWin) {
                const UINT dpi = getDpiForWin(hwnd);
                if (dpi >= 48u) return dpi;
            }
        } else {
            auto getDpiForSys = CastWin32Proc<PfnGetDpiForSystem>(
                ::GetProcAddress(user32, "GetDpiForSystem")
            );
            if (getDpiForSys) {
                const UINT dpi = getDpiForSys();
                if (dpi >= 48u) return dpi;
            }
        }
    }
    HDC dc = ::GetDC(hwnd);
    UINT dpi = 96u;
    if (dc) {
        const keel::i32 logX = ::GetDeviceCaps(dc, LOGPIXELSX);
        if (logX >= 48) {
            dpi = keel::as<UINT>(logX);
        }
        ::ReleaseDC(hwnd, dc);
    }
    return dpi;
}

[[nodiscard]] keel::i32 ScaleDpToPhys(keel::i32 dp, UINT dpi, bool highDpi) noexcept {
    const keel::i32 safeDp = keel::max(dp, 1);
    const keel::f32 rawScale = highDpi ? (keel::as<keel::f32>(dpi) / 96.0f) : 1.0f;
    const keel::f32 scale = (rawScale >= 0.5f) ? rawScale : 1.0f;
    return keel::max(1, keel::round_i32(keel::as<keel::f32>(safeDp) * scale));
}

void AdjustOuterRectForDpi(RECT& rc, DWORD style, DWORD exStyle, UINT dpi) noexcept {
    bool adjusted = false;
    if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
        auto adjDpi = CastWin32Proc<PfnAdjustWindowRectExForDpi>(
            ::GetProcAddress(user32, "AdjustWindowRectExForDpi")
        );
        if (adjDpi) {
            adjusted = (adjDpi(&rc, style, FALSE, exStyle, dpi) != FALSE);
        }
    }
    if (!adjusted) {
        keel::discard(::AdjustWindowRectEx(&rc, style, FALSE, exStyle));
    }
}

void ClientDpToOuterSize(
    keel::i32 dpW,
    keel::i32 dpH,
    UINT dpi,
    bool highDpi,
    bool customTitleBar,
    bool fullscreen,
    DWORD style,
    DWORD exStyle,
    keel::i32& outW,
    keel::i32& outH
) noexcept {
    const keel::i32 physW = ScaleDpToPhys(dpW, dpi, highDpi);
    const keel::i32 physH = ScaleDpToPhys(dpH, dpi, highDpi);
    if (fullscreen || (style & WS_POPUP) != 0u) {
        outW = physW;
        outH = physH;
        return;
    }
    RECT rc{0, 0, physW, physH};
    AdjustOuterRectForDpi(rc, style, exStyle, dpi);
    if (customTitleBar) {
        // Top non-client caption is removed (rgrc[0].top = origTop in WM_NCCALCSIZE);
        // preserve left, right, and bottom frame insets so ClientRect sits inside DWM's border.
        rc.top = 0;
    }
    outW = keel::max(1, keel::as<keel::i32>(rc.right - rc.left));
    outH = keel::max(1, keel::as<keel::i32>(rc.bottom - rc.top));
}

void ClampWindowRectToMonitorWorkArea(
    HWND hwnd,
    keel::i32 minOuterW,
    keel::i32 minOuterH,
    keel::i32& ioX,
    keel::i32& ioY,
    keel::i32& ioOuterW,
    keel::i32& ioOuterH
) noexcept {
    HMONITOR hmon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (!hmon) {
        return;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(hmon, &mi)) {
        return;
    }
    const keel::i32 workLeft = keel::as<keel::i32>(mi.rcWork.left);
    const keel::i32 workTop = keel::as<keel::i32>(mi.rcWork.top);
    const keel::i32 workRight = keel::as<keel::i32>(mi.rcWork.right);
    const keel::i32 workBottom = keel::as<keel::i32>(mi.rcWork.bottom);
    const keel::i32 workW = keel::max(1, workRight - workLeft);
    const keel::i32 workH = keel::max(1, workBottom - workTop);

    const keel::i32 effMinW = keel::min(keel::max(1, minOuterW), workW);
    const keel::i32 effMinH = keel::min(keel::max(1, minOuterH), workH);
    ioOuterW = keel::clamp(ioOuterW, effMinW, workW);
    ioOuterH = keel::clamp(ioOuterH, effMinH, workH);
    ioX = keel::clamp(ioX, workLeft, keel::max(workLeft, workRight - ioOuterW));
    ioY = keel::clamp(ioY, workTop, keel::max(workTop, workBottom - ioOuterH));
}

[[nodiscard]] keel::f32 QueryHdcPixelsPerMm(HDC hdc) noexcept {
    if (!hdc) return 0.0f;
    const keel::i32 horzPx = ::GetDeviceCaps(hdc, HORZRES);
    const keel::i32 horzMm = ::GetDeviceCaps(hdc, HORZSIZE);
    if (horzPx > 0 && horzMm > 0) {
        const keel::f32 ppm = keel::as<keel::f32>(horzPx) / keel::as<keel::f32>(horzMm);
        if (ppm >= 1.5f && ppm <= 25.0f) {
            return ppm;
        }
    }
    return 0.0f;
}

[[nodiscard]] keel::f32 QueryWindowPixelsPerMm(HWND hwnd, keel::f32 dpiScale) noexcept {
    if (hwnd) {
        HMONITOR hmon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (hmon) {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (::GetMonitorInfoW(hmon, &mi)) {
                HDC ic = ::CreateICW(L"DISPLAY", mi.szDevice, nullptr, nullptr);
                if (ic) {
                    const keel::f32 ppm = QueryHdcPixelsPerMm(ic);
                    ::DeleteDC(ic);
                    if (ppm > 0.0f) return ppm;
                }
            }
        }
    }
    HDC screenDc = ::GetDC(nullptr);
    if (screenDc) {
        const keel::f32 ppm = QueryHdcPixelsPerMm(screenDc);
        ::ReleaseDC(nullptr, screenDc);
        if (ppm > 0.0f) return ppm;
    }
    const keel::f32 safeScale = (dpiScale > 0.1f) ? dpiScale : 1.0f;
    return (96.0f * safeScale) / 25.4f;
}

void ApplyDwmDarkTitlebar(HWND hwnd) noexcept {
    if (!hwnd) return;
    if (auto dwm = keel::DynLib::open("dwmapi.dll")) {
        auto setAttr = dwm->symbol<PfnDwmSetWindowAttribute>("DwmSetWindowAttribute");
        if (setAttr) {
            const BOOL enableDark = TRUE;
            // DWMWA_USE_IMMERSIVE_DARK_MODE = 20 (Win10 20H1+/Win11), 19 (Win10 1903/1909)
            if (FAILED(setAttr(hwnd, 20u, &enableDark, sizeof(enableDark)))) {
                keel::discard(setAttr(hwnd, 19u, &enableDark, sizeof(enableDark)));
            }
        }
    }
}

[[nodiscard]] KeyModifiers QueryWin32Modifiers() noexcept {
    KeyModifiers mods{};
    mods.ctrl  = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
    mods.shift = (::GetKeyState(VK_SHIFT)   & 0x8000) != 0;
    mods.alt   = (::GetKeyState(VK_MENU)    & 0x8000) != 0;
    mods.super = ((::GetKeyState(VK_LWIN) | ::GetKeyState(VK_RWIN)) & 0x8000) != 0;
    return mods;
}

[[nodiscard]] Key MapWin32VirtualKey(WPARAM vk, LPARAM lParam = 0) noexcept {
    switch (vk) {
        case VK_INSERT:   return Key::Insert;
        case VK_BACK:     return Key::Backspace;
        case VK_DELETE:   return Key::Delete;
        case VK_RETURN:   return ((lParam & (1 << 24)) != 0) ? Key::NumpadEnter : Key::Enter;
        case VK_ESCAPE:   return Key::Escape;
        case VK_TAB:      return Key::Tab;
        case VK_SPACE:    return Key::Space;
        case VK_CAPITAL:  return Key::CapsLock;
        case VK_SNAPSHOT: return Key::PrintScreen;
        case VK_PAUSE:    return Key::Pause;

        case VK_LEFT:     return Key::Left;
        case VK_RIGHT:    return Key::Right;
        case VK_HOME:     return Key::Home;
        case VK_END:      return Key::End;
        case VK_UP:       return Key::Up;
        case VK_DOWN:     return Key::Down;
        case VK_PRIOR:    return Key::PageUp;
        case VK_NEXT:     return Key::PageDown;

        case VK_NUMPAD0:  return Key::Numpad0;
        case VK_NUMPAD1:  return Key::Numpad1;
        case VK_NUMPAD2:  return Key::Numpad2;
        case VK_NUMPAD3:  return Key::Numpad3;
        case VK_NUMPAD4:  return Key::Numpad4;
        case VK_NUMPAD5:  return Key::Numpad5;
        case VK_NUMPAD6:  return Key::Numpad6;
        case VK_NUMPAD7:  return Key::Numpad7;
        case VK_NUMPAD8:  return Key::Numpad8;
        case VK_NUMPAD9:  return Key::Numpad9;
        case VK_ADD:      return Key::NumpadAdd;
        case VK_SUBTRACT: return Key::NumpadSubtract;
        case VK_MULTIPLY: return Key::NumpadMultiply;
        case VK_DIVIDE:   return Key::NumpadDivide;
        case VK_DECIMAL:  return Key::NumpadDecimal;

        case VK_F1:  return Key::F1;
        case VK_F2:  return Key::F2;
        case VK_F3:  return Key::F3;
        case VK_F4:  return Key::F4;
        case VK_F5:  return Key::F5;
        case VK_F6:  return Key::F6;
        case VK_F7:  return Key::F7;
        case VK_F8:  return Key::F8;
        case VK_F9:  return Key::F9;
        case VK_F10: return Key::F10;
        case VK_F11: return Key::F11;
        case VK_F12: return Key::F12;
        default:     break;
    }

    // Physical Set 1 scancode takes precedence for letters, digits, and punctuation across all OS layouts
    if (lParam != 0 && (lParam & (1 << 24)) == 0) {
        const keel::u32 scan = (keel::as<keel::u32>(lParam) >> 16u) & 0xFFu;
        if (const Key phys = scancode_detail::MapPcSet1PrintableScanCode(scan); phys != Key::None) {
            return phys;
        }
    }

    switch (vk) {
        case 'A': return Key::A;
        case 'B': return Key::B;
        case 'C': return Key::C;
        case 'D': return Key::D;
        case 'E': return Key::E;
        case 'F': return Key::F;
        case 'G': return Key::G;
        case 'H': return Key::H;
        case 'I': return Key::I;
        case 'J': return Key::J;
        case 'K': return Key::K;
        case 'L': return Key::L;
        case 'M': return Key::M;
        case 'N': return Key::N;
        case 'O': return Key::O;
        case 'P': return Key::P;
        case 'Q': return Key::Q;
        case 'R': return Key::R;
        case 'S': return Key::S;
        case 'T': return Key::T;
        case 'U': return Key::U;
        case 'V': return Key::V;
        case 'W': return Key::W;
        case 'X': return Key::X;
        case 'Y': return Key::Y;
        case 'Z': return Key::Z;

        case '0': return Key::Digit0;
        case '1': return Key::Digit1;
        case '2': return Key::Digit2;
        case '3': return Key::Digit3;
        case '4': return Key::Digit4;
        case '5': return Key::Digit5;
        case '6': return Key::Digit6;
        case '7': return Key::Digit7;
        case '8': return Key::Digit8;
        case '9': return Key::Digit9;

        case VK_OEM_MINUS:  return Key::Minus;
        case VK_OEM_PLUS:   return Key::Equal;
        case VK_OEM_4:      return Key::LeftBracket;
        case VK_OEM_6:      return Key::RightBracket;
        case VK_OEM_5:      return Key::Backslash;
        case VK_OEM_1:      return Key::Semicolon;
        case VK_OEM_7:      return Key::Apostrophe;
        case VK_OEM_3:      return Key::Grave;
        case VK_OEM_COMMA:  return Key::Comma;
        case VK_OEM_PERIOD: return Key::Period;
        case VK_OEM_2:      return Key::Slash;
        default:            return Key::None;
    }
}

[[nodiscard]] LPCWSTR MapWin32CursorId(CursorType cursor) noexcept {
    switch (cursor) {
        case CursorType::Pointer:
        case CursorType::Grab:
        case CursorType::Grabbing:
        case CursorType::ZoomIn:
        case CursorType::ZoomOut:    return IDC_HAND;
        case CursorType::Text:       return IDC_IBEAM;
        case CursorType::Crosshair:  return IDC_CROSS;
        case CursorType::ResizeEW:
        case CursorType::ResizeCol:  return IDC_SIZEWE;
        case CursorType::ResizeNS:
        case CursorType::ResizeRow:  return IDC_SIZENS;
        case CursorType::ResizeNWSE: return IDC_SIZENWSE;
        case CursorType::ResizeNESW: return IDC_SIZENESW;
        case CursorType::Move:       return IDC_SIZEALL;
        case CursorType::Wait:       return IDC_WAIT;
        case CursorType::Progress:   return IDC_APPSTARTING;
        case CursorType::NotAllowed: return IDC_NO;
        case CursorType::Hidden:     return nullptr;
        case CursorType::Default:
        case CursorType::Count:
        default:                     return IDC_ARROW;
    }
}

[[nodiscard]] bool SnapshotClipboardFormatBytes(UINT fmt, keel::Array<keel::u8>& out) {
    out.clear();
    if (fmt == 0u || !::IsClipboardFormatAvailable(fmt)) {
        return false;
    }
    HANDLE hData = ::GetClipboardData(fmt);
    if (!hData) {
        return false;
    }
    const SIZE_T sz = ::GlobalSize(hData);
    if (sz == 0u) {
        return false;
    }
    const void* src = ::GlobalLock(hData);
    if (!src) {
        return false;
    }
    out.resize(keel::as<keel::usize>(sz));
    keel::mem_copy(out.data(), src, keel::as<keel::usize>(sz));
    ::GlobalUnlock(hData);
    return true;
}

void RestoreClipboardFormatBytes(UINT fmt, const keel::Array<keel::u8>& bytes) {
    if (fmt == 0u || bytes.empty()) {
        return;
    }
    HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, bytes.size());
    if (!hMem) {
        return;
    }
    void* dst = ::GlobalLock(hMem);
    if (!dst) {
        ::GlobalFree(hMem);
        return;
    }
    keel::mem_copy(dst, bytes.data(), bytes.size());
    ::GlobalUnlock(hMem);
    if (!::SetClipboardData(fmt, hMem)) {
        ::GlobalFree(hMem);
    }
}

[[nodiscard]] UINT PreferredDropEffectFormat() noexcept {
    static UINT s_fmt = ::RegisterClipboardFormatW(L"Preferred DropEffect");
    return s_fmt;
}

[[nodiscard]] keel::String ReadWin32Clipboard(HWND hwnd) {
    if (!::OpenClipboard(hwnd)) {
        return {};
    }
    keel::String result;
    HANDLE hData = ::GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const auto* wide = static_cast<const wchar_t*>(::GlobalLock(hData));
        if (wide) {
            result = WideToUtf8(wide, -1);
            ::GlobalUnlock(hData);
        }
    }
    ::CloseClipboard();
    return result;
}

void WriteWin32Clipboard(HWND hwnd, keel::StringRef utf8) {
    if (!::OpenClipboard(hwnd)) {
        return;
    }
    const UINT dropEffFmt = PreferredDropEffectFormat();
    keel::Array<keel::u8> savedDrop{};
    keel::Array<keel::u8> savedEffect{};
    keel::discard(SnapshotClipboardFormatBytes(CF_HDROP, savedDrop));
    keel::discard(SnapshotClipboardFormatBytes(dropEffFmt, savedEffect));

    ::EmptyClipboard();
    const keel::Array<wchar_t> wide = Utf8ToWideZ(utf8);
    const keel::usize byteCount = wide.size() * sizeof(wchar_t);
    HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, byteCount);
    if (hMem) {
        void* dst = ::GlobalLock(hMem);
        if (dst) {
            keel::mem_copy(dst, wide.data(), byteCount);
            ::GlobalUnlock(hMem);
            if (!::SetClipboardData(CF_UNICODETEXT, hMem)) {
                ::GlobalFree(hMem);
            }
        } else {
            ::GlobalFree(hMem);
        }
    }
    RestoreClipboardFormatBytes(CF_HDROP, savedDrop);
    RestoreClipboardFormatBytes(dropEffFmt, savedEffect);
    ::CloseClipboard();
}

[[nodiscard]] FileClipboardData ReadWin32ClipboardFiles(HWND hwnd, bool& outLockFailed) {
    FileClipboardData out{};
    outLockFailed = false;
    if (!::IsClipboardFormatAvailable(CF_HDROP)) {
        return out;
    }
    if (!::OpenClipboard(hwnd)) {
        outLockFailed = true;
        return out;
    }
    if (::IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE hDrop = ::GetClipboardData(CF_HDROP);
        if (hDrop) {
            const SIZE_T totalBytes = ::GlobalSize(hDrop);
            const auto* raw = static_cast<const keel::u8*>(::GlobalLock(hDrop));
            if (raw && totalBytes >= sizeof(DROPFILES)) {
                DROPFILES df{};
                keel::mem_copy(&df, raw, sizeof(DROPFILES));
                if (df.pFiles >= sizeof(DROPFILES) && df.pFiles < totalBytes) {
                    const keel::usize availBytes = keel::as<keel::usize>(totalBytes - df.pFiles);
                    if (df.fWide != FALSE) {
                        const auto* wcur = reinterpret_cast<const wchar_t*>(raw + df.pFiles);
                        const keel::usize maxWchars = availBytes / sizeof(wchar_t);
                        keel::usize pos = 0u;
                        while (pos < maxWchars && wcur[pos] != L'\0') {
                            keel::usize len = 0u;
                            while ((pos + len) < maxWchars && wcur[pos + len] != L'\0') {
                                ++len;
                            }
                            if (len > 0u) {
                                keel::String utf8 = WideToUtf8(wcur + pos, keel::as<keel::i32>(len));
                                if (!utf8.empty()) {
                                    out.paths.push_back(keel::path_normalize(utf8.as_ref()));
                                }
                            }
                            pos += len + 1u;
                        }
                    } else {
                        const auto* ccur = reinterpret_cast<const char*>(raw + df.pFiles);
                        keel::usize pos = 0u;
                        while (pos < availBytes && ccur[pos] != '\0') {
                            keel::usize len = 0u;
                            while ((pos + len) < availBytes && ccur[pos + len] != '\0') {
                                ++len;
                            }
                            if (len > 0u) {
                                out.paths.push_back(keel::path_normalize(keel::StringRef(ccur + pos, len)));
                            }
                            pos += len + 1u;
                        }
                    }
                }
            }
            if (raw) {
                ::GlobalUnlock(hDrop);
            }
        }
    }
    if (!out.paths.empty()) {
        out.op = FileClipboardOp::Copy;
        const UINT dropEffFmt = PreferredDropEffectFormat();
        if (dropEffFmt != 0u && ::IsClipboardFormatAvailable(dropEffFmt)) {
            HANDLE hEff = ::GetClipboardData(dropEffFmt);
            if (hEff && ::GlobalSize(hEff) >= sizeof(DWORD)) {
                const auto* effPtr = static_cast<const DWORD*>(::GlobalLock(hEff));
                if (effPtr) {
                    if ((*effPtr & DROPEFFECT_MOVE) != 0u) {
                        out.op = FileClipboardOp::Cut;
                    }
                    ::GlobalUnlock(hEff);
                }
            }
        }
    }
    ::CloseClipboard();
    return out;
}

void WriteWin32ClipboardFiles(HWND hwnd, const FileClipboardData& data) {
    if (!::OpenClipboard(hwnd)) {
        return;
    }
    keel::Array<keel::u8> savedText{};
    keel::discard(SnapshotClipboardFormatBytes(CF_UNICODETEXT, savedText));

    ::EmptyClipboard();
    RestoreClipboardFormatBytes(CF_UNICODETEXT, savedText);

    if (data.HasFiles()) {
        keel::Array<wchar_t> wideList;
        for (keel::usize i = 0u; i < data.paths.size(); ++i) {
            if (data.paths[i].empty()) {
                continue;
            }
            keel::String native = keel::path_normalize(data.paths[i].as_ref());
            for (keel::usize c = 0u; c < native.size(); ++c) {
                if (native[c] == '/') {
                    native[c] = '\\';
                }
            }
            const keel::Array<wchar_t> wz = Utf8ToWideZ(native.as_ref());
            for (keel::usize w = 0u; w < wz.size(); ++w) {
                wideList.push_back(wz[w]);
            }
        }
        if (!wideList.empty()) {
            wideList.push_back(L'\0'); // Double-null terminator
            const keel::usize dropBytes = sizeof(DROPFILES) + wideList.size() * sizeof(wchar_t);
            HGLOBAL hDrop = ::GlobalAlloc(GMEM_MOVEABLE, dropBytes);
            if (hDrop) {
                auto* dst = static_cast<keel::u8*>(::GlobalLock(hDrop));
                if (dst) {
                    DROPFILES df{};
                    df.pFiles = keel::as<DWORD>(sizeof(DROPFILES));
                    df.fWide = TRUE;
                    keel::mem_copy(dst, &df, sizeof(DROPFILES));
                    keel::mem_copy(dst + sizeof(DROPFILES), wideList.data(), wideList.size() * sizeof(wchar_t));
                    ::GlobalUnlock(hDrop);
                    if (!::SetClipboardData(CF_HDROP, hDrop)) {
                        ::GlobalFree(hDrop);
                    }
                } else {
                    ::GlobalFree(hDrop);
                }
            }
            const UINT dropEffFmt = PreferredDropEffectFormat();
            if (dropEffFmt != 0u) {
                HGLOBAL hEff = ::GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
                if (hEff) {
                    auto* effDst = static_cast<DWORD*>(::GlobalLock(hEff));
                    if (effDst) {
                        *effDst = (data.op == FileClipboardOp::Cut) ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
                        ::GlobalUnlock(hEff);
                        if (!::SetClipboardData(dropEffFmt, hEff)) {
                            ::GlobalFree(hEff);
                        }
                    } else {
                        ::GlobalFree(hEff);
                    }
                }
            }
        }
    }
    ::CloseClipboard();
}

[[nodiscard]] HICON CreateDownsampledWin32Icon(
    const keel::u32* srcRgba,
    keel::u32 srcW,
    keel::u32 srcH,
    keel::usize srcStride,
    keel::u32 dstDim
) noexcept {
    if (!srcRgba || srcW == 0u || srcH == 0u || srcStride < srcW || dstDim == 0u) {
        return nullptr;
    }

    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = keel::as<LONG>(dstDim);
    bi.bV5Height = -keel::as<LONG>(dstDim); // top-down DIB
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000u;
    bi.bV5GreenMask = 0x0000FF00u;
    bi.bV5BlueMask = 0x000000FFu;
    bi.bV5AlphaMask = 0xFF000000u;

    void* bits = nullptr;
    HDC screenDc = ::GetDC(nullptr);
    HBITMAP colorBmp = ::CreateDIBSection(
        screenDc,
        reinterpret_cast<const BITMAPINFO*>(&bi),
        DIB_RGB_COLORS,
        &bits,
        nullptr,
        0u
    );
    ::ReleaseDC(nullptr, screenDc);
    if (!colorBmp || !bits) {
        if (colorBmp) ::DeleteObject(colorBmp);
        return nullptr;
    }

    auto* dst = static_cast<keel::u32*>(bits);
    for (keel::u32 y = 0u; y < dstDim; ++y) {
        const keel::u32 sy0 = (y * srcH) / dstDim;
        const keel::u32 sy1 = keel::max(sy0 + 1u, ((y + 1u) * srcH) / dstDim);
        for (keel::u32 x = 0u; x < dstDim; ++x) {
            const keel::u32 sx0 = (x * srcW) / dstDim;
            const keel::u32 sx1 = keel::max(sx0 + 1u, ((x + 1u) * srcW) / dstDim);
            keel::u64 sumR = 0u, sumG = 0u, sumB = 0u, sumA = 0u, cnt = 0u;
            for (keel::u32 sy = sy0; sy < sy1 && sy < srcH; ++sy) {
                const keel::u32* row = srcRgba + keel::as<keel::usize>(sy) * srcStride;
                for (keel::u32 sx = sx0; sx < sx1 && sx < srcW; ++sx) {
                    const keel::u32 p = row[sx];
                    sumR += (p & 0xFFu);
                    sumG += ((p >> 8) & 0xFFu);
                    sumB += ((p >> 16) & 0xFFu);
                    sumA += ((p >> 24) & 0xFFu);
                    ++cnt;
                }
            }
            if (cnt == 0u) cnt = 1u;
            const keel::u32 r = keel::as<keel::u32>(sumR / cnt);
            const keel::u32 g = keel::as<keel::u32>(sumG / cnt);
            const keel::u32 b = keel::as<keel::u32>(sumB / cnt);
            const keel::u32 a = keel::as<keel::u32>(sumA / cnt);
            // Win32 BGRA32 (0xAARRGGBB in little-endian uint32)
            dst[keel::as<keel::usize>(y) * dstDim + x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }

    HBITMAP maskBmp = ::CreateBitmap(keel::as<keel::i32>(dstDim), keel::as<keel::i32>(dstDim), 1u, 1u, nullptr);
    HICON icon = nullptr;
    if (maskBmp) {
        ICONINFO ii{};
        ii.fIcon = TRUE;
        ii.hbmMask = maskBmp;
        ii.hbmColor = colorBmp;
        icon = ::CreateIconIndirect(&ii);
        ::DeleteObject(maskBmp);
    }
    ::DeleteObject(colorBmp);
    return icon;
}

} // namespace

struct Win32PlatformWindow::Impl {
    HINSTANCE hInstance{nullptr};
    HWND hwnd{nullptr};
    HDC hdc{nullptr};
    HGLRC hglrc{nullptr};
    HANDLE wakeEvent{nullptr};
    HICON iconBig{nullptr};
    HICON iconSmall{nullptr};

    PfnWglChoosePixelFormatArb wglChoosePixelFormatArb{nullptr};
    PfnWglCreateContextAttribsArb wglCreateContextAttribsArb{nullptr};
    PfnWglSwapIntervalExt wglSwapIntervalExt{nullptr};
    PfnGlFinish glFinishFn{nullptr};

    bool dwmProbed{false};
    keel::Optional<keel::DynLib> dwmLib;
    PfnDwmFlush dwmFlush{nullptr};
    PfnDwmGetCompositionTimingInfo dwmGetCompositionTimingInfo{nullptr};
    PfnDwmIsCompositionEnabled dwmIsCompositionEnabled{nullptr};
    PfnDwmExtendFrameIntoClientArea dwmExtendFrameIntoClientArea{nullptr};
    PfnDwmSetWindowAttribute dwmSetWindowAttribute{nullptr};
    PfnDwmGetWindowAttribute dwmGetWindowAttribute{nullptr};
    keel::u32 visibleFrameBorderPx{0u};
    bool dwmBorderSuppressed{false};

    bool immProbed{false};
    keel::Optional<keel::DynLib> imm32Lib;
    PfnImmGetContext immGetContext{nullptr};
    PfnImmReleaseContext immReleaseContext{nullptr};
    PfnImmGetCompositionStringW immGetCompositionStringW{nullptr};
    PfnImmSetCompositionWindow immSetCompositionWindow{nullptr};
    PfnImmSetCandidateWindow immSetCandidateWindow{nullptr};
    Rect lastImeCaretPx{};
    bool imeActive{false};

    Context* ui{nullptr};
    WindowHostCallbacks callbacks{};

    keel::i32 width{1380};
    keel::i32 height{800};
    keel::i32 minWidth{320};
    keel::i32 minHeight{240};
    keel::f32 dpiScale{1.0f};
    keel::f32 pixelsPerMm{96.0f / 25.4f};
    bool highDpi{true};
    bool vsync{true};
    bool resizable{true};
    bool customTitleBar{false};
    bool trackingClientLeave{false};
    bool trackingNcLeave{false};
    bool fullscreen{false};
    bool maximized{false};
    bool focused{true};
    bool dwmPacingActive{false};
    bool minimized{false};
    bool inSizeMove{false};
    bool liveResizeFrame{false};
    bool liveResizeDirty{false};
    bool liveResizeRenderPosted{false};
    bool liveResizePacingValid{false};
    bool liveResizeTimerActive{false};
    bool liveResizeDwmSync{false};
    keel::u64 lastLiveResizeQpcVBlank{0u};
    keel::u64 lastLiveResizeStartNs{0u};
    keel::u64 lastLiveResizeEndNs{0u};
    keel::u64 liveResizePeriodNs{16666667u};
    bool closeRequested{false};
    bool alive{false};
    keel::u8 capturedButtons{0u};
    keel::u16 pendingHighSurrogate{0u};

    CursorType activeCursor{CursorType::Default};
    HCURSOR cursors[kCursorTypeCount]{};

    DWORD cachedClipFilesSeq{0u};
    bool cachedClipFilesValid{false};
    FileClipboardData cachedClipFiles{};

    [[nodiscard]] FileClipboardData ReadClipboardFilesCached() {
        if (!::IsClipboardFormatAvailable(CF_HDROP)) {
            cachedClipFiles.Clear();
            cachedClipFilesSeq = ::GetClipboardSequenceNumber();
            cachedClipFilesValid = (cachedClipFilesSeq != 0u);
            return {};
        }
        const DWORD seq = ::GetClipboardSequenceNumber();
        if (cachedClipFilesValid && seq != 0u && seq == cachedClipFilesSeq) {
            return cachedClipFiles.Clone();
        }
        bool lockFailed = false;
        FileClipboardData fresh = ReadWin32ClipboardFiles(hwnd, lockFailed);
        if (lockFailed) {
            return cachedClipFilesValid ? cachedClipFiles.Clone() : FileClipboardData{};
        }
        cachedClipFiles = fresh.Clone();
        cachedClipFilesSeq = ::GetClipboardSequenceNumber();
        cachedClipFilesValid = (cachedClipFilesSeq != 0u);
        return fresh;
    }

    void WriteClipboardFilesCached(const FileClipboardData& files) {
        WriteWin32ClipboardFiles(hwnd, files);
        cachedClipFiles = files.Clone();
        cachedClipFilesSeq = ::GetClipboardSequenceNumber();
        cachedClipFilesValid = (cachedClipFilesSeq != 0u);
    }

    void ApplyIconPixels(PixelRef pixels) noexcept {
        if (!hwnd || pixels.Empty()) {
            return;
        }
        const keel::u32 srcW = pixels.Width();
        const keel::u32 srcH = pixels.Height();
        const keel::usize srcStride = pixels.RowStride();
        if (srcW == 0u || srcH == 0u || srcStride < srcW) {
            return;
        }
        HICON newBig = CreateDownsampledWin32Icon(pixels.Data(), srcW, srcH, srcStride, 64u);
        HICON newSmall = CreateDownsampledWin32Icon(pixels.Data(), srcW, srcH, srcStride, 32u);
        if (newBig) {
            ::SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(newBig));
            if (iconBig) keel::discard(::DestroyIcon(iconBig));
            iconBig = newBig;
        }
        if (newSmall) {
            ::SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(newSmall));
            if (iconSmall) keel::discard(::DestroyIcon(iconSmall));
            iconSmall = newSmall;
        }
    }

    void DestroyAll() noexcept {
        alive = false;
        if (hwnd && liveResizeTimerActive) {
            ::KillTimer(hwnd, kLiveResizeTimerId);
        }
        if (hglrc) {
            keel::discard(::wglMakeCurrent(nullptr, nullptr));
            keel::discard(::wglDeleteContext(hglrc));
            hglrc = nullptr;
        }
        if (hdc && hwnd) {
            keel::discard(::ReleaseDC(hwnd, hdc));
            hdc = nullptr;
        }
        if (hwnd) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            keel::discard(::DestroyWindow(hwnd));
            hwnd = nullptr;
        }
        if (wakeEvent) {
            keel::discard(::CloseHandle(wakeEvent));
            wakeEvent = nullptr;
        }
        if (iconBig) {
            keel::discard(::DestroyIcon(iconBig));
            iconBig = nullptr;
        }
        if (iconSmall) {
            keel::discard(::DestroyIcon(iconSmall));
            iconSmall = nullptr;
        }
        ui = nullptr;
        callbacks = {};
        capturedButtons = 0u;
        pendingHighSurrogate = 0u;
        trackingClientLeave = false;
        trackingNcLeave = false;
        inSizeMove = false;
        liveResizeFrame = false;
        liveResizeDirty = false;
        liveResizeRenderPosted = false;
        liveResizePacingValid = false;
        cachedClipFilesValid = false;
        cachedClipFilesSeq = 0u;
        cachedClipFiles.Clear();
        liveResizeTimerActive = false;
        liveResizeDwmSync = false;
        lastLiveResizeQpcVBlank = 0u;
        lastLiveResizeStartNs = 0u;
        lastLiveResizeEndNs = 0u;
        dwmPacingActive = false;
        fullscreen = false;
        imeActive = false;
        lastImeCaretPx = {};
    }

    void EnsureDwmLoaded() noexcept {
        if (dwmProbed) {
            return;
        }
        dwmProbed = true;
        if (auto lib = keel::DynLib::open("dwmapi.dll"); lib.is_ok()) {
            dwmLib = keel::move(lib.value());
            dwmFlush = dwmLib->symbol<PfnDwmFlush>("DwmFlush");
            dwmGetCompositionTimingInfo = dwmLib->symbol<PfnDwmGetCompositionTimingInfo>("DwmGetCompositionTimingInfo");
            dwmIsCompositionEnabled = dwmLib->symbol<PfnDwmIsCompositionEnabled>("DwmIsCompositionEnabled");
            dwmExtendFrameIntoClientArea = dwmLib->symbol<PfnDwmExtendFrameIntoClientArea>("DwmExtendFrameIntoClientArea");
            dwmSetWindowAttribute = dwmLib->symbol<PfnDwmSetWindowAttribute>("DwmSetWindowAttribute");
            dwmGetWindowAttribute = dwmLib->symbol<PfnDwmGetWindowAttribute>("DwmGetWindowAttribute");
        }
    }

    void RefreshVisibleFrameBorderPx() noexcept {
        visibleFrameBorderPx = 0u;
        if (!hwnd) return;
        EnsureDwmLoaded();
        if (!dwmGetWindowAttribute) return;
        // DWMWA_VISIBLE_FRAME_BORDER_THICKNESS = 37 (Windows 11+)
        UINT bt = 0u;
        if (SUCCEEDED(dwmGetWindowAttribute(hwnd, 37u, &bt, sizeof(bt)))) {
            visibleFrameBorderPx = keel::as<keel::u32>(bt);
        }
    }

    [[nodiscard]] bool IsDwmCompositionActive() noexcept {
        EnsureDwmLoaded();
        if (!dwmFlush) {
            return false;
        }
        BOOL compEnabled = TRUE;
        return !dwmIsCompositionEnabled ||
               (SUCCEEDED(dwmIsCompositionEnabled(&compEnabled)) && compEnabled == TRUE);
    }

    [[nodiscard]] bool QueryDwmVBlank(
        keel::u64& outQpcVBlank,
        keel::u64* outPeriodNs = nullptr
    ) noexcept {
        EnsureDwmLoaded();
        if (!dwmGetCompositionTimingInfo) {
            return false;
        }
        DWM_TIMING_INFO ti{};
        ti.cbSize = sizeof(ti);
        // Windows 8.1+ requires hwnd == nullptr for DwmGetCompositionTimingInfo().
        // Use qpcVBlank (hardware VBlank timestamp) rather than cRefresh, which can advance
        // per query/composition on Windows 11 rather than strictly once per VBlank.
        if (FAILED(dwmGetCompositionTimingInfo(nullptr, &ti)) || ti.qpcVBlank == 0u) {
            return false;
        }
        outQpcVBlank = keel::as<keel::u64>(ti.qpcVBlank);
        if (outPeriodNs != nullptr) {
            if (ti.qpcRefreshPeriod > 0u) {
                LARGE_INTEGER freq{};
                if (::QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
                    const keel::f64 periodNs =
                        (keel::as<keel::f64>(ti.qpcRefreshPeriod) * 1e9) / keel::as<keel::f64>(freq.QuadPart);
                    *outPeriodNs = keel::as<keel::u64>(keel::clamp(periodNs, 2000000.0, 50000000.0));
                }
            } else if (ti.rateRefresh.uiNumerator > 0u && ti.rateRefresh.uiDenominator > 0u) {
                const keel::f64 hz =
                    keel::as<keel::f64>(ti.rateRefresh.uiNumerator) /
                    keel::as<keel::f64>(ti.rateRefresh.uiDenominator);
                if (hz >= 20.0 && hz <= 500.0) {
                    *outPeriodNs = keel::as<keel::u64>(1e9 / hz);
                }
            }
        }
        return true;
    }

    void UpdateLiveResizePacing(HWND hWnd, bool startTimer) noexcept {
        liveResizePeriodNs = 16666667u;
        keel::u64 dummyVBlank = 0u;
        keel::discard(QueryDwmVBlank(dummyVBlank, &liveResizePeriodNs));
        if (startTimer && hWnd && ui && ui->IsLiveResizeEnabled()) {
            // Half-VBlank fallback timer flushes deferred resize frames & active animations
            // right on the next DWM VBlank while doing zero work when idle/moving.
            const UINT timerMs = keel::as<UINT>(keel::clamp<keel::u64>(liveResizePeriodNs / 2000000u, 4u, 16u));
            if (::SetTimer(hWnd, kLiveResizeTimerId, timerMs, nullptr) != 0u) {
                liveResizeTimerActive = true;
            }
        }
    }

    [[nodiscard]] bool CanRenderLiveResizeFrame() noexcept {
        if (!liveResizePacingValid) {
            return true;
        }
        const keel::u64 nowNs = keel::monotonic_ns();
        const keel::u64 elapsedStartNs = (nowNs >= lastLiveResizeStartNs) ? (nowNs - lastLiveResizeStartNs) : 0u;
        const keel::u64 elapsedEndNs = (nowNs >= lastLiveResizeEndNs) ? (nowNs - lastLiveResizeEndNs) : 0u;

        if (vsync) {
            keel::u64 curVBlank = 0u;
            if (QueryDwmVBlank(curVBlank)) {
                if (curVBlank != lastLiveResizeQpcVBlank) {
                    // Hardware qpcVBlank advanced to a new VBlank; only require a brief post-present
                    // breather so heavy frames still yield to Win32's modal input loop.
                    const keel::u64 breatherNs = keel::min<keel::u64>(2000000u, liveResizePeriodNs / 4u);
                    return elapsedEndNs >= breatherNs;
                }
                // Escape hatch if DWM qpcVBlank stalls (e.g. VRR/Adaptive Sync or RDP session).
                return (elapsedStartNs >= (liveResizePeriodNs * 2u)) &&
                       (elapsedEndNs >= (liveResizePeriodNs / 4u));
            }
            // Non-DWM fallback: respect refresh cadence and leave a brief post-present breather
            // so heavy frames still yield back to Win32's modal resize loop.
            return (elapsedStartNs >= ((liveResizePeriodNs * 85u) / 100u)) &&
                   (elapsedEndNs >= (liveResizePeriodNs / 4u));
        }

        // Non-DWM VSync-off fallback: enforce a small pacing floor and post-present breather
        // so high-polling-rate mice never saturate WGL backbuffer reallocations.
        const keel::u64 minUnpacedNs = keel::min<keel::u64>(liveResizePeriodNs, 4000000u);
        return (elapsedStartNs >= minUnpacedNs) && (elapsedEndNs >= 2000000u);
    }

    void TryRenderLiveResizeFrame(bool requireDirty) noexcept {
        if (!inSizeMove || liveResizeFrame || minimized || !callbacks.onLiveResizeRender) {
            return;
        }
        if (!ui || !ui->IsLiveResizeEnabled()) {
            return;
        }
        const bool needsRender = liveResizeDirty || (!requireDirty && ui->NeedsRepaint());
        if (!needsRender || !CanRenderLiveResizeFrame()) {
            return;
        }

        keel::u64 preVBlank = 0u;
        keel::discard(QueryDwmVBlank(preVBlank));

        const keel::u64 frameStartNs = keel::monotonic_ns();
        liveResizeDirty = false;
        liveResizeFrame = true;
        callbacks.onLiveResizeRender();
        liveResizeFrame = false;

        // Synchronize with DWM composition before returning to Win32's modal sizing loop so the
        // next SetWindowPos() never collides with an in-flight WGL/DXGI SwapBuffers() present
        // (which triggers ~500ms WM_NCCALCSIZE -> WM_NCPAINT DWM timeouts on Win11 Intel ICD).
        bool dwmSyncedVBlank = false;
        if (liveResizeDwmSync && dwmFlush) {
            const keel::u64 dwmStartNs = keel::monotonic_ns();
            if (SUCCEEDED(dwmFlush())) {
                const keel::u64 dwmWaitNs = keel::monotonic_ns() - dwmStartNs;
                keel::u64 postVBlank = 0u;
                const bool havePostVb = QueryDwmVBlank(postVBlank);
                // When DwmFlush() genuinely waited for the next VBlank, the next resize frame can
                // run immediately at the start of the new VBlank (full display Hz, no 30 FPS halving).
                dwmSyncedVBlank = (dwmWaitNs >= 500000u) || (havePostVb && postVBlank != preVBlank);
            } else {
                liveResizeDwmSync = false;
                if (dwmPacingActive) {
                    dwmPacingActive = false;
                    if (vsync && wglSwapIntervalExt && hglrc &&
                        (::wglGetCurrentContext() == hglrc || ::wglMakeCurrent(hdc, hglrc))) {
                        keel::discard(wglSwapIntervalExt(1));
                    }
                }
            }
        }

        if (dwmSyncedVBlank) {
            liveResizePacingValid = false;
        } else {
            const keel::u64 frameEndNs = keel::monotonic_ns();
            keel::u64 postVBlank = 0u;
            if (QueryDwmVBlank(postVBlank)) {
                lastLiveResizeQpcVBlank = postVBlank;
            }
            lastLiveResizeStartNs = frameStartNs;
            lastLiveResizeEndNs = frameEndNs;
            liveResizePacingValid = true;
        }
    }

    void EnsureImmLoaded() noexcept {
        if (immProbed) {
            return;
        }
        immProbed = true;
        if (auto lib = keel::DynLib::open("imm32.dll"); lib.is_ok()) {
            imm32Lib = keel::move(lib.value());
            immGetContext = imm32Lib->symbol<PfnImmGetContext>("ImmGetContext");
            immReleaseContext = imm32Lib->symbol<PfnImmReleaseContext>("ImmReleaseContext");
            immGetCompositionStringW = imm32Lib->symbol<PfnImmGetCompositionStringW>("ImmGetCompositionStringW");
            immSetCompositionWindow = imm32Lib->symbol<PfnImmSetCompositionWindow>("ImmSetCompositionWindow");
            immSetCandidateWindow = imm32Lib->symbol<PfnImmSetCandidateWindow>("ImmSetCandidateWindow");
        }
    }

    void UpdateImmCaretPosition(Rect caretRectPx) noexcept {
        if (!hwnd) return;
        EnsureImmLoaded();
        if (!immGetContext || !immReleaseContext) return;
        HIMC himc = immGetContext(hwnd);
        if (!himc) return;
        const LONG x = keel::as<LONG>(keel::round_i32(caretRectPx.x));
        const LONG y = keel::as<LONG>(keel::round_i32(caretRectPx.y));
        const LONG bottom = keel::as<LONG>(keel::round_i32(caretRectPx.y + keel::max(caretRectPx.h, 16.0f)));
        if (immSetCompositionWindow) {
            COMPOSITIONFORM cf{};
            cf.dwStyle = CFS_POINT;
            cf.ptCurrentPos.x = x;
            cf.ptCurrentPos.y = y;
            keel::discard(immSetCompositionWindow(himc, &cf));
        }
        if (immSetCandidateWindow) {
            CANDIDATEFORM cand{};
            cand.dwIndex = 0u;
            cand.dwStyle = CFS_CANDIDATEPOS;
            cand.ptCurrentPos.x = x;
            cand.ptCurrentPos.y = bottom;
            keel::discard(immSetCandidateWindow(himc, &cand));
        }
        keel::discard(immReleaseContext(hwnd, himc));
    }

    bool BootstrapWglExtensions() noexcept {
        WNDCLASSEXW dummyCls{};
        dummyCls.cbSize = sizeof(dummyCls);
        dummyCls.style = CS_OWNDC;
        dummyCls.lpfnWndProc = ::DefWindowProcW;
        dummyCls.hInstance = hInstance;
        dummyCls.lpszClassName = kDummyClassName;
        if (!::GetClassInfoExW(hInstance, kDummyClassName, &dummyCls)) {
            keel::discard(::RegisterClassExW(&dummyCls));
        }

        HWND dummyHwnd = ::CreateWindowExW(
            0, kDummyClassName, L"", WS_OVERLAPPEDWINDOW,
            0, 0, 1, 1, nullptr, nullptr, hInstance, nullptr
        );
        if (!dummyHwnd) {
            return false;
        }

        HDC dummyDc = ::GetDC(dummyHwnd);
        if (!dummyDc) {
            ::DestroyWindow(dummyHwnd);
            return false;
        }

        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cAlphaBits = 8;
        pfd.iLayerType = PFD_MAIN_PLANE;

        const keel::i32 fmt = ::ChoosePixelFormat(dummyDc, &pfd);
        if (fmt != 0 && ::SetPixelFormat(dummyDc, fmt, &pfd)) {
            HGLRC dummyRc = ::wglCreateContext(dummyDc);
            if (dummyRc) {
                if (::wglMakeCurrent(dummyDc, dummyRc)) {
                    wglChoosePixelFormatArb = CastWin32Proc<PfnWglChoosePixelFormatArb>(
                        ::wglGetProcAddress("wglChoosePixelFormatARB")
                    );
                    wglCreateContextAttribsArb = CastWin32Proc<PfnWglCreateContextAttribsArb>(
                        ::wglGetProcAddress("wglCreateContextAttribsARB")
                    );
                    wglSwapIntervalExt = CastWin32Proc<PfnWglSwapIntervalExt>(
                        ::wglGetProcAddress("wglSwapIntervalEXT")
                    );
                    keel::discard(::wglMakeCurrent(nullptr, nullptr));
                }
                keel::discard(::wglDeleteContext(dummyRc));
            }
        }

        ::ReleaseDC(dummyHwnd, dummyDc);
        ::DestroyWindow(dummyHwnd);
        return true;
    }

    void ApplySwapInterval() noexcept {
        dwmPacingActive = false;
        if (!hglrc) return;
        if (vsync && !fullscreen && IsDwmCompositionActive()) {
            // On DWM-composited Windows desktops, windowed OpenGL is always presented tear-free
            // by DWM. Setting swap interval 0 and pacing via DwmFlush() in WaitForVBlank()
            // avoids double-vblank halving (30 FPS) and prevents driver stalls inside EndFrame().
            dwmPacingActive = true;
            if (wglSwapIntervalExt) {
                keel::discard(wglSwapIntervalExt(0));
            }
            return;
        }
        if (wglSwapIntervalExt) {
            keel::discard(wglSwapIntervalExt(vsync ? 1 : 0));
        }
    }

    bool InitWgl(keel::i32 reqMsaaSamples = 0) noexcept {
        if (!hwnd) return false;
        keel::discard(BootstrapWglExtensions());

        hdc = ::GetDC(hwnd);
        if (!hdc) {
            keel::eprintln("[Win32PlatformWindow] GetDC() failed");
            return false;
        }

        keel::i32 pixelFormat = 0;
        if (wglChoosePixelFormatArb) {
            struct PfProfile {
                keel::i32 stencilBits;
                bool swapCopy;
            };
            // Prefer WGL_SWAP_COPY_ARB when 0 MSAA (UI uses analytical SDF AA): keeps DWM in stable
            // Composed presentation (avoiding Win11 Independent Flip/MPO demotion stalls on resize)
            // and preserves backbuffer contents across swaps, with automatic fallback if unsupported.
            static constexpr PfProfile kProfiles[] = {
                {8, true},
                {8, false},
                {0, true},
                {0, false}
            };
            const keel::i32 samplePasses[2] = {(reqMsaaSamples > 1) ? reqMsaaSamples : 0, 0};
            const keel::usize passCount = (reqMsaaSamples > 1) ? 2u : 1u;
            for (keel::usize sp = 0u; sp < passCount && pixelFormat == 0; ++sp) {
                const keel::i32 wantSamples = samplePasses[sp];
                for (const PfProfile& prof : kProfiles) {
                    if (wantSamples > 1 && prof.swapCopy) {
                        continue; // Multisampled WGL formats do not combine with WGL_SWAP_COPY_ARB
                    }
                    int pfAttribs[28]{}; // keel-lint: ignore
                    keel::usize idx = 0u;
                    pfAttribs[idx++] = kWglDrawToWindowArb;  pfAttribs[idx++] = 1;
                    pfAttribs[idx++] = kWglSupportOpenGlArb; pfAttribs[idx++] = 1;
                    pfAttribs[idx++] = kWglDoubleBufferArb;  pfAttribs[idx++] = 1;
                    pfAttribs[idx++] = kWglAccelerationArb;  pfAttribs[idx++] = kWglFullAccelerationArb;
                    pfAttribs[idx++] = kWglPixelTypeArb;     pfAttribs[idx++] = kWglTypeRgbaArb;
                    pfAttribs[idx++] = kWglColorBitsArb;     pfAttribs[idx++] = 32;
                    pfAttribs[idx++] = kWglAlphaBitsArb;     pfAttribs[idx++] = 8;
                    if (prof.swapCopy) {
                        pfAttribs[idx++] = kWglSwapMethodArb; pfAttribs[idx++] = kWglSwapCopyArb;
                    }
                    if (prof.stencilBits > 0) {
                        pfAttribs[idx++] = kWglStencilBitsArb; pfAttribs[idx++] = prof.stencilBits;
                    }
                    if (wantSamples > 1) {
                        pfAttribs[idx++] = kWglSampleBuffersArb; pfAttribs[idx++] = 1;
                        pfAttribs[idx++] = kWglSamplesArb;       pfAttribs[idx++] = wantSamples;
                    }
                    pfAttribs[idx++] = 0;

                    int chosen = 0; // keel-lint: ignore
                    UINT numFormats = 0u;
                    if (wglChoosePixelFormatArb(hdc, pfAttribs, nullptr, 1u, &chosen, &numFormats) && numFormats > 0u) {
                        pixelFormat = keel::as<keel::i32>(chosen);
                        break;
                    }
                }
            }
        }

        PIXELFORMATDESCRIPTOR pfd{};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;
        pfd.cAlphaBits = 8;
        pfd.cStencilBits = 8;
        pfd.iLayerType = PFD_MAIN_PLANE;

        if (pixelFormat == 0) {
            pixelFormat = ::ChoosePixelFormat(hdc, &pfd);
        } else {
            keel::discard(::DescribePixelFormat(hdc, pixelFormat, sizeof(pfd), &pfd));
        }
        if (pixelFormat == 0 || !::SetPixelFormat(hdc, pixelFormat, &pfd)) {
            keel::eprintln("[Win32PlatformWindow] SetPixelFormat() failed");
            return false;
        }

        if (wglCreateContextAttribsArb) {
            const int ctx33[] = { // keel-lint: ignore
                kWglContextMajorVersionArb, 3,
                kWglContextMinorVersionArb, 3,
                kWglContextProfileMaskArb, kWglContextCoreProfileBitArb,
                0
            };
            hglrc = wglCreateContextAttribsArb(hdc, nullptr, ctx33);
            if (!hglrc) {
                const int ctx32[] = { // keel-lint: ignore
                    kWglContextMajorVersionArb, 3,
                    kWglContextMinorVersionArb, 2,
                    kWglContextProfileMaskArb, kWglContextCoreProfileBitArb,
                    0
                };
                hglrc = wglCreateContextAttribsArb(hdc, nullptr, ctx32);
            }
        }
        if (!hglrc) {
            hglrc = ::wglCreateContext(hdc);
        }
        if (!hglrc) {
            keel::eprintln("[Win32PlatformWindow] Failed to create OpenGL context");
            return false;
        }

        if (!::wglMakeCurrent(hdc, hglrc)) {
            keel::eprintln("[Win32PlatformWindow] wglMakeCurrent() failed");
            return false;
        }

        glFinishFn = CastWin32Proc<PfnGlFinish>(WglProcLoaderThunk("glFinish"));
        ApplySwapInterval();
        return true;
    }

    void UpdateDpiMetrics(UINT dpi) noexcept {
        dpiScale = highDpi ? (keel::as<keel::f32>(dpi) / 96.0f) : 1.0f;
        if (dpiScale < 0.5f) dpiScale = 1.0f;
        pixelsPerMm = QueryWindowPixelsPerMm(hwnd, dpiScale);
        RefreshVisibleFrameBorderPx();
    }

    void HandleMouseButtonDown(MouseButton btn, keel::u8 mask, LPARAM lp) {
        if (!ui) return;
        ui->SetKeyModifiers(QueryWin32Modifiers());
        ui->OnMouseMove({keel::as<keel::f32>(GET_X_LPARAM(lp)), keel::as<keel::f32>(GET_Y_LPARAM(lp))});
        if (capturedButtons == 0u && hwnd) {
            ::SetCapture(hwnd);
        }
        capturedButtons |= mask;
        ui->OnMouseDown(btn);
    }

    void HandleMouseButtonUp(MouseButton btn, keel::u8 mask, LPARAM lp) {
        if (!ui) return;
        ui->SetKeyModifiers(QueryWin32Modifiers());
        ui->OnMouseMove({keel::as<keel::f32>(GET_X_LPARAM(lp)), keel::as<keel::f32>(GET_Y_LPARAM(lp))});
        capturedButtons &= keel::as<keel::u8>(~mask);
        if (capturedButtons == 0u && ::GetCapture() == hwnd) {
            ::ReleaseCapture();
        }
        ui->OnMouseUp(btn);
    }

    LRESULT HandleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
            case WM_CLOSE: {
                const bool allow = callbacks.onCloseRequested ? callbacks.onCloseRequested() : true;
                if (allow) {
                    closeRequested = true;
                }
                return 0;
            }

            case WM_WINDOWPOSCHANGING: {
                if (auto* wp = reinterpret_cast<WINDOWPOS*>(lParam)) {
                    if ((wp->flags & SWP_NOSIZE) == 0u) {
                        // OpenGL redraws the entire framebuffer on resize; suppress Win32's
                        // BltValidBits() copy over the DWM/WGL redirection surface.
                        wp->flags |= SWP_NOCOPYBITS;
                    }
                }
                break;
            }

            case WM_NCCALCSIZE: {
                if (customTitleBar && !fullscreen && wParam == TRUE) {
                    auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                    if (params) {
                        if (::IsZoomed(hWnd) != FALSE) {
                            HMONITOR hmon = ::MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
                            MONITORINFO mi{};
                            mi.cbSize = sizeof(mi);
                            if (hmon && ::GetMonitorInfoW(hmon, &mi)) {
                                params->rgrc[0] = mi.rcWork;
                            }
                            return 0;
                        }
                        const DWORD winStyle = keel::as<DWORD>(::GetWindowLongPtrW(hWnd, GWL_STYLE));
                        if ((winStyle & WS_POPUP) == 0u) {
                            const LONG origTop = params->rgrc[0].top;
                            const LRESULT defRes = ::DefWindowProcW(hWnd, msg, wParam, lParam);
                            params->rgrc[0].top = origTop;
                            return defRes;
                        }
                    }
                    return 0;
                }
                break;
            }

            case WM_NCHITTEST: {
                if (customTitleBar && !fullscreen) {
                    const DWORD winStyle = keel::as<DWORD>(::GetWindowLongPtrW(hWnd, GWL_STYLE));
                    const bool hasSystemResizeFrame =
                        ((winStyle & WS_POPUP) == 0u) &&
                        ((winStyle & WS_THICKFRAME) != 0u) &&
                        (::IsZoomed(hWnd) == FALSE);
                    if (hasSystemResizeFrame) {
                        const LRESULT defHit = ::DefWindowProcW(hWnd, msg, wParam, lParam);
                        switch (defHit) {
                            case HTLEFT:
                            case HTRIGHT:
                            case HTTOP:
                            case HTBOTTOM:
                            case HTTOPLEFT:
                            case HTTOPRIGHT:
                            case HTBOTTOMLEFT:
                            case HTBOTTOMRIGHT:
                                return defHit;
                            default:
                                break;
                        }
                    }
                    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    ::ScreenToClient(hWnd, &pt);
                    const keel::f32 safeDpi = (dpiScale > 0.1f) ? dpiScale : 1.0f;
                    const Vec2 logicalPos{
                        keel::as<keel::f32>(pt.x) / safeDpi,
                        keel::as<keel::f32>(pt.y) / safeDpi
                    };
                    if (callbacks.onHitTest) {
                        switch (callbacks.onHitTest(logicalPos)) {
                            case WindowHitRegion::Caption:           return HTCAPTION;
                            case WindowHitRegion::ResizeLeft:        return HTLEFT;
                            case WindowHitRegion::ResizeRight:       return HTRIGHT;
                            case WindowHitRegion::ResizeTop:         return HTTOP;
                            case WindowHitRegion::ResizeBottom:      return HTBOTTOM;
                            case WindowHitRegion::ResizeTopLeft:     return HTTOPLEFT;
                            case WindowHitRegion::ResizeTopRight:    return HTTOPRIGHT;
                            case WindowHitRegion::ResizeBottomLeft:  return HTBOTTOMLEFT;
                            case WindowHitRegion::ResizeBottomRight: return HTBOTTOMRIGHT;
                            case WindowHitRegion::MinimizeButton:
                            case WindowHitRegion::MaximizeButton:
                            case WindowHitRegion::CloseButton:
                            case WindowHitRegion::Client:
                            default:                                 return HTCLIENT;
                        }
                    }
                    return HTCLIENT;
                }
                break;
            }

            case WM_ACTIVATE: {
                const bool nowFocused = (LOWORD(wParam) != WA_INACTIVE);
                if (!nowFocused && ui) {
                    ui->DismissTransientOverlays();
                }
                if (nowFocused != focused) {
                    focused = nowFocused;
                    if (ui) {
                        ui->InvalidateAll();
                        ui->RequestRepaint(2);
                    }
                }
                break;
            }

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
                if (mmi && minWidth > 0 && minHeight > 0 && !fullscreen) {
                    const UINT dpi = QueryWindowDpi(hWnd);
                    const DWORD style = keel::as<DWORD>(::GetWindowLongPtrW(hWnd, GWL_STYLE));
                    const DWORD exStyle = keel::as<DWORD>(::GetWindowLongPtrW(hWnd, GWL_EXSTYLE));
                    keel::i32 minOuterW = 0;
                    keel::i32 minOuterH = 0;
                    ClientDpToOuterSize(
                        minWidth,
                        minHeight,
                        dpi,
                        highDpi,
                        customTitleBar,
                        fullscreen,
                        style,
                        exStyle,
                        minOuterW,
                        minOuterH
                    );
                    if (HMONITOR hmon = ::MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST)) {
                        MONITORINFO mi{};
                        mi.cbSize = sizeof(mi);
                        if (::GetMonitorInfoW(hmon, &mi)) {
                            const keel::i32 workW = keel::max(1, keel::as<keel::i32>(mi.rcWork.right - mi.rcWork.left));
                            const keel::i32 workH = keel::max(1, keel::as<keel::i32>(mi.rcWork.bottom - mi.rcWork.top));
                            minOuterW = keel::min(minOuterW, workW);
                            minOuterH = keel::min(minOuterH, workH);
                        }
                    }
                    mmi->ptMinTrackSize.x = minOuterW;
                    mmi->ptMinTrackSize.y = minOuterH;
                    return 0;
                }
                break;
            }

            case WM_ENTERSIZEMOVE: {
                inSizeMove = true;
                trackingClientLeave = false;
                trackingNcLeave = false;
                liveResizeDirty = false;
                liveResizeRenderPosted = false;
                liveResizePacingValid = false;
                liveResizeDwmSync = !fullscreen && IsDwmCompositionActive();
                // Windows stops delivering WM_MOUSEMOVE during the modal SC_SIZE/SC_MOVE loop;
                // park the UI cursor off-screen so expanding layouts never trigger phantom hover.
                if (ui) {
                    ui->OnMouseMove({-10000.0f, -10000.0f});
                }
                UpdateLiveResizePacing(hWnd, /*startTimer=*/true);
                return 0;
            }

            case WM_EXITSIZEMOVE:
                inSizeMove = false;
                liveResizeDirty = false;
                liveResizeRenderPosted = false;
                liveResizePacingValid = false;
                liveResizeDwmSync = false;
                if (liveResizeTimerActive) {
                    ::KillTimer(hWnd, kLiveResizeTimerId);
                    liveResizeTimerActive = false;
                }
                if (ui) {
                    ui->InvalidateAll();
                    ui->RequestRepaint(2);
                }
                return 0;

            case kMsgLiveResizeRender:
                liveResizeRenderPosted = false;
                if (inSizeMove) {
                    TryRenderLiveResizeFrame(/*requireDirty=*/true);
                }
                return 0;

            case WM_TIMER:
                if (wParam == kLiveResizeTimerId && inSizeMove) {
                    TryRenderLiveResizeFrame(/*requireDirty=*/false);
                    return 0;
                }
                break;

            case WM_SIZE: {
                const keel::i32 nw = keel::as<keel::i32>(LOWORD(lParam));
                const keel::i32 nh = keel::as<keel::i32>(HIWORD(lParam));
                if (wParam == SIZE_MINIMIZED || nw == 0 || nh == 0) {
                    minimized = true;
                    return 0;
                }
                const bool nowMax = (wParam == SIZE_MAXIMIZED);
                const bool maxChanged = (nowMax != maximized);
                maximized = nowMax;
                const bool wasMin = minimized;
                minimized = false;
                if (nw != width || nh != height || wasMin || maxChanged) {
                    width = nw;
                    height = nh;
                    if (callbacks.onResize) {
                        callbacks.onResize(width, height);
                    }
                    if (ui) {
                        ui->InvalidateAll();
                        ui->RequestRepaint(2);
                    }
                    if (inSizeMove && ui && ui->IsLiveResizeEnabled()) {
                        liveResizeDirty = true;
                        // Defer OpenGL rendering out of WM_SIZE (which runs synchronously inside
                        // SetWindowPos -> DefWindowProcW(WM_WINDOWPOSCHANGED)) via a coalesced
                        // posted message. Posted messages have higher priority than WM_MOUSEMOVE,
                        // WM_PAINT, and WM_TIMER in Win32's modal SC_SIZE loop, so rendering runs
                        // immediately after SetWindowPos() releases kernel locks without starvation.
                        if (!liveResizeRenderPosted && ::PostMessageW(hWnd, kMsgLiveResizeRender, 0, 0) != FALSE) {
                            liveResizeRenderPosted = true;
                        }
                    }
                }
                return 0;
            }

            case WM_DPICHANGED: {
                const UINT newDpi = HIWORD(wParam);
                UpdateDpiMetrics(newDpi);
                if (const auto* suggested = reinterpret_cast<const RECT*>(lParam)) {
                    ::SetWindowPos(
                        hWnd,
                        nullptr,
                        suggested->left,
                        suggested->top,
                        suggested->right - suggested->left,
                        suggested->bottom - suggested->top,
                        SWP_NOZORDER | SWP_NOACTIVATE
                    );
                }
                if (inSizeMove) {
                    UpdateLiveResizePacing(hWnd, /*startTimer=*/liveResizeTimerActive);
                }
                if (ui) {
                    ui->InvalidateAll();
                    ui->RequestRepaint(2);
                }
                return 0;
            }

            case WM_PAINT: {
                // Validate without BeginPaint/EndPaint so GDI never acquires/syncs a paint DC
                // against the active CS_OWNDC OpenGL swapchain during resize.
                keel::discard(::ValidateRect(hWnd, nullptr));
                if (inSizeMove) {
                    if (liveResizeDirty && !liveResizeRenderPosted) {
                        TryRenderLiveResizeFrame(/*requireDirty=*/true);
                    }
                } else if (ui) {
                    ui->InvalidateAll();
                }
                return 0;
            }

            case WM_ERASEBKGND:
                return 1; // Prevent GDI flicker over OpenGL swapchain

            case WM_SETCURSOR:
                if (LOWORD(lParam) == HTCLIENT) {
                    if (activeCursor == CursorType::Hidden) {
                        ::SetCursor(nullptr);
                        return TRUE;
                    }
                    const keel::usize idx = keel::as<keel::usize>(activeCursor);
                    HCURSOR cur = (idx < kCursorTypeCount && cursors[idx])
                        ? cursors[idx]
                        : ::LoadCursorW(nullptr, IDC_ARROW);
                    ::SetCursor(cur);
                    return TRUE;
                }
                break;

            case WM_CAPTURECHANGED:
                if (ui && capturedButtons != 0u) {
                    if (capturedButtons & 1u)  ui->OnMouseUp(MouseButton::Left);
                    if (capturedButtons & 2u)  ui->OnMouseUp(MouseButton::Middle);
                    if (capturedButtons & 4u)  ui->OnMouseUp(MouseButton::Right);
                    if (capturedButtons & 8u)  ui->OnMouseUp(MouseButton::Back);
                    if (capturedButtons & 16u) ui->OnMouseUp(MouseButton::Forward);
                }
                capturedButtons = 0u;
                return 0;

            case WM_NCLBUTTONDOWN:
            case WM_NCLBUTTONDBLCLK:
            case WM_NCRBUTTONDOWN:
            case WM_NCMBUTTONDOWN:
            case WM_NCXBUTTONDOWN: {
                if (ui && ui->HasOpenTransientOverlay()) {
                    ui->DismissTransientOverlays();
                    if (callbacks.onLiveResizeRender) {
                        callbacks.onLiveResizeRender();
                    }
                }
                break;
            }

            case WM_NCMOUSEMOVE: {
                trackingClientLeave = false;
                if (ui && capturedButtons == 0u) {
                    // Non-client zones (HTCAPTION, OS resize borders/corners) are owned by Win32;
                    // park the UI cursor off-screen so client widgets/edges clear hover cleanly.
                    ui->OnMouseMove({-10000.0f, -10000.0f});
                }
                if (customTitleBar && ui && !trackingNcLeave) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
                    tme.hwndTrack = hWnd;
                    if (::TrackMouseEvent(&tme)) {
                        trackingNcLeave = true;
                    }
                }
                break;
            }

            case WM_NCMOUSELEAVE: {
                trackingNcLeave = false;
                if (customTitleBar && ui && capturedButtons == 0u) {
                    POINT screenPt{};
                    if (::GetCursorPos(&screenPt)) {
                        RECT clientRc{};
                        POINT clientPt = screenPt;
                        ::ScreenToClient(hWnd, &clientPt);
                        if (!::GetClientRect(hWnd, &clientRc) ||
                            clientPt.x < clientRc.left || clientPt.x >= clientRc.right ||
                            clientPt.y < clientRc.top || clientPt.y >= clientRc.bottom) {
                            ui->OnMouseMove({-10000.0f, -10000.0f});
                        }
                    }
                }
                break;
            }

            case WM_MOUSELEAVE:
                trackingClientLeave = false;
                if (ui && capturedButtons == 0u) {
                    ui->OnMouseMove({-10000.0f, -10000.0f});
                }
                return 0;

            case WM_MOUSEMOVE:
                if (ui) {
                    if (!trackingClientLeave) {
                        TRACKMOUSEEVENT tme{};
                        tme.cbSize = sizeof(tme);
                        tme.dwFlags = TME_LEAVE;
                        tme.hwndTrack = hWnd;
                        if (::TrackMouseEvent(&tme)) {
                            trackingClientLeave = true;
                        }
                    }
                    ui->SetKeyModifiers(QueryWin32Modifiers());
                    ui->OnMouseMove({keel::as<keel::f32>(GET_X_LPARAM(lParam)), keel::as<keel::f32>(GET_Y_LPARAM(lParam))});
                }
                return 0;

            case WM_LBUTTONDOWN:
                HandleMouseButtonDown(MouseButton::Left, 1u, lParam);
                return 0;
            case WM_LBUTTONUP:
                HandleMouseButtonUp(MouseButton::Left, 1u, lParam);
                return 0;
            case WM_MBUTTONDOWN:
                HandleMouseButtonDown(MouseButton::Middle, 2u, lParam);
                return 0;
            case WM_MBUTTONUP:
                HandleMouseButtonUp(MouseButton::Middle, 2u, lParam);
                return 0;
            case WM_RBUTTONDOWN:
                HandleMouseButtonDown(MouseButton::Right, 4u, lParam);
                return 0;
            case WM_RBUTTONUP:
                HandleMouseButtonUp(MouseButton::Right, 4u, lParam);
                return 0;
            case WM_XBUTTONDOWN:
                if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
                    HandleMouseButtonDown(MouseButton::Back, 8u, lParam);
                } else if (GET_XBUTTON_WPARAM(wParam) == XBUTTON2) {
                    HandleMouseButtonDown(MouseButton::Forward, 16u, lParam);
                }
                return TRUE;
            case WM_XBUTTONUP:
                if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
                    HandleMouseButtonUp(MouseButton::Back, 8u, lParam);
                } else if (GET_XBUTTON_WPARAM(wParam) == XBUTTON2) {
                    HandleMouseButtonUp(MouseButton::Forward, 16u, lParam);
                }
                return TRUE;

            case WM_MOUSEWHEEL: {
                if (ui) {
                    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    ::ScreenToClient(hWnd, &pt);
                    ui->SetKeyModifiers(QueryWin32Modifiers());
                    ui->OnMouseMove({keel::as<keel::f32>(pt.x), keel::as<keel::f32>(pt.y)});
                    const keel::f32 delta = keel::as<keel::f32>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f;
                    ui->OnMouseWheel(0.0f, delta);
                }
                return 0;
            }

            case WM_MOUSEHWHEEL: {
                if (ui) {
                    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                    ::ScreenToClient(hWnd, &pt);
                    ui->SetKeyModifiers(QueryWin32Modifiers());
                    ui->OnMouseMove({keel::as<keel::f32>(pt.x), keel::as<keel::f32>(pt.y)});
                    const keel::f32 delta = keel::as<keel::f32>(GET_WHEEL_DELTA_WPARAM(wParam)) / 120.0f;
                    ui->OnMouseWheel(delta, 0.0f);
                }
                return 0;
            }

            case WM_KEYDOWN:
            case WM_SYSKEYDOWN: {
                if (ui) {
                    const KeyModifiers mods = QueryWin32Modifiers();
                    ui->SetKeyModifiers(mods);
                    const Key logicalKey = MapWin32VirtualKey(wParam, lParam);
                    if (logicalKey != Key::None) {
                        ui->OnKeyDown(logicalKey, mods);
                    }
                }
                if (msg == WM_SYSKEYDOWN && wParam == VK_F4) {
                    break; // Let Alt+F4 trigger WM_CLOSE via DefWindowProcW
                }
                return 0;
            }

            case WM_KEYUP:
            case WM_SYSKEYUP: {
                if (ui) {
                    const KeyModifiers mods = QueryWin32Modifiers();
                    ui->SetKeyModifiers(mods);
                    const Key logicalKey = MapWin32VirtualKey(wParam, lParam);
                    if (logicalKey != Key::None) {
                        ui->OnKeyUp(logicalKey, mods);
                    }
                }
                return 0;
            }

            case WM_CHAR: {
                if (!ui) return 0;
                const keel::u32 ch = keel::as<keel::u32>(wParam);
                if (ch >= 0xD800u && ch <= 0xDBFFu) {
                    pendingHighSurrogate = keel::as<keel::u16>(ch);
                    return 0;
                }
                keel::u32 codepoint = ch;
                if (ch >= 0xDC00u && ch <= 0xDFFFu) {
                    if (pendingHighSurrogate != 0u) {
                        codepoint = 0x10000u +
                            ((keel::as<keel::u32>(pendingHighSurrogate) - 0xD800u) << 10) +
                            (ch - 0xDC00u);
                        pendingHighSurrogate = 0u;
                    } else {
                        return 0;
                    }
                } else {
                    pendingHighSurrogate = 0u;
                }

                if (codepoint >= 0x20u && codepoint != 0x7Fu) {
                    const KeyModifiers mods = QueryWin32Modifiers();
                    // Allow AltGr (Ctrl+Alt) characters while suppressing pure Ctrl shortcuts
                    if (!(mods.ctrl && !mods.alt)) {
                        char utf8Buf[4]{};
                        const keel::usize len = keel::utf8_encode(codepoint, keel::MutStringRef(utf8Buf, sizeof(utf8Buf)));
                        if (len > 0u) {
                            ui->OnTextInput(keel::StringRef(utf8Buf, len));
                        }
                    }
                }
                return 0;
            }

            case WM_SETFOCUS:
                if (ui) {
                    ui->SetKeyModifiers(QueryWin32Modifiers());
                    ui->InvalidateAll();
                }
                return 0;

            case WM_IME_STARTCOMPOSITION:
                if (imeActive) {
                    UpdateImmCaretPosition(lastImeCaretPx);
                }
                break;

            case WM_IME_COMPOSITION: {
                if (ui && (lParam & GCS_COMPSTR) != 0) {
                    EnsureImmLoaded();
                    if (immGetContext && immReleaseContext && immGetCompositionStringW) {
                        HIMC himc = immGetContext(hWnd);
                        if (himc) {
                            const LONG byteLen = immGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0u);
                            if (byteLen > 0) {
                                const keel::usize wcharCount = keel::as<keel::usize>(byteLen) / sizeof(wchar_t);
                                keel::Array<wchar_t> buf(wcharCount, L'\0');
                                keel::discard(immGetCompositionStringW(himc, GCS_COMPSTR, buf.data(), keel::as<DWORD>(byteLen)));
                                const keel::String utf8 = WideToUtf8(buf.data(), keel::as<keel::i32>(wcharCount));
                                const LONG cursorPos = immGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0u);
                                const keel::i32 cursorChars = (cursorPos >= 0) ? keel::as<keel::i32>(cursorPos) : keel::as<keel::i32>(wcharCount);
                                ui->OnTextComposition(utf8.as_ref(), cursorChars, 0);
                            } else {
                                ui->OnTextCompositionEnd();
                            }
                            keel::discard(immReleaseContext(hWnd, himc));
                        }
                    }
                }
                break;
            }

            case WM_IME_ENDCOMPOSITION:
                if (ui) {
                    ui->OnTextCompositionEnd();
                }
                break;

            case WM_DROPFILES: {
                HDROP hDrop = reinterpret_cast<HDROP>(wParam);
                if (hDrop && ui) {
                    POINT pt{};
                    keel::discard(::DragQueryPoint(hDrop, &pt));
                    const UINT count = ::DragQueryFileW(hDrop, 0xFFFFFFFFu, nullptr, 0u);
                    keel::Array<keel::String> ownedPaths;
                    keel::Array<keel::StringRef> pathRefs;
                    ownedPaths.reserve(count);
                    pathRefs.reserve(count);
                    for (UINT i = 0u; i < count; ++i) {
                        const UINT charLen = ::DragQueryFileW(hDrop, i, nullptr, 0u);
                        if (charLen == 0u) continue;
                        keel::Array<wchar_t> wbuf(keel::as<keel::usize>(charLen) + 1u, L'\0');
                        if (::DragQueryFileW(hDrop, i, wbuf.data(), charLen + 1u) > 0u) {
                            ownedPaths.push_back(WideToUtf8(wbuf.data(), keel::as<keel::i32>(charLen)));
                        }
                    }
                    for (const keel::String& s : ownedPaths) {
                        pathRefs.push_back(s.as_ref());
                    }
                    if (!pathRefs.empty()) {
                        ui->OnFilesDropped(
                            pathRefs.as_ref(),
                            Vec2{keel::as<keel::f32>(pt.x), keel::as<keel::f32>(pt.y)}
                        );
                    }
                }
                if (hDrop) {
                    ::DragFinish(hDrop);
                }
                return 0;
            }

            case WM_KILLFOCUS:
                pendingHighSurrogate = 0u;
                capturedButtons = 0u;
                if (::GetCapture() == hWnd) {
                    ::ReleaseCapture();
                }
                if (ui) {
                    ui->OnFocusLost();
                }
                return 0;

            default:
                break;
        }
        return ::DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK StaticWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            if (cs && cs->lpCreateParams) {
                ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            }
        }
        auto* self = reinterpret_cast<Impl*>(::GetWindowLongPtrW(hWnd, GWLP_USERDATA));
        if (self) {
            return self->HandleMessage(hWnd, msg, wParam, lParam);
        }
        return ::DefWindowProcW(hWnd, msg, wParam, lParam);
    }
};

Win32PlatformWindow::Win32PlatformWindow() noexcept
    : m_impl(keel::make_unique<Impl>()) {
}

Win32PlatformWindow::~Win32PlatformWindow() {
    Destroy();
}

bool Win32PlatformWindow::IsRuntimeAvailable() noexcept {
    return true;
}

bool Win32PlatformWindow::Create(
    const PlatformWindowDesc& desc,
    Context& ui,
    WindowHostCallbacks callbacks
) {
    if (!m_impl) return false;
    m_impl->DestroyAll();

    if (desc.highDpi) {
        EnableBestProcessDpiAwareness();
    }

    m_impl->hInstance = ::GetModuleHandleW(nullptr);
    m_impl->ui = &ui;
    m_impl->callbacks = keel::move(callbacks);
    m_impl->highDpi = desc.highDpi;
    m_impl->vsync = desc.vsync;
    m_impl->resizable = desc.resizable;
    m_impl->customTitleBar = desc.customTitleBar && !desc.borderless && !desc.fullscreen;
    m_impl->minWidth = keel::max(desc.minWidth, 64);
    m_impl->minHeight = keel::max(desc.minHeight, 64);
    m_impl->closeRequested = false;
    m_impl->minimized = false;
    m_impl->maximized = desc.maximized;
    m_impl->focused = true;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    // Omit CS_HREDRAW | CS_VREDRAW: OpenGL redraws the entire framebuffer on resize,
    // avoiding synchronous GDI/DWM full-frame invalidations inside SetWindowPos.
    wc.style = CS_BYTEALIGNCLIENT | CS_OWNDC;
    wc.lpfnWndProc = &Impl::StaticWndProc;
    wc.hInstance = m_impl->hInstance;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;
    if (!::GetClassInfoExW(m_impl->hInstance, kWindowClassName, &wc)) {
        if (!::RegisterClassExW(&wc)) {
            keel::eprintln("[Win32PlatformWindow] RegisterClassExW() failed");
            return false;
        }
    }

    DWORD style = WS_OVERLAPPEDWINDOW;
    if (desc.borderless || desc.fullscreen) {
        style = WS_POPUP;
    } else if (!desc.resizable) {
        style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
    }
    const DWORD exStyle = WS_EX_APPWINDOW;

    const keel::i32 reqDpW = keel::max(desc.width, m_impl->minWidth);
    const keel::i32 reqDpH = keel::max(desc.height, m_impl->minHeight);
    const UINT initialDpi = QueryWindowDpi(nullptr);
    keel::i32 winX = CW_USEDEFAULT;
    keel::i32 winY = CW_USEDEFAULT;
    keel::i32 outerW = 0;
    keel::i32 outerH = 0;

    m_impl->fullscreen = desc.fullscreen;
    if (desc.fullscreen) {
        outerW = ::GetSystemMetrics(SM_CXSCREEN);
        outerH = ::GetSystemMetrics(SM_CYSCREEN);
        winX = 0;
        winY = 0;
        POINT curPt{};
        if (::GetCursorPos(&curPt)) {
            if (HMONITOR hmon = ::MonitorFromPoint(curPt, MONITOR_DEFAULTTOPRIMARY)) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (::GetMonitorInfoW(hmon, &mi)) {
                    winX = keel::as<keel::i32>(mi.rcMonitor.left);
                    winY = keel::as<keel::i32>(mi.rcMonitor.top);
                    outerW = keel::max(1, keel::as<keel::i32>(mi.rcMonitor.right - mi.rcMonitor.left));
                    outerH = keel::max(1, keel::as<keel::i32>(mi.rcMonitor.bottom - mi.rcMonitor.top));
                }
            }
        }
    } else {
        ClientDpToOuterSize(
            reqDpW,
            reqDpH,
            initialDpi,
            m_impl->highDpi,
            m_impl->customTitleBar,
            false,
            style,
            exStyle,
            outerW,
            outerH
        );
    }

    const keel::Array<wchar_t> wideTitle = Utf8ToWideZ(desc.title);
    m_impl->hwnd = ::CreateWindowExW(
        exStyle,
        kWindowClassName,
        wideTitle.data(),
        style,
        winX,
        winY,
        outerW,
        outerH,
        nullptr,
        nullptr,
        m_impl->hInstance,
        m_impl.get()
    );
    if (!m_impl->hwnd) {
        keel::eprintln("[Win32PlatformWindow] CreateWindowExW() failed");
        m_impl->DestroyAll();
        return false;
    }

    ApplyDwmDarkTitlebar(m_impl->hwnd);
    if (m_impl->customTitleBar) {
        m_impl->EnsureDwmLoaded();
        if (m_impl->dwmExtendFrameIntoClientArea) {
            const Win32DwmMargins margins{0, 0, 0, 1};
            keel::discard(m_impl->dwmExtendFrameIntoClientArea(m_impl->hwnd, &margins));
        }
    }

    const UINT actualDpi = QueryWindowDpi(m_impl->hwnd);
    m_impl->UpdateDpiMetrics(actualDpi);

    if (!desc.fullscreen) {
        keel::i32 targetOuterW = 0;
        keel::i32 targetOuterH = 0;
        keel::i32 minOuterW = 0;
        keel::i32 minOuterH = 0;
        ClientDpToOuterSize(
            reqDpW,
            reqDpH,
            actualDpi,
            m_impl->highDpi,
            m_impl->customTitleBar,
            false,
            style,
            exStyle,
            targetOuterW,
            targetOuterH
        );
        ClientDpToOuterSize(
            m_impl->minWidth,
            m_impl->minHeight,
            actualDpi,
            m_impl->highDpi,
            m_impl->customTitleBar,
            false,
            style,
            exStyle,
            minOuterW,
            minOuterH
        );
        RECT winRc{};
        ::GetWindowRect(m_impl->hwnd, &winRc);
        keel::i32 targetX = keel::as<keel::i32>(winRc.left);
        keel::i32 targetY = keel::as<keel::i32>(winRc.top);
        ClampWindowRectToMonitorWorkArea(
            m_impl->hwnd,
            minOuterW,
            minOuterH,
            targetX,
            targetY,
            targetOuterW,
            targetOuterH
        );
        keel::discard(::SetWindowPos(
            m_impl->hwnd,
            nullptr,
            targetX,
            targetY,
            targetOuterW,
            targetOuterH,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE
        ));
    }

    ::DragAcceptFiles(m_impl->hwnd, TRUE);
    if (!desc.iconPixels.Empty()) {
        m_impl->ApplyIconPixels(desc.iconPixels);
    } else if (desc.useDefaultIcon) {
        if (const auto iconAsset = Assets::Find("assets/guikit-icon-inter850-1024.png"); iconAsset && !iconAsset->Empty()) {
            keel::u32 srcW = 0u;
            keel::u32 srcH = 0u;
            keel::Array<keel::u32> rgba;
            if (DecodeImageFromMemory(iconAsset->Bytes(), srcW, srcH, rgba) && srcW > 0u && srcH > 0u) {
                m_impl->ApplyIconPixels(PixelRef(rgba.as_ref(), srcW, srcH));
            }
        }
    }

    // Preload system cursor handles
    for (keel::usize i = 0u; i < kCursorTypeCount; ++i) {
        const LPCWSTR resId = MapWin32CursorId(keel::from_underlying<CursorType>(i));
        m_impl->cursors[i] = resId ? ::LoadCursorW(nullptr, resId) : nullptr;
    }

    if (desc.graphicsApi != GraphicsApi::None) {
        if (!m_impl->InitWgl(desc.msaaSamples)) {
            m_impl->DestroyAll();
            return false;
        }
    }

    m_impl->wakeEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);

    HWND rawHwnd = m_impl->hwnd;
    ui.SetClipboardCallbacks(
        [rawHwnd]() -> keel::String { return ReadWin32Clipboard(rawHwnd); },
        [rawHwnd](keel::StringRef txt) { WriteWin32Clipboard(rawHwnd, txt); }
    );
    Impl* implPtr = m_impl.get();
    ui.SetFileClipboardCallbacks(
        [implPtr]() -> FileClipboardData { return implPtr->ReadClipboardFilesCached(); },
        [implPtr](const FileClipboardData& files) { implPtr->WriteClipboardFilesCached(files); }
    );

    const keel::i32 showCmd = desc.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    ::ShowWindow(m_impl->hwnd, showCmd);
    // Win32 ignores nCmdShow on the process's first ShowWindow() call when the parent
    // provided STARTF_USESHOWWINDOW (e.g. SW_HIDE or SW_SHOWMINNOACTIVE). Calling it
    // again when still hidden/iconic guarantees the requested window state is applied.
    if (!::IsWindowVisible(m_impl->hwnd) || ::IsIconic(m_impl->hwnd)) {
        ::ShowWindow(m_impl->hwnd, showCmd);
    }
    keel::discard(::BringWindowToTop(m_impl->hwnd));
    keel::discard(::SetForegroundWindow(m_impl->hwnd));
    ::UpdateWindow(m_impl->hwnd);
    m_impl->minimized = (::IsIconic(m_impl->hwnd) != FALSE);

    RECT clientRc{};
    if (::GetClientRect(m_impl->hwnd, &clientRc)) {
        m_impl->width = keel::max(1, keel::as<keel::i32>(clientRc.right - clientRc.left));
        m_impl->height = keel::max(1, keel::as<keel::i32>(clientRc.bottom - clientRc.top));
    } else {
        m_impl->width = ScaleDpToPhys(reqDpW, actualDpi, m_impl->highDpi);
        m_impl->height = ScaleDpToPhys(reqDpH, actualDpi, m_impl->highDpi);
    }

    m_impl->alive = true;
    return true;
}

void Win32PlatformWindow::Destroy() noexcept {
    if (m_impl) {
        m_impl->DestroyAll();
    }
}

bool Win32PlatformWindow::PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) {
    if (!m_impl || !m_impl->alive || !m_impl->hwnd) {
        return false;
    }

    bool hadEvents = false;
    MSG msg{};
    while (::PeekMessageW(&msg, nullptr, 0u, 0u, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            m_impl->closeRequested = true;
            return false;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
        hadEvents = true;
        if (m_impl->closeRequested) {
            return false;
        }
    }

    const bool shouldSleep = !hadEvents && sleepTimeoutMs != 0 &&
        (m_impl->minimized || (reactiveMode && !ui.NeedsRepaint()));
    if (shouldSleep) {
        const DWORD waitMs = (sleepTimeoutMs < 0) ? INFINITE : keel::as<DWORD>(sleepTimeoutMs);
        if (m_impl->wakeEvent) {
            keel::discard(::MsgWaitForMultipleObjects(1u, &m_impl->wakeEvent, FALSE, waitMs, QS_ALLINPUT));
        } else {
            keel::discard(::MsgWaitForMultipleObjects(0u, nullptr, FALSE, waitMs, QS_ALLINPUT));
        }

        while (::PeekMessageW(&msg, nullptr, 0u, 0u, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                m_impl->closeRequested = true;
                return false;
            }
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (m_impl->closeRequested) {
                return false;
            }
        }
    }

    return !m_impl->closeRequested;
}

void Win32PlatformWindow::WakeUp() noexcept {
    if (m_impl && m_impl->wakeEvent) {
        keel::discard(::SetEvent(m_impl->wakeEvent));
    }
}

bool Win32PlatformWindow::MakeContextCurrent() noexcept {
    if (!m_impl || !m_impl->hdc || !m_impl->hglrc) {
        return true;
    }
    if (::wglGetCurrentContext() == m_impl->hglrc && ::wglGetCurrentDC() == m_impl->hdc) {
        return true;
    }
    return ::wglMakeCurrent(m_impl->hdc, m_impl->hglrc) != FALSE;
}

void Win32PlatformWindow::SwapBuffers() noexcept {
    if (m_impl && m_impl->hdc) {
        if (m_impl->liveResizeFrame && m_impl->glFinishFn) {
            m_impl->glFinishFn();
        }
        keel::discard(::SwapBuffers(m_impl->hdc));
    }
}

void Win32PlatformWindow::WaitForVBlank() noexcept {
    if (!m_impl || !m_impl->vsync || !m_impl->hglrc || !m_impl->dwmPacingActive) {
        return;
    }
    if (m_impl->dwmFlush) {
        if (FAILED(m_impl->dwmFlush())) {
            // DWM composition became unavailable (e.g. RDP/headless transition): fall back to WGL swap interval
            m_impl->dwmPacingActive = false;
            if (m_impl->wglSwapIntervalExt) {
                keel::discard(MakeContextCurrent());
                keel::discard(m_impl->wglSwapIntervalExt(1));
            }
        }
    }
}

GlProcAddressFn Win32PlatformWindow::GetGlProcAddressFn() const noexcept {
    return &WglProcLoaderThunk;
}

keel::i32 Win32PlatformWindow::GetFramebufferWidth() const noexcept {
    return m_impl ? m_impl->width : 0;
}

keel::i32 Win32PlatformWindow::GetFramebufferHeight() const noexcept {
    return m_impl ? m_impl->height : 0;
}

keel::f32 Win32PlatformWindow::GetDpiScale() const noexcept {
    return m_impl ? m_impl->dpiScale : 1.0f;
}

keel::f32 Win32PlatformWindow::GetDisplayPixelsPerMm() const noexcept {
    return m_impl ? m_impl->pixelsPerMm : (96.0f / 25.4f);
}

bool Win32PlatformWindow::IsMinimized() const noexcept {
    return m_impl ? m_impl->minimized : false;
}

bool Win32PlatformWindow::IsLiveResizeFrame() const noexcept {
    return m_impl ? m_impl->liveResizeFrame : false;
}

bool Win32PlatformWindow::IsVsyncEnabled() const noexcept {
    return m_impl ? m_impl->vsync : true;
}

void Win32PlatformWindow::SetVsyncEnabled(bool enabled) noexcept {
    if (!m_impl) return;
    m_impl->vsync = enabled;
    if (m_impl->hglrc) {
        keel::discard(MakeContextCurrent());
        m_impl->ApplySwapInterval();
    }
}

void Win32PlatformWindow::SetCursor(CursorType cursor) noexcept {
    if (!m_impl || cursor == m_impl->activeCursor) return;
    m_impl->activeCursor = cursor;
    if (m_impl->inSizeMove) return;
    if (cursor == CursorType::Hidden) {
        ::SetCursor(nullptr);
        return;
    }
    const keel::usize idx = keel::as<keel::usize>(cursor);
    if (idx < kCursorTypeCount && m_impl->cursors[idx]) {
        ::SetCursor(m_impl->cursors[idx]);
    }
}

void Win32PlatformWindow::SetTextInputActive(bool active, Rect caretRectPx) noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    const bool changed = (active != m_impl->imeActive) ||
        (active && (keel::abs(caretRectPx.x - m_impl->lastImeCaretPx.x) > 0.5f ||
                    keel::abs(caretRectPx.y - m_impl->lastImeCaretPx.y) > 0.5f ||
                    keel::abs(caretRectPx.h - m_impl->lastImeCaretPx.h) > 0.5f));
    m_impl->imeActive = active;
    if (active && changed) {
        m_impl->lastImeCaretPx = caretRectPx;
        m_impl->UpdateImmCaretPosition(caretRectPx);
    }
}

void Win32PlatformWindow::OpenUrl(keel::StringRef url) const noexcept {
    if (url.empty()) return;
    const keel::Array<wchar_t> wideUrl = Utf8ToWideZ(url);
    keel::discard(::ShellExecuteW(nullptr, L"open", wideUrl.data(), nullptr, nullptr, SW_SHOWNORMAL));
}

void Win32PlatformWindow::SetTitle(keel::StringRef title) noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    const keel::Array<wchar_t> wideTitle = Utf8ToWideZ(title);
    keel::discard(::SetWindowTextW(m_impl->hwnd, wideTitle.data()));
}

void Win32PlatformWindow::SetWindowIcon(PixelRef pixels) noexcept {
    if (m_impl) {
        m_impl->ApplyIconPixels(pixels);
    }
}

void Win32PlatformWindow::Minimize() noexcept {
    if (m_impl && m_impl->hwnd) {
        keel::discard(::ShowWindow(m_impl->hwnd, SW_MINIMIZE));
    }
}

void Win32PlatformWindow::Maximize() noexcept {
    if (m_impl && m_impl->hwnd) {
        keel::discard(::ShowWindow(m_impl->hwnd, SW_MAXIMIZE));
    }
}

void Win32PlatformWindow::Restore() noexcept {
    if (m_impl && m_impl->hwnd) {
        keel::discard(::ShowWindow(m_impl->hwnd, SW_RESTORE));
    }
}

void Win32PlatformWindow::Focus() noexcept {
    if (m_impl && m_impl->hwnd) {
        if (::IsIconic(m_impl->hwnd) != FALSE) {
            keel::discard(::ShowWindow(m_impl->hwnd, SW_RESTORE));
        }
        keel::discard(::SetForegroundWindow(m_impl->hwnd));
        keel::discard(::BringWindowToTop(m_impl->hwnd));
        keel::discard(::SetFocus(m_impl->hwnd));
    }
}

void Win32PlatformWindow::AllowForegroundTransfer() noexcept {
    keel::discard(::AllowSetForegroundWindow(0xFFFFFFFFu));
}

void Win32PlatformWindow::RequestClose() noexcept {
    if (m_impl && m_impl->hwnd) {
        keel::discard(::PostMessageW(m_impl->hwnd, WM_CLOSE, 0, 0));
    }
}

bool Win32PlatformWindow::IsMaximized() const noexcept {
    if (!m_impl || !m_impl->hwnd) return false;
    return ::IsZoomed(m_impl->hwnd) != FALSE;
}

bool Win32PlatformWindow::IsFocused() const noexcept {
    return m_impl ? m_impl->focused : true;
}

bool Win32PlatformWindow::SupportsCustomTitleBar() const noexcept {
    return true;
}

bool Win32PlatformWindow::IsCustomTitleBar() const noexcept {
    return m_impl ? m_impl->customTitleBar : false;
}

bool Win32PlatformWindow::SetCustomTitleBar(bool enabled) noexcept {
    if (!m_impl || !m_impl->hwnd || m_impl->fullscreen) {
        return false;
    }
    if (m_impl->customTitleBar == enabled) {
        return true;
    }

    const bool isNormalPlacement = (::IsZoomed(m_impl->hwnd) == FALSE) && (::IsIconic(m_impl->hwnd) == FALSE);
    RECT prevClientRc{};
    POINT prevClientOrigin{0, 0};
    const bool havePrevRects = isNormalPlacement &&
        (::GetClientRect(m_impl->hwnd, &prevClientRc) != FALSE) &&
        (::ClientToScreen(m_impl->hwnd, &prevClientOrigin) != FALSE);

    m_impl->customTitleBar = enabled;
    m_impl->trackingClientLeave = false;
    m_impl->trackingNcLeave = false;
    m_impl->EnsureDwmLoaded();
    if (m_impl->dwmExtendFrameIntoClientArea) {
        const Win32DwmMargins margins{0, 0, 0, enabled ? 1 : 0};
        keel::discard(m_impl->dwmExtendFrameIntoClientArea(m_impl->hwnd, &margins));
    }

    if (havePrevRects) {
        const keel::i32 curClientW = keel::max(1, keel::as<keel::i32>(prevClientRc.right - prevClientRc.left));
        const keel::i32 curClientH = keel::max(1, keel::as<keel::i32>(prevClientRc.bottom - prevClientRc.top));
        const UINT dpi = QueryWindowDpi(m_impl->hwnd);
        const DWORD style = keel::as<DWORD>(::GetWindowLongPtrW(m_impl->hwnd, GWL_STYLE));
        const DWORD exStyle = keel::as<DWORD>(::GetWindowLongPtrW(m_impl->hwnd, GWL_EXSTYLE));

        RECT outerRc{
            prevClientOrigin.x,
            prevClientOrigin.y,
            prevClientOrigin.x + curClientW,
            prevClientOrigin.y + curClientH
        };
        if ((style & WS_POPUP) == 0u) {
            const LONG savedTop = outerRc.top;
            AdjustOuterRectForDpi(outerRc, style, exStyle, dpi);
            if (enabled) {
                outerRc.top = savedTop;
            }
        }
        keel::i32 targetX = keel::as<keel::i32>(outerRc.left);
        keel::i32 targetY = keel::as<keel::i32>(outerRc.top);
        keel::i32 newOuterW = keel::max(1, keel::as<keel::i32>(outerRc.right - outerRc.left));
        keel::i32 newOuterH = keel::max(1, keel::as<keel::i32>(outerRc.bottom - outerRc.top));

        keel::i32 minOuterW = 0;
        keel::i32 minOuterH = 0;
        ClientDpToOuterSize(
            m_impl->minWidth,
            m_impl->minHeight,
            dpi,
            m_impl->highDpi,
            enabled,
            false,
            style,
            exStyle,
            minOuterW,
            minOuterH
        );
        ClampWindowRectToMonitorWorkArea(
            m_impl->hwnd,
            minOuterW,
            minOuterH,
            targetX,
            targetY,
            newOuterW,
            newOuterH
        );
        keel::discard(::SetWindowPos(
            m_impl->hwnd,
            nullptr,
            targetX,
            targetY,
            newOuterW,
            newOuterH,
            SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE
        ));
    } else {
        keel::discard(::SetWindowPos(
            m_impl->hwnd,
            nullptr,
            0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
        ));
    }
    RECT clientRc{};
    if (::GetClientRect(m_impl->hwnd, &clientRc)) {
        const keel::i32 nw = keel::max(1, keel::as<keel::i32>(clientRc.right - clientRc.left));
        const keel::i32 nh = keel::max(1, keel::as<keel::i32>(clientRc.bottom - clientRc.top));
        if (nw != m_impl->width || nh != m_impl->height) {
            m_impl->width = nw;
            m_impl->height = nh;
            if (m_impl->callbacks.onResize) {
                m_impl->callbacks.onResize(nw, nh);
            }
        }
    }
    if (m_impl->ui) {
        m_impl->ui->InvalidateAll();
        m_impl->ui->RequestRepaint(2);
    }
    m_impl->RefreshVisibleFrameBorderPx();
    return true;
}

void Win32PlatformWindow::SetWindowCornerStyle(WindowCornerStyle style) noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    m_impl->EnsureDwmLoaded();
    if (!m_impl->dwmSetWindowAttribute) return;
    // DWMWA_WINDOW_CORNER_PREFERENCE = 33 (Windows 11+; safely ignored on Win10)
    DWORD pref = 0u; // DWMWCP_DEFAULT
    switch (style) {
        case WindowCornerStyle::Square:     pref = 1u; break; // DWMWCP_DONOTROUND
        case WindowCornerStyle::Round:      pref = 2u; break; // DWMWCP_ROUND
        case WindowCornerStyle::RoundSmall: pref = 3u; break; // DWMWCP_ROUNDSMALL
        case WindowCornerStyle::Auto:
        default:                            pref = 0u; break; // DWMWCP_DEFAULT
    }
    keel::discard(m_impl->dwmSetWindowAttribute(m_impl->hwnd, 33u, &pref, sizeof(pref)));
}

void Win32PlatformWindow::SetWindowBorderColor(keel::Optional<Color> color) noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    m_impl->EnsureDwmLoaded();
    if (!m_impl->dwmSetWindowAttribute) return;
    // DWMWA_BORDER_COLOR = 34 (Windows 11+; COLORREF 0x00BBGGRR, 0xFFFFFFFF = DWMWA_COLOR_DEFAULT, 0xFFFFFFFE = DWMWA_COLOR_NONE)
    if (color.has_value() && color->a == 0u) {
        DWORD ref = 0xFFFFFFFEu; // DWMWA_COLOR_NONE
        const HRESULT hr = m_impl->dwmSetWindowAttribute(m_impl->hwnd, 34u, &ref, sizeof(ref));
        m_impl->dwmBorderSuppressed = SUCCEEDED(hr);
        return;
    }
    DWORD ref = 0xFFFFFFFFu;
    if (color.has_value() && color->a > 0u) {
        ref = keel::as<DWORD>(color->r) |
              (keel::as<DWORD>(color->g) << 8u) |
              (keel::as<DWORD>(color->b) << 16u);
    }
    keel::discard(m_impl->dwmSetWindowAttribute(m_impl->hwnd, 34u, &ref, sizeof(ref)));
    m_impl->dwmBorderSuppressed = false;
    m_impl->RefreshVisibleFrameBorderPx();
}

void Win32PlatformWindow::StartSystemMove() noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    if (::GetCapture() == m_impl->hwnd) {
        ::ReleaseCapture();
    }
    m_impl->capturedButtons = 0u;
    keel::discard(::SendMessageW(m_impl->hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0));
    if (m_impl->ui) {
        m_impl->ui->ResetMouseButtonsAfterModalDialog();
    }
}

void Win32PlatformWindow::StartSystemResize(WindowHitRegion edge) noexcept {
    if (!m_impl || !m_impl->hwnd) return;
    WPARAM wmsz = 0;
    switch (edge) {
        case WindowHitRegion::ResizeLeft:        wmsz = WMSZ_LEFT; break;
        case WindowHitRegion::ResizeRight:       wmsz = WMSZ_RIGHT; break;
        case WindowHitRegion::ResizeTop:         wmsz = WMSZ_TOP; break;
        case WindowHitRegion::ResizeBottom:      wmsz = WMSZ_BOTTOM; break;
        case WindowHitRegion::ResizeTopLeft:     wmsz = WMSZ_TOPLEFT; break;
        case WindowHitRegion::ResizeTopRight:    wmsz = WMSZ_TOPRIGHT; break;
        case WindowHitRegion::ResizeBottomLeft:  wmsz = WMSZ_BOTTOMLEFT; break;
        case WindowHitRegion::ResizeBottomRight: wmsz = WMSZ_BOTTOMRIGHT; break;
        default: return;
    }
    if (::GetCapture() == m_impl->hwnd) {
        ::ReleaseCapture();
    }
    m_impl->capturedButtons = 0u;
    keel::discard(::SendMessageW(m_impl->hwnd, WM_SYSCOMMAND, SC_SIZE | wmsz, 0));
    if (m_impl->ui) {
        m_impl->ui->ResetMouseButtonsAfterModalDialog();
    }
}

bool Win32PlatformWindow::HasOuterResizeFrame() const noexcept {
    if (!m_impl || !m_impl->hwnd || !m_impl->customTitleBar || m_impl->fullscreen) {
        return false;
    }
    if (::IsZoomed(m_impl->hwnd) != FALSE) {
        return false;
    }
    const DWORD winStyle = keel::as<DWORD>(::GetWindowLongPtrW(m_impl->hwnd, GWL_STYLE));
    return ((winStyle & WS_POPUP) == 0u) && ((winStyle & WS_THICKFRAME) != 0u);
}

keel::f32 Win32PlatformWindow::GetTopFrameOverlapDp() const noexcept {
    if (!m_impl || !m_impl->hwnd || !m_impl->customTitleBar || m_impl->fullscreen) {
        return 0.0f;
    }
    if (::IsZoomed(m_impl->hwnd) != FALSE || m_impl->dwmBorderSuppressed || m_impl->visibleFrameBorderPx == 0u) {
        return 0.0f;
    }
    const DWORD winStyle = keel::as<DWORD>(::GetWindowLongPtrW(m_impl->hwnd, GWL_STYLE));
    if ((winStyle & WS_POPUP) != 0u) {
        return 0.0f;
    }
    const keel::f32 safeDpi = (m_impl->dpiScale > 0.1f) ? m_impl->dpiScale : 1.0f;
    return keel::as<keel::f32>(m_impl->visibleFrameBorderPx) / safeDpi;
}

bool Win32PlatformWindow::SupportsFileDialogs() const noexcept {
    return true;
}

FileDialogResult Win32PlatformWindow::ShowFileDialog(const FileDialogOptions& opts) {
    FileDialogResult result{};

    HWND owner = (m_impl && m_impl->hwnd) ? m_impl->hwnd : nullptr;
    if (m_impl) {
        if (m_impl->hwnd && ::GetCapture() == m_impl->hwnd) {
            ::ReleaseCapture();
        }
        m_impl->capturedButtons = 0u;
    }

    const HRESULT hrCom = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool needUninit = SUCCEEDED(hrCom);
    if (FAILED(hrCom) && hrCom != RPC_E_CHANGED_MODE) {
        result.supported = false;
        return result;
    }

    const bool isSave = (opts.kind == FileDialogKind::SaveFile);
    IFileDialog* dialog = nullptr;
    const HRESULT hrCreate = ::CoCreateInstance(
        isSave ? CLSID_FileSaveDialog : CLSID_FileOpenDialog,
        nullptr,
        CLSCTX_INPROC_SERVER,
        isSave ? IID_IFileSaveDialog : IID_IFileOpenDialog,
        reinterpret_cast<void**>(&dialog)
    );
    if (FAILED(hrCreate) || !dialog) {
        if (needUninit) ::CoUninitialize();
        result.supported = false;
        return result;
    }

    DWORD flags = 0u;
    if (SUCCEEDED(dialog->GetOptions(&flags))) {
        flags |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
        if (opts.kind == FileDialogKind::OpenFile || opts.kind == FileDialogKind::OpenFiles) {
            flags |= FOS_FILEMUSTEXIST;
        }
        if (opts.kind == FileDialogKind::OpenFiles) {
            flags |= FOS_ALLOWMULTISELECT;
        }
        if (opts.kind == FileDialogKind::SelectFolder) {
            flags |= FOS_PICKFOLDERS;
        }
        if (opts.kind == FileDialogKind::SaveFile) {
            flags |= FOS_OVERWRITEPROMPT;
        }
        keel::discard(dialog->SetOptions(flags));
    }

    if (!opts.title.empty()) {
        const keel::Array<wchar_t> wTitle = Utf8ToWideZ(opts.title);
        keel::discard(dialog->SetTitle(wTitle.data()));
    }

    if (!opts.defaultName.empty()) {
        const keel::Array<wchar_t> wName = Utf8ToWideZ(opts.defaultName);
        keel::discard(dialog->SetFileName(wName.data()));
    }

    if (!opts.defaultPath.empty()) {
        keel::Array<wchar_t> wDir = Utf8ToWideZ(opts.defaultPath);
        for (wchar_t& ch : wDir) {
            if (ch == L'/') ch = L'\\';
        }
        IShellItem* folderItem = nullptr;
        if (SUCCEEDED(::SHCreateItemFromParsingName(wDir.data(), nullptr, IID_PPV_ARGS(&folderItem))) && folderItem) {
            keel::discard(dialog->SetFolder(folderItem));
            folderItem->Release();
        }
    }

    // Populate extension filters for file dialogs (not applicable to folder pickers)
    keel::Array<keel::Array<wchar_t>> filterNameBufs;
    keel::Array<keel::Array<wchar_t>> filterSpecBufs;
    keel::Array<COMDLG_FILTERSPEC> filterSpecs;
    keel::String firstDefaultExt;
    if (opts.kind != FileDialogKind::SelectFolder && !opts.filters.empty()) {
        filterNameBufs.reserve(opts.filters.size());
        filterSpecBufs.reserve(opts.filters.size());
        filterSpecs.reserve(opts.filters.size());
        for (const FileDialogFilter& f : opts.filters) {
            if (f.pattern.empty()) continue;
            if (opts.kind == FileDialogKind::SaveFile && firstDefaultExt.empty()) {
                keel::usize sep = f.pattern.find(';');
                keel::StringRef firstTok = f.pattern.substr(0u, sep == keel::StringRef::npos ? f.pattern.size() : sep).trim();
                if (firstTok.size() > 2u && firstTok[0] == '*' && firstTok[1] == '.') {
                    firstTok = firstTok.substr(2u);
                    if (!firstTok.empty() && firstTok != "*") {
                        firstDefaultExt = keel::String::from(firstTok);
                    }
                }
            }
            filterNameBufs.push_back(Utf8ToWideZ(f.name.empty() ? f.pattern : f.name));
            filterSpecBufs.push_back(Utf8ToWideZ(f.pattern));
            filterSpecs.push_back(COMDLG_FILTERSPEC{
                .pszName = filterNameBufs.back().data(),
                .pszSpec = filterSpecBufs.back().data()
            });
        }
        if (!filterSpecs.empty()) {
            keel::discard(dialog->SetFileTypes(keel::as<UINT>(filterSpecs.size()), filterSpecs.data()));
            keel::discard(dialog->SetFileTypeIndex(1u));
            if (!firstDefaultExt.empty()) {
                const keel::Array<wchar_t> wExt = Utf8ToWideZ(firstDefaultExt.as_ref());
                keel::discard(dialog->SetDefaultExtension(wExt.data()));
            }
        }
    }

    const HRESULT hrShow = dialog->Show(owner);
    if (SUCCEEDED(hrShow)) {
        if (opts.kind == FileDialogKind::OpenFiles) {
            IFileOpenDialog* openDlg = nullptr;
            if (SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&openDlg))) && openDlg) {
                IShellItemArray* items = nullptr;
                if (SUCCEEDED(openDlg->GetResults(&items)) && items) {
                    DWORD count = 0u;
                    keel::discard(items->GetCount(&count));
                    result.paths.reserve(count);
                    for (DWORD i = 0u; i < count; ++i) {
                        IShellItem* item = nullptr;
                        if (SUCCEEDED(items->GetItemAt(i, &item)) && item) {
                            PWSTR wPath = nullptr;
                            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wPath)) && wPath) {
                                result.paths.push_back(WideToUtf8(wPath));
                                ::CoTaskMemFree(wPath);
                            }
                            item->Release();
                        }
                    }
                    items->Release();
                }
                openDlg->Release();
            }
        } else {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item) {
                PWSTR wPath = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &wPath)) && wPath) {
                    result.paths.push_back(WideToUtf8(wPath));
                    ::CoTaskMemFree(wPath);
                }
                item->Release();
            }
        }
        result.accepted = !result.paths.empty();
    }

    dialog->Release();
    if (needUninit) {
        ::CoUninitialize();
    }
    return result;
}

MessageBoxChoice Win32PlatformWindow::ShowMessageBox(const MessageBoxOptions& opts) {
    HWND owner = (m_impl && m_impl->hwnd) ? m_impl->hwnd : nullptr;
    if (m_impl) {
        if (m_impl->hwnd && ::GetCapture() == m_impl->hwnd) {
            ::ReleaseCapture();
        }
        m_impl->capturedButtons = 0u;
    }

    UINT flags = 0u;
    switch (opts.buttons) {
        case MessageBoxButtons::Ok:          flags |= MB_OK; break;
        case MessageBoxButtons::OkCancel:    flags |= MB_OKCANCEL; break;
        case MessageBoxButtons::YesNo:       flags |= MB_YESNO; break;
        case MessageBoxButtons::YesNoCancel: flags |= MB_YESNOCANCEL; break;
    }
    switch (opts.icon) {
        case MessageBoxIcon::Info:     flags |= MB_ICONINFORMATION; break;
        case MessageBoxIcon::Warning:  flags |= MB_ICONWARNING; break;
        case MessageBoxIcon::Error:    flags |= MB_ICONERROR; break;
        case MessageBoxIcon::Question: flags |= MB_ICONQUESTION; break;
    }

    const keel::Array<wchar_t> wTitle = Utf8ToWideZ(opts.title.empty() ? keel::StringRef("Message") : opts.title);
    const keel::Array<wchar_t> wMsg = Utf8ToWideZ(opts.message);
    const keel::i32 rc = ::MessageBoxW(owner, wMsg.data(), wTitle.data(), flags);
    switch (rc) {
        case IDOK:     return MessageBoxChoice::Ok;
        case IDYES:    return MessageBoxChoice::Yes;
        case IDNO:     return MessageBoxChoice::No;
        case IDCANCEL:
        default:       return MessageBoxChoice::Cancel;
    }
}

bool Win32PlatformWindow::SupportsMultiWindow() const noexcept {
    return true;
}

bool Win32PlatformWindow::SupportsWindowClose() const noexcept {
    return true;
}

bool Win32PlatformWindow::SupportsFileManagerReveal() const noexcept {
    return true;
}

bool Win32PlatformWindow::RevealInFileManager(keel::StringRef path, bool selectItem) const noexcept {
    if (path.empty()) {
        return false;
    }
    keel::Array<wchar_t> wPath = Utf8ToWideZ(path);
    for (keel::usize i = 0u; i < wPath.size(); ++i) {
        if (wPath[i] == L'/') {
            wPath[i] = L'\\';
        }
    }
    if (selectItem) {
        const HRESULT hrCo = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        PIDLIST_ABSOLUTE pidl = ::ILCreateFromPathW(wPath.data());
        bool revealed = false;
        if (pidl != nullptr) {
            const HRESULT hr = ::SHOpenFolderAndSelectItems(pidl, 0u, nullptr, 0u);
            ::ILFree(pidl);
            revealed = SUCCEEDED(hr);
        }
        if (SUCCEEDED(hrCo)) {
            ::CoUninitialize();
        }
        return revealed;
    }
    const HINSTANCE hInst = ::ShellExecuteW(nullptr, L"open", wPath.data(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<keel::isize>(hInst) > 32;
}

keel::StringRef Win32PlatformWindow::GetPlatformName() const noexcept {
    return "Win32 (WGL + OpenGL 3.3 Core)";
}

} // namespace guikit::native

#else // Non-Windows stub

namespace guikit::native {

struct Win32PlatformWindow::Impl {};

Win32PlatformWindow::Win32PlatformWindow() noexcept = default;
Win32PlatformWindow::~Win32PlatformWindow() = default;
bool Win32PlatformWindow::IsRuntimeAvailable() noexcept { return false; }
bool Win32PlatformWindow::Create(const PlatformWindowDesc&, Context&, WindowHostCallbacks) { return false; }
void Win32PlatformWindow::Destroy() noexcept {}
bool Win32PlatformWindow::PumpEvents(Context&, bool, keel::i32) { return false; }
void Win32PlatformWindow::WakeUp() noexcept {}
bool Win32PlatformWindow::MakeContextCurrent() noexcept { return false; }
void Win32PlatformWindow::SwapBuffers() noexcept {}
void Win32PlatformWindow::WaitForVBlank() noexcept {}
GlProcAddressFn Win32PlatformWindow::GetGlProcAddressFn() const noexcept { return nullptr; }
keel::i32 Win32PlatformWindow::GetFramebufferWidth() const noexcept { return 0; }
keel::i32 Win32PlatformWindow::GetFramebufferHeight() const noexcept { return 0; }
keel::f32 Win32PlatformWindow::GetDpiScale() const noexcept { return 1.0f; }
keel::f32 Win32PlatformWindow::GetDisplayPixelsPerMm() const noexcept { return 96.0f / 25.4f; }
bool Win32PlatformWindow::IsMinimized() const noexcept { return false; }
bool Win32PlatformWindow::IsLiveResizeFrame() const noexcept { return false; }
bool Win32PlatformWindow::IsVsyncEnabled() const noexcept { return true; }
void Win32PlatformWindow::SetVsyncEnabled(bool) noexcept {}
void Win32PlatformWindow::SetCursor(CursorType) noexcept {}
void Win32PlatformWindow::SetTextInputActive(bool, Rect) noexcept {}
void Win32PlatformWindow::OpenUrl(keel::StringRef) const noexcept {}
void Win32PlatformWindow::SetTitle(keel::StringRef) noexcept {}
void Win32PlatformWindow::SetWindowIcon(PixelRef) noexcept {}
void Win32PlatformWindow::Minimize() noexcept {}
void Win32PlatformWindow::Maximize() noexcept {}
void Win32PlatformWindow::Restore() noexcept {}
void Win32PlatformWindow::Focus() noexcept {}
void Win32PlatformWindow::AllowForegroundTransfer() noexcept {}
void Win32PlatformWindow::RequestClose() noexcept {}
bool Win32PlatformWindow::IsMaximized() const noexcept { return false; }
bool Win32PlatformWindow::IsFocused() const noexcept { return true; }
bool Win32PlatformWindow::SupportsCustomTitleBar() const noexcept { return false; }
bool Win32PlatformWindow::IsCustomTitleBar() const noexcept { return false; }
bool Win32PlatformWindow::SetCustomTitleBar(bool) noexcept { return false; }
void Win32PlatformWindow::SetWindowCornerStyle(WindowCornerStyle) noexcept {}
void Win32PlatformWindow::SetWindowBorderColor(keel::Optional<Color>) noexcept {}
void Win32PlatformWindow::StartSystemMove() noexcept {}
void Win32PlatformWindow::StartSystemResize(WindowHitRegion) noexcept {}
bool Win32PlatformWindow::SupportsMultiWindow() const noexcept { return false; }
bool Win32PlatformWindow::SupportsWindowClose() const noexcept { return false; }
bool Win32PlatformWindow::HasOuterResizeFrame() const noexcept { return false; }
keel::f32 Win32PlatformWindow::GetTopFrameOverlapDp() const noexcept { return 0.0f; }
bool Win32PlatformWindow::SupportsFileDialogs() const noexcept { return false; }
FileDialogResult Win32PlatformWindow::ShowFileDialog(const FileDialogOptions&) { return {.accepted = false, .supported = false, .paths = {}}; }
MessageBoxChoice Win32PlatformWindow::ShowMessageBox(const MessageBoxOptions&) { return MessageBoxChoice::Cancel; }
bool Win32PlatformWindow::SupportsFileManagerReveal() const noexcept { return false; }
bool Win32PlatformWindow::RevealInFileManager(keel::StringRef, bool) const noexcept { return false; }
keel::StringRef Win32PlatformWindow::GetPlatformName() const noexcept { return "Win32 (Unavailable)"; }

} // namespace guikit::native

#endif
