#include "guikit/native.hpp"
#include "guikit/backend/vector_backend.hpp"
#include "guikit/core/assets.hpp"
#include "../src/guikit/native/android_keymap.hpp"
#include "../src/guikit/native/image_mipmap.hpp"
#include "../src/guikit/native/scancode_keymap.hpp"
#include "keel/keel.h"
#include "keel/math.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "../src/guikit/native/linux/linux_keymap.hpp"
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef DrawText
#undef DrawText
#endif
#endif

static keel::i32 g_failures = 0;

#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            keel::eprintln("[FAIL] {} ({}:{})", #cond, __FILE__, __LINE__);          \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

int main() {
    using namespace guikit;
    using namespace guikit::native;

    keel::println("[RUN] Testing GuiKit Native backend module...");

    // 1. Compile-time capability probes
    CHECK(IsPlatformCompiled(NativePlatform::Headless));
    CHECK(IsRendererCompiled(NativeRenderer::Null));
    CHECK(IsRendererCompiled(NativeRenderer::OpenGLES3));
    CHECK(!GetBackendSummary().empty());
    static_assert(scancode_detail::MapPcSet1PrintableScanCode(0x2Eu) == Key::C);
    static_assert(scancode_detail::MapPcSet1PrintableScanCode(0x1Fu) == Key::S);
    static_assert(scancode_detail::MapPcSet1PrintableScanCode(0x35u) == Key::Slash);
    static_assert(scancode_detail::MapPcSet1PrintableScanCode(0x1Au) == Key::LeftBracket);
    static_assert(android_detail::MapAndroidKeyCode(android_detail::kKeycodeBack) == Key::Escape);
    static_assert(android_detail::MapAndroidKeyCode(android_detail::kKeycodeA + 2) == Key::C);
    static_assert(android_detail::MapAndroidKeyCode(android_detail::kKeycode0 + 7) == Key::Digit7);
    static_assert(android_detail::MapAndroidKeyCode(android_detail::kKeycodeDel) == Key::Backspace);
    static_assert(android_detail::MapAndroidKeyCode(android_detail::kKeycodeForwardDel) == Key::Delete);
#if defined(__ANDROID__)
    CHECK(IsPlatformCompiled(NativePlatform::Android));
#else
    CHECK(!IsPlatformCompiled(NativePlatform::Android));
    CHECK(CreateAndroidPlatformWindow() == nullptr);
#endif
#if defined(__EMSCRIPTEN__)
    CHECK(IsPlatformCompiled(NativePlatform::Emscripten));
#else
    CHECK(!IsPlatformCompiled(NativePlatform::Emscripten));
    CHECK(CreateEmscriptenPlatformWindow() == nullptr);
#endif
#if defined(__linux__) && !defined(__ANDROID__)
    CHECK(IsPlatformCompiled(NativePlatform::X11));
    CHECK(IsPlatformCompiled(NativePlatform::Wayland));
    CHECK(CreateX11PlatformWindow() != nullptr);
    CHECK(CreateWaylandPlatformWindow() != nullptr);
    {
        // Verify physical evdev scancode mapping on Russian / non-Latin XKB layouts (`xkbKeycode = evdev + 8`)
        using guikit::native::linux_detail::MapLinuxKey;
        CHECK(MapLinuxKey(46u + 8u, 0x06D3u) == Key::C);           // Physical C + XK_Cyrillic_es ('с') -> Key::C
        CHECK(MapLinuxKey(31u + 8u, 0x06D9u) == Key::S);           // Physical S + XK_Cyrillic_yeru ('ы') -> Key::S
        CHECK(MapLinuxKey(37u + 8u, 0x06CCu) == Key::K);           // Physical K + XK_Cyrillic_el ('л') -> Key::K
        CHECK(MapLinuxKey(44u + 8u, 0x06D1u) == Key::Z);           // Physical Z + XK_Cyrillic_ya ('я') -> Key::Z
        CHECK(MapLinuxKey(53u + 8u, keel::as<keel::u32>('.')) == Key::Slash); // Physical Slash + Russian '.' -> Key::Slash
        CHECK(MapLinuxKey(26u + 8u, 0x06C8u) == Key::LeftBracket); // Physical '[' + XK_Cyrillic_ha ('х') -> Key::LeftBracket
        CHECK(MapLinuxKey(58u + 8u, 0xFF1Bu) == Key::Escape);      // XKB CapsLock -> Escape remap still honored!
    }
#endif
#if defined(_WIN32)
    {
        const HMODULE exeMod = ::GetModuleHandleW(nullptr);
        CHECK(exeMod != nullptr);
        const auto* nvOpt = reinterpret_cast<const keel::u32*>(::GetProcAddress(exeMod, "NvOptimusEnablement"));
        const auto* amdOpt = reinterpret_cast<const keel::i32*>(
            ::GetProcAddress(exeMod, "AmdPowerXpressRequestHighPerformance")
        );
        CHECK(nvOpt != nullptr && *nvOpt == 0u);
        CHECK(amdOpt != nullptr && *amdOpt == 0);
    }
#endif

    // 2. GlEs3Canvas handles null procLoader gracefully without crashing
    {
        GlEs3Canvas uninitCanvas(nullptr, false);
        CHECK(!uninitCanvas.IsInitialized());
        CHECK(!uninitCanvas.UsesCpuFramebuffer());
        CHECK(!uninitCanvas.SupportsBackdropBlur());
        uninitCanvas.Begin(640, 480, 1.0f);
        uninitCanvas.Clear(Color(10, 14, 20));
        uninitCanvas.DrawRect(Rect(0, 0, 100, 50), Color(255, 0, 0));
        uninitCanvas.DrawRoundRect(Rect(10, 10, 80, 30), 6.0f, Color(0, 128, 255), Color(255, 255, 255), 1.0f);
        uninitCanvas.DrawGlassRect(Rect(20, 20, 120, 60), 10.0f, GlassParams{
            .tint = Color(30, 41, 59, 120),
            .borderColor = Color(255, 255, 255, 80)
        });
        uninitCanvas.DrawLine({0, 0}, {50, 50}, Color(255, 255, 255), 2.0f);
        uninitCanvas.End();
    }

    // 2.5. Built-in keel::imagefile decoder in guikit::core (InspectImageFromMemory + DecodeImageFromMemory)
    {
        RegisterNativePlatform();
        const auto iconAsset = Assets::Find("assets/guikit-icon-inter850-1024.png");
        CHECK(iconAsset.has_value() && !iconAsset->Empty());
        if (iconAsset && !iconAsset->Empty()) {
            keel::u32 pw = 0u;
            keel::u32 ph = 0u;
            CHECK(InspectImageFromMemory(iconAsset->Bytes(), pw, ph));
            CHECK(pw == 1024u && ph == 1024u);

            keel::u32 w = 0u;
            keel::u32 h = 0u;
            keel::Array<keel::u32> rgba;
            CHECK(DecodeImageFromMemory(iconAsset->Bytes(), w, h, rgba));
            CHECK(w == 1024u && h == 1024u);
            CHECK(rgba.size() == 1024u * 1024u);
            keel::u32 nonZero = 0u;
            for (keel::usize i = 0u; i < rgba.size(); i += 257u) {
                if ((rgba[i] >> 24) > 0u) ++nonZero;
            }
            CHECK(nonZero > 100u);
        }
    }

    // 3. Live native platform window + OpenGL ES3 / GL3.3 Core smoke test when a display runtime is available
    const bool hasLiveRuntime =
        WaylandPlatformWindow::IsRuntimeAvailable() ||
        X11PlatformWindow::IsRuntimeAvailable() ||
        Win32PlatformWindow::IsRuntimeAvailable();
    if (hasLiveRuntime) {
        auto nativeWin = CreateNativePlatformWindow(NativePlatform::Auto);
        CHECK(nativeWin != nullptr);
        if (nativeWin) {
            keel::println("  -> Live native runtime detected ({}); verifying GlEs3Canvas shader compile & full UI frame...",
                          nativeWin->GetPlatformName());
        }

        Context ui;
        PlatformWindowDesc desc{};
        desc.title = "GuiKit Native GPU Test";
        desc.width = 400;
        desc.height = 300;
        desc.vsync = false;
#if defined(_WIN32)
        desc.graphicsApi = GraphicsApi::OpenGL3;
#else
        desc.graphicsApi = GraphicsApi::OpenGLES3;
#endif

        if (nativeWin && nativeWin->Create(desc, ui, {})) {
            CHECK(nativeWin->MakeContextCurrent());
            CHECK(nativeWin->GetGlProcAddressFn() != nullptr);

            // Verify HiDPI logical `dp` vs physical framebuffer contract & CSD client-size invariance
            const keel::f32 liveDpi = nativeWin->GetDpiScale();
            CHECK(liveDpi >= 0.5f);
            CHECK(nativeWin->GetLogicalWidth() == 400);
            CHECK(nativeWin->GetLogicalHeight() == 300);
            CHECK(keel::abs(nativeWin->GetFramebufferWidth() - keel::round_i32(400.0f * liveDpi)) <= 1);
            CHECK(keel::abs(nativeWin->GetFramebufferHeight() - keel::round_i32(300.0f * liveDpi)) <= 1);
            if (nativeWin->SupportsCustomTitleBar()) {
                const keel::i32 fbWBefore = nativeWin->GetFramebufferWidth();
                const keel::i32 fbHBefore = nativeWin->GetFramebufferHeight();
                if (nativeWin->SupportsServerTitleBar()) {
                    for (keel::i32 cycle = 0; cycle < 3; ++cycle) {
                        CHECK(nativeWin->SetCustomTitleBar(true));
                        CHECK(nativeWin->IsCustomTitleBar());
                        CHECK(nativeWin->GetLogicalWidth() == 400);
                        CHECK(nativeWin->GetLogicalHeight() == 300);
                        CHECK(nativeWin->GetFramebufferWidth() == fbWBefore);
                        CHECK(nativeWin->GetFramebufferHeight() == fbHBefore);
#if defined(GUIKIT_NATIVE_HAS_WIN32)
                        CHECK(nativeWin->HasOuterResizeFrame());
                        if (cycle == 0) {
                            struct WinSearch {
                                HWND found{nullptr};
                            } search{};
                            ::EnumThreadWindows(
                                ::GetCurrentThreadId(),
                                [](HWND hwnd, LPARAM lp) -> BOOL {
                                    wchar_t cls[64]{};
                                    if (::GetClassNameW(hwnd, cls, 64) > 0 &&
                                        ::lstrcmpW(cls, L"GuiKitNativeWin32WindowClass") == 0) {
                                        reinterpret_cast<WinSearch*>(lp)->found = hwnd;
                                        return FALSE;
                                    }
                                    return TRUE;
                                },
                                reinterpret_cast<LPARAM>(&search)
                            );
                            CHECK(search.found != nullptr);
                            if (search.found != nullptr) {
                                using PfnDwmGetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
                                HMODULE dwmMod = ::GetModuleHandleW(L"dwmapi.dll");
                                if (!dwmMod) {
                                    dwmMod = ::LoadLibraryW(L"dwmapi.dll");
                                }
                                auto dwmGetAttr = dwmMod
                                    ? reinterpret_cast<PfnDwmGetWindowAttribute>(
                                          reinterpret_cast<void*>(::GetProcAddress(dwmMod, "DwmGetWindowAttribute"))
                                      )
                                    : nullptr;
                                if (dwmGetAttr != nullptr) {
                                    RECT efb{};
                                    UINT borderThick = 0u;
                                    const HRESULT hrEfb = dwmGetAttr(search.found, 9u, &efb, sizeof(efb));
                                    const HRESULT hrBt = dwmGetAttr(search.found, 37u, &borderThick, sizeof(borderThick));
                                    if (SUCCEEDED(hrEfb) && SUCCEEDED(hrBt)) {
                                        RECT cr{};
                                        POINT pt{0, 0};
                                        CHECK(::GetClientRect(search.found, &cr) != FALSE);
                                        CHECK(::ClientToScreen(search.found, &pt) != FALSE);
                                        const LONG clientL = pt.x;
                                        const LONG clientR = pt.x + cr.right;
                                        const LONG clientB = pt.y + cr.bottom;
                                        const LONG bt = keel::as<LONG>(borderThick);
                                        CHECK(clientL >= efb.left + bt);
                                        CHECK(clientR <= efb.right - bt);
                                        CHECK(clientB <= efb.bottom - bt);
                                        CHECK(keel::abs(
                                            nativeWin->GetTopFrameOverlapDp() * nativeWin->GetDpiScale() -
                                            keel::as<keel::f32>(borderThick)
                                        ) < 0.05f);
                                    }
                                }
                            }
                            // Win11 DWMWA_COLOR_NONE border suppression zeros GetTopFrameOverlapDp()
                            nativeWin->SetWindowBorderColor(Color::Transparent());
                            CHECK(nativeWin->GetTopFrameOverlapDp() == 0.0f);
                            nativeWin->SetWindowBorderColor(keel::kNullOpt);
                        }
#endif

                        CHECK(nativeWin->SetCustomTitleBar(false));
                        CHECK(!nativeWin->IsCustomTitleBar());
                        CHECK(!nativeWin->HasOuterResizeFrame());
                        CHECK(nativeWin->GetTopFrameOverlapDp() == 0.0f);
                        CHECK(nativeWin->GetLogicalWidth() == 400);
                        CHECK(nativeWin->GetLogicalHeight() == 300);
                        CHECK(nativeWin->GetFramebufferWidth() == fbWBefore);
                        CHECK(nativeWin->GetFramebufferHeight() == fbHBefore);
                    }
                } else {
                    // CSD-only Wayland compositor (e.g. GNOME Mutter without zxdg_decoration_manager_v1):
                    // CSD is mandatory; SetCustomTitleBar(false) must cleanly refuse without mutating geometry.
                    CHECK(nativeWin->IsCustomTitleBar());
                    CHECK(nativeWin->SetCustomTitleBar(true));
                    CHECK(nativeWin->IsCustomTitleBar());
                    CHECK(!nativeWin->SetCustomTitleBar(false));
                    CHECK(nativeWin->IsCustomTitleBar());
                    CHECK(nativeWin->GetLogicalWidth() == 400);
                    CHECK(nativeWin->GetLogicalHeight() == 300);
                    CHECK(nativeWin->GetFramebufferWidth() == fbWBefore);
                    CHECK(nativeWin->GetFramebufferHeight() == fbHBefore);
                }
            }

            GlEs3Canvas glCanvas(nativeWin->GetGlProcAddressFn(), true);
            CHECK(glCanvas.IsInitialized());
            CHECK(!glCanvas.GetGlVersionString().empty());
            keel::println("     GL Version:  {}", glCanvas.GetGlVersionString());
            keel::println("     GL Renderer: {}", glCanvas.GetGlRendererString());
            keel::println("     Text Engine: {}", glCanvas.GetTextEngineName());
            keel::println("     Surface:     MSAA {}x, Stencil {} bits", glCanvas.GetMsaaSamples(), glCanvas.GetStencilBits());
            CHECK(glCanvas.GetStencilBits() >= 8);

            // Verify system clipboard round-trip (owned by this window)
            ui.SetClipboardText("GuiKit Native UTF-8 ✓");
            CHECK(ui.GetClipboardText() == "GuiKit Native UTF-8 ✓");

#if defined(GUIKIT_NATIVE_HAS_WIN32)
            // Verify Win32 CF_HDROP + Preferred DropEffect file clipboard round-trip
            // coexists orthogonally with CF_UNICODETEXT in both directions.
            {
                keel::String clipPaths[2] = {
                    keel::String::from("C:/tmp/alpha.txt"),
                    keel::String::from("C:/tmp/folder_b")
                };
                ui.SetClipboardFiles(FileClipboardOp::Copy, keel::ArrayRef<keel::String>(clipPaths, 2u));
                CHECK(ui.GetClipboardText() == "GuiKit Native UTF-8 ✓");
                const FileClipboardData gotCopy = ui.GetClipboardFiles();
                CHECK(gotCopy.op == FileClipboardOp::Copy);
                CHECK(gotCopy.paths.size() == 2u);
                if (gotCopy.paths.size() == 2u) {
                    CHECK(gotCopy.paths[0u] == "C:/tmp/alpha.txt");
                    CHECK(gotCopy.paths[1u] == "C:/tmp/folder_b");
                }
                // Sequence-number cached reads stay identical across repeated queries
                CHECK(gotCopy.Equals(ui.GetClipboardFiles()));
                CHECK(gotCopy.Equals(ui.GetClipboardFiles()));

                ui.SetClipboardFile(FileClipboardOp::Cut, "C:/tmp/cut_me.m");
                ui.SetClipboardText("Preserved after file cut");
                CHECK(ui.GetClipboardText() == "Preserved after file cut");
                const FileClipboardData gotCut = ui.GetClipboardFiles();
                CHECK(gotCut.op == FileClipboardOp::Cut);
                CHECK(gotCut.paths.size() == 1u);
                if (!gotCut.paths.empty()) {
                    CHECK(gotCut.paths[0u] == "C:/tmp/cut_me.m");
                }
                ui.ClearClipboardFiles();
                CHECK(!ui.HasClipboardFiles());
                CHECK(ui.GetClipboardText() == "Preserved after file cut");
            }
#endif

            // Measure text & render full immediate-mode UI frame + custom path + pixels + image + GPU shader pass
            const Vec2 tm = glCanvas.MeasureText("Hello ES3", 16.0f);
            CHECK(tm.x > 20.0f && tm.y > 10.0f);
            {
                const Vec2 regNarrow = glCanvas.MeasureText("iiii", 16.0f);
                const ICanvas::ScopedDefaultFont monoScope(&glCanvas, FontStyle::Monospace);
                const Vec2 monoNarrow = glCanvas.MeasureText("iiii", 16.0f);
                const Vec2 monoWide = glCanvas.MeasureText("WWWW", 16.0f);
                CHECK(monoNarrow.x > regNarrow.x);
                CHECK(keel::abs(monoWide.x - monoNarrow.x) < 0.05f);
            }
            CHECK(glCanvas.SupportsGpuShaders());
            CHECK(glCanvas.SupportsBackdropBlur());

            const Vec2 iconSize = glCanvas.GetImageSize("assets/guikit-icon-inter850-1024.png");
            CHECK(keel::abs(iconSize.x - 1024.0f) < 0.5f && keel::abs(iconSize.y - 1024.0f) < 0.5f);

            keel::Array<keel::u32> samplePixels(16u * 16u, 0xFF38BDF8u);
            keel::Array<keel::f32> gpuField(32u * 64u, 0.5f);
            keel::Array<keel::u32> gpuLut(256u, 0xFF22D3EEu);

            static constexpr keel::StringRef kTestPassFrag = R"(
#ifdef GL_ES
precision highp float;
#endif
varying vec2 v_uv;
uniform vec2 u_GridDims;
uniform vec3 u_BgColor;
uniform vec4 u_Params[8];
uniform sampler2D u_DataTex;
uniform sampler2D u_LutTex;
void main() {
    vec4 d = texture2D(u_DataTex, v_uv);
    float val = (d.r * 65280.0 + d.g * 255.0) / 65535.0;
    vec4 col = texture2D(u_LutTex, vec2(clamp(val + u_Params[0].x, 0.0, 1.0), 0.5));
    gl_FragColor = vec4(mix(u_BgColor, col.rgb, 0.8), 1.0);
}
)";

            VectorPath poly;
            poly.MoveTo({20.0f, 20.0f});
            poly.LineTo({60.0f, 20.0f});
            poly.CubicTo({70.0f, 35.0f}, {70.0f, 55.0f}, {50.0f, 65.0f});
            poly.LineTo({20.0f, 60.0f});
            poly.Close();

            // Concentric EvenOdd polygon with interior island hole (exercises GPU Stencil-then-Cover)
            VectorPath donut;
            const Vec2 outerRing[4] = {{80.0f, 20.0f}, {140.0f, 20.0f}, {140.0f, 80.0f}, {80.0f, 80.0f}};
            const Vec2 innerHole[4] = {{95.0f, 35.0f}, {125.0f, 35.0f}, {125.0f, 65.0f}, {95.0f, 65.0f}};
            donut.AddClosedRing({outerRing, 4u});
            donut.AddClosedRing({innerHole, 4u});

            ui.SetDirtyRectEnabled(false);
            for (keel::i32 f = 0; f < 2; ++f) {
                ui.BeginFrame({400.0f, 300.0f}, 1.0f);
                if (auto col = guikit::Column(ui, {.gap = 8.0f, .padding = Padding::All(16.0f)})) {
                    guikit::Heading(ui, {.label = "Native ES3 Smoke Test"});
                    keel::discard(guikit::Button(ui, {.text = "Click Me", .variant = UiVariant::Primary}));
                    guikit::Tag(ui, "ES3 OK", {.variant = UiVariant::Success});
                }
                ui.EndFrame(glCanvas);

                glCanvas.Begin(400, 300, 1.0f);
                CHECK(!glCanvas.HasActiveGpuPasses());

                ICanvas::GpuShaderPassDesc pass{};
                pass.widgetId = 42u;
                pass.shader = {.shaderId = "test.native.pass.v1", .glslEs2 = kTestPassFrag};
                pass.plotRect = Rect(160.0f, 120.0f, 180.0f, 120.0f);
                pass.bgColor = Color(8, 12, 20, 255);
                pass.dataField = {gpuField, 32u, 64u};
                pass.fullGeneration = 1u;
                pass.sliceGeneration = keel::as<keel::u64>(f + 1);
                pass.headRow = keel::as<keel::u32>(f);
                pass.dataNormOffset = 0.0f;
                pass.dataNormScale = 1.0f;
                pass.colormapId = 0u;
                pass.lutAbgr256 = gpuLut;
                pass.params[0] = {0.1f, 0.0f, 0.0f, 0.0f};
                CHECK(glCanvas.DrawGpuShaderPass(pass, true));
                CHECK(glCanvas.HasActiveGpuPasses());

                glCanvas.DrawPath(poly, PathPaint{
                    .fillColor = Color(56, 189, 248, 200),
                    .strokeColor = Color(255, 255, 255, 255),
                    .strokeWidthPx = 1.5f,
                    .renderFill = true,
                    .renderStroke = true,
                    .dashed = true,
                    .dashOnPx = 6.0f,
                    .dashOffPx = 4.0f
                });
                glCanvas.DrawPath(donut, PathPaint{
                    .fillColor = Color(34, 197, 94, 220),
                    .strokeColor = Color(255, 255, 255, 255),
                    .strokeWidthPx = 1.5f,
                    .fillRule = FillRule::EvenOdd,
                    .renderFill = true,
                    .renderStroke = true
                });
                // Analytical GPU SDF arcs (270 deg rounded knob arc, flat-cap arc, full 360 deg ring) + Gaussian shadow
                glCanvas.DrawShadow(Rect(210.0f, 16.0f, 170.0f, 68.0f), 10.0f, 16.0f, {0.0f, 5.0f}, Color(0, 0, 0, 110));
                glCanvas.DrawArc({240.0f, 50.0f}, 24.0f, -1.25f * keel::kPiF, 0.25f * keel::kPiF, Color(59, 130, 246, 255), 4.0f, true);
                glCanvas.DrawArc({300.0f, 50.0f}, 22.0f, -0.75f * keel::kPiF, 0.0f, Color(245, 158, 11, 220), 3.0f, false);
                glCanvas.DrawArc({355.0f, 50.0f}, 18.0f, 0.0f, keel::kTauF, Color(148, 163, 184, 200), 2.0f, false);
                glCanvas.DrawTextStyled("Vertical -90", {20.0f, 200.0f}, 14.0f, Color(255, 255, 255), FontStyle::Bold, -90.0f);

                // Verify production text rendering settings (LCD RGB/BGR, Grayscale, contrast, stemDarkening, gamma)
                TextRenderSettings trs{};
                trs.smoothing = FontSmoothing::SubpixelRGB;
                trs.hinting = FontHinting::Light;
                trs.gammaCorrectBlending = true;
                trs.contrast = 1.35f;
                trs.stemDarkening = 0.25f;
                glCanvas.SetTextRenderSettings(trs);
                glCanvas.DrawTextStyled("Subpixel RGB + Contrast + Gamma", {20.0f, 220.0f}, 13.0f, Color(248, 250, 252), FontStyle::Regular, 0.0f);

                trs.smoothing = FontSmoothing::SubpixelBGR;
                trs.contrast = 0.85f;
                trs.stemDarkening = 0.40f;
                glCanvas.SetTextRenderSettings(trs);
                glCanvas.DrawTextStyled("Subpixel BGR + Stem Darkening", {20.0f, 240.0f}, 13.0f, Color(15, 23, 42), FontStyle::Monospace, 0.0f);

                trs.smoothing = FontSmoothing::Grayscale;
                trs.gammaCorrectBlending = false;
                trs.contrast = 1.0f;
                trs.stemDarkening = 0.15f;
                glCanvas.SetTextRenderSettings(trs);
                glCanvas.DrawTextStyled("Grayscale Linear", {20.0f, 260.0f}, 13.0f, Color(220, 230, 240), FontStyle::Italic, 0.0f);

                CHECK(glCanvas.DrawImage("assets/guikit-icon-inter850-1024.png", Rect(20.0f, 100.0f, 48.0f, 48.0f), 8.0f, 255));
                CHECK(glCanvas.DrawImageMask("assets/guikit-icon-inter850-1024.png", Rect(72.0f, 100.0f, 24.0f, 24.0f), Color(25, 35, 55, 255)));
                CHECK(glCanvas.DrawPixels({samplePixels, 16u, 16u}, Rect(100.0f, 100.0f, 48.0f, 48.0f), 6.0f, 255));

                // Exercise GPU Dual-Kawase backdrop blur + refractive Glass SDF shader (first frame blit + second frame FBO fast path)
                glCanvas.DrawGlassRect(Rect(40.0f, 36.0f, 160.0f, 96.0f), 14.0f, GlassParams{
                    .tint = Color(24, 34, 52, 118),
                    .blurRadius = 14.0f,
                    .refraction = 0.36f,
                    .dispersion = 0.22f,
                    .rimLight = 0.48f,
                    .saturation = 1.22f,
                    .frost = 0.72f,
                    .borderWidth = 1.0f,
                    .borderColor = Color(255, 255, 255, 72),
                    .rimColor = Color(255, 255, 255, 255)
                });
                // Second stacked glass overlay (glass-on-glass dirty-rect recapture) with gradient tint & border
                glCanvas.DrawGlassRect(Rect(110.0f, 70.0f, 120.0f, 68.0f), 12.0f, GlassParams{
                    .tint = Color(37, 99, 235, 176),
                    .blurRadius = 18.0f,
                    .refraction = 0.26f,
                    .dispersion = 0.14f,
                    .rimLight = 0.42f,
                    .saturation = 1.16f,
                    .frost = 0.86f,
                    .borderWidth = 1.0f,
                    .borderColor = Color(255, 255, 255, 110),
                    .rimColor = Color(255, 255, 255, 255),
                    .tintEnd = Color(6, 182, 212, 176),
                    .tintAngleDeg = 135.0f,
                    .borderColorEnd = Color(56, 189, 248, 70),
                    .tintRadial = (f == 1)
                });
                // Single-pass GPU Linear & Radial gradient rounded rects with gradient border
                const Gradient linGrad = Gradient::Linear3(
                    Color::Hex(0xF97316FF),
                    Color::Hex(0xEC4899FF),
                    Color::Hex(0x8B5CF6FF),
                    135.0f
                );
                const Gradient bdrGrad = Gradient::Linear(Color(255, 255, 255, 180), Color(56, 189, 248, 80), 135.0f);
                const Gradient radGrad = Gradient::Radial(Color::Hex(0x38BDF8FF), Color::Hex(0x1E3A8AFF));
                glCanvas.DrawGradientRoundRect(Rect(220.0f, 150.0f, 140.0f, 44.0f), 10.0f, linGrad, Color::Transparent(), 1.5f, &bdrGrad);
                glCanvas.DrawGradientRoundRect(Rect(220.0f, 205.0f, 140.0f, 44.0f), 10.0f, radGrad, Color(255, 255, 255, 90), 1.0f);
                // Multi-row (>64 cmds) instanced gradient batch: covers full + partial RGBA32F data-texture rows,
                // batch coalescing (count > 1), and stroke-only Luminous border early-discard path.
                const Gradient noFillGrad{};
                for (keel::i32 gi = 0; gi < 70; ++gi) {
                    const keel::f32 gx = 8.0f + keel::as<keel::f32>(gi % 14) * 26.0f;
                    const keel::f32 gy = 256.0f + keel::as<keel::f32>(gi / 14) * 8.0f;
                    const Rect r(gx, gy, 22.0f, 6.0f);
                    if ((gi % 3) == 0) {
                        glCanvas.DrawGradientRoundRect(r, 3.0f, noFillGrad, Color::Transparent(), 1.25f, &bdrGrad);
                    } else if ((gi % 3) == 1) {
                        glCanvas.DrawGradientRoundRect(r, 3.0f, linGrad, Color::Transparent(), 1.0f, &bdrGrad);
                    } else {
                        glCanvas.DrawGradientRoundRect(r, 3.0f, radGrad, Color(255, 255, 255, 90), 1.0f);
                    }
                }
                CHECK(glCanvas.SupportsBackdropBlur());
                glCanvas.End();
                nativeWin->SwapBuffers();
            }
            // Verify full ChromeStyle::Glass x Gradient, ChromeStyle::Luminous x Gradient, and non-glass fast path
            {
                const UiTheme glassUiTheme = UiTheme::Build({
                    .base = ThemePreset::Nord,
                    .chrome = ChromeStyle::Glass,
                    .fillStyle = FillStyle::Gradient
                });
                ui.SetTheme(glassUiTheme);
                keel::f32 sliderVal = 55.0f;
                ui.BeginFrame({400.0f, 300.0f}, 1.0f);
                if (auto card = guikit::Card(ui, {.gap = 8.0f, .padding = Padding::All(14.0f), .surface = SurfaceRole::Raised})) {
                    guikit::Heading(ui, {.label = "Glass x Gradient Smoke"});
                    keel::discard(guikit::Button(ui, {.text = "Refract", .variant = UiVariant::Primary}));
                    keel::discard(guikit::Button(ui, {
                        .text = "Custom Grad",
                        .background = StateColor::LinearGradient(Color::Hex(0x6366F1FF), Color::Hex(0x06B6D4FF), 135.0f)
                    }));
                    keel::discard(guikit::Slider(ui, sliderVal, 0.0f, 100.0f));
                }
                ui.EndFrame(glCanvas);
                nativeWin->SwapBuffers();

                // Verify live Glass resize across sub-256px steps, capacity growth (>512px), and shrink hysteresis
                for (keel::u32 step = 0u; step < 12u; ++step) {
                    const keel::u32 rw = 300u + step * 17u;
                    const keel::u32 rh = 260u + step * 13u;
                    ui.BeginFrame({keel::as<keel::f32>(rw), keel::as<keel::f32>(rh)}, 1.0f);
                    if (auto card = guikit::Card(ui, {.padding = Padding::All(10.0f), .surface = SurfaceRole::Raised})) {
                        keel::discard(guikit::Button(ui, {.text = "Resize Glass", .variant = UiVariant::Primary}));
                    }
                    ui.EndFrame(glCanvas);
                }
                ui.BeginFrame({560.0f, 540.0f}, 1.0f);
                if (auto card = guikit::Card(ui, {.padding = Padding::All(10.0f), .surface = SurfaceRole::Raised})) {
                    keel::discard(guikit::Button(ui, {.text = "Grow Glass Cap", .variant = UiVariant::Primary}));
                }
                ui.EndFrame(glCanvas);
                nativeWin->SwapBuffers();

                // Luminous x Gradient (single-pass GPU gradient surfaces + borders, zero FBO)
                ui.SetTheme(UiTheme::Build({
                    .base = ThemePreset::Dark,
                    .chrome = ChromeStyle::Luminous,
                    .fillStyle = FillStyle::Gradient
                }));
                ui.BeginFrame({400.0f, 300.0f}, 1.0f);
                if (auto card = guikit::Card(ui, {.gap = 8.0f, .padding = Padding::All(14.0f), .surface = SurfaceRole::Raised})) {
                    guikit::Heading(ui, {.label = "Luminous Gradient Smoke"});
                    keel::discard(guikit::Button(ui, {.text = "Deploy", .variant = UiVariant::Primary}));
                }
                ui.EndFrame(glCanvas);
                nativeWin->SwapBuffers();

                // Non-glass frame + TrimCaches should succeed cleanly without errors
                ui.SetTheme(UiTheme::Dark());
                ui.BeginFrame({400.0f, 300.0f}, 1.0f);
                if (auto col = guikit::Column(ui, {.padding = Padding::All(12.0f)})) {
                    guikit::Heading(ui, {.label = "Non-Glass Fast Path"});
                }
                ui.EndFrame(glCanvas);
                nativeWin->SwapBuffers();
                CHECK(glCanvas.SupportsBackdropBlur());
            }

            // Verify Classic98 vertical scrollbar bevels & SDF anti-aliased arrow symmetry via glReadPixels at 1.5x DPI
            {
#if defined(_WIN32)
                using PfnGlReadPixels = void(__stdcall*)(keel::i32, keel::i32, keel::i32, keel::i32, keel::u32, keel::u32, void*);
#else
                using PfnGlReadPixels = void(*)(keel::i32, keel::i32, keel::i32, keel::i32, keel::u32, keel::u32, void*);
#endif
                auto glReadPixelsFn = reinterpret_cast<PfnGlReadPixels>(
                    nativeWin->GetGlProcAddressFn()("glReadPixels")
                );
                CHECK(glReadPixelsFn != nullptr);
                if (glReadPixelsFn != nullptr) {
                    const keel::i32 fbW = nativeWin->GetFramebufferWidth();
                    const keel::i32 fbH = nativeWin->GetFramebufferHeight();
                    const keel::f32 testScale = 1.5f;
                    const keel::f32 vpW = keel::as<keel::f32>(fbW) / testScale;
                    const keel::f32 vpH = keel::as<keel::f32>(fbH) / testScale;
                    const UiTheme win98 = UiTheme::Classic98();
                    const ScrollbarMetrics& sm = win98.GetScrollbar(UiSize::Md);
                    const ScrollbarGeometry vg = Scrollbar::ComputeVertical(
                        Rect(0.0f, 0.0f, vpW, vpH), vpH * 4.0f, 0.0f, sm, win98.scrollbarStyle
                    );
                    CHECK(vg.visible && vg.hasButtons);

                    glCanvas.Begin(keel::as<keel::u32>(fbW), keel::as<keel::u32>(fbH), testScale);
                    glCanvas.Clear(Color(30, 30, 30, 255));
                    Scrollbar::DrawAxis(
                        glCanvas, vg, false, false, false,
                        ScrollbarPart::None, ScrollbarPart::None, sm, win98
                    );
                    glCanvas.DrawTriangle(
                        Vec2(20.0f, 20.0f), Vec2(40.0f, 20.0f), Vec2(30.0f, 40.0f),
                        Color(255, 255, 255, 255)
                    );
                    glCanvas.End();

                    keel::Array<keel::u8> pixels(keel::as<keel::usize>(fbW) * keel::as<keel::usize>(fbH) * 4u, 0u);
                    glReadPixelsFn(0, 0, fbW, fbH, 0x1908u /*GL_RGBA*/, 0x1401u /*GL_UNSIGNED_BYTE*/, pixels.data());

                    auto sampleRgb = [&](keel::i32 px, keel::i32 pyTop) -> Color {
                        const keel::i32 gy = fbH - 1 - pyTop;
                        const keel::usize idx = (keel::as<keel::usize>(gy) * keel::as<keel::usize>(fbW) + keel::as<keel::usize>(px)) * 4u;
                        return Color(pixels[idx + 0u], pixels[idx + 1u], pixels[idx + 2u], pixels[idx + 3u]);
                    };
                    auto colNear = [](Color a, Color b, keel::i32 tol) noexcept -> bool {
                        return keel::abs(keel::as<keel::i32>(a.r) - keel::as<keel::i32>(b.r)) <= tol &&
                               keel::abs(keel::as<keel::i32>(a.g) - keel::as<keel::i32>(b.g)) <= tol &&
                               keel::abs(keel::as<keel::i32>(a.b) - keel::as<keel::i32>(b.b)) <= tol;
                    };

                    const PixelGrid pg = PixelGrid::FromTransform(Transform2D{testScale, Vec2{0.0f, 0.0f}});
                    const Color surfCol = win98.palette.surface;
                    const Color shInner = win98.bevel.shadowInner;
                    const Color shOuter = win98.bevel.shadowOuter;

                    // 1. Rightmost two pixel columns of [▲], thumb, and [▼] retain intact shadowInner/shadowOuter bevels
                    const Rect bevelChecks[3] = {vg.startButtonRect, vg.thumbRect, vg.endButtonRect};
                    for (const Rect& br : bevelChecks) {
                        const PixelGrid::SnappedPxRect sp = pg.SnapRectPx(br);
                        CHECK(sp.x1 == fbW);
                        const keel::i32 midY = (sp.y0 + sp.y1) / 2;
                        CHECK(colNear(sampleRgb(sp.x1 - 2, midY), shInner, 3));
                        CHECK(colNear(sampleRgb(sp.x1 - 1, midY), shOuter, 3));
                    }

                    // 2. Mirror symmetry & intermediate anti-aliased edge pixels on both ▲ and ▼ buttons
                    const Rect btnChecks[2] = {vg.startButtonRect, vg.endButtonRect};
                    for (const Rect& br : btnChecks) {
                        const PixelGrid::SnappedPxRect sp = pg.SnapRectPx(br);
                        bool sawIntermediate = false;
                        const keel::i32 innerX0 = sp.x0 + 2;
                        const keel::i32 innerX1 = sp.x1 - 2;
                        const keel::i32 innerY0 = sp.y0 + 2;
                        const keel::i32 innerY1 = sp.y1 - 2;
                        for (keel::i32 py = innerY0; py < innerY1; ++py) {
                            for (keel::i32 off = 0; innerX0 + off < innerX1 - 1 - off; ++off) {
                                const Color leftC = sampleRgb(innerX0 + off, py);
                                const Color rightC = sampleRgb(innerX1 - 1 - off, py);
                                CHECK(keel::abs(keel::as<keel::i32>(leftC.r) - keel::as<keel::i32>(rightC.r)) <= 2);
                                if (leftC.r > 20u && leftC.r < surfCol.r - 20u) {
                                    sawIntermediate = true;
                                }
                            }
                        }
                        CHECK(sawIntermediate);
                    }
                    nativeWin->SwapBuffers();
                }
            }
            glCanvas.TrimCaches();
            nativeWin->Destroy();

            // Verify oversized logical window clamping to monitor work area & highDpi=false contract
            if (auto clampWin = CreateNativePlatformWindow(NativePlatform::Auto)) {
                Context clampUi;
                PlatformWindowDesc hugeDesc{};
                hugeDesc.title = "GuiKit Native WorkArea Clamp Test";
                hugeDesc.width = 16000;
                hugeDesc.height = 12000;
                hugeDesc.minWidth = 360;
                hugeDesc.minHeight = 240;
                hugeDesc.graphicsApi = GraphicsApi::None;
                if (clampWin->Create(hugeDesc, clampUi, {})) {
                    const keel::f32 dpi = clampWin->GetDpiScale();
                    CHECK(clampWin->GetLogicalWidth() >= 360);
                    CHECK(clampWin->GetLogicalHeight() >= 240);
                    CHECK(clampWin->GetLogicalWidth() < 16000);
                    CHECK(clampWin->GetLogicalHeight() < 12000);
                    CHECK(keel::abs(
                        clampWin->GetLogicalWidth() -
                        keel::round_i32(keel::as<keel::f32>(clampWin->GetFramebufferWidth()) / dpi)
                    ) <= 1);
                    clampWin->Destroy();
                }

                PlatformWindowDesc lowDpiDesc{};
                lowDpiDesc.title = "GuiKit Native LowDPI Test";
                lowDpiDesc.width = 420;
                lowDpiDesc.height = 280;
                lowDpiDesc.minWidth = 320;
                lowDpiDesc.minHeight = 200;
                lowDpiDesc.highDpi = false;
                lowDpiDesc.customTitleBar = true;
                lowDpiDesc.graphicsApi = GraphicsApi::None;
                if (clampWin->Create(lowDpiDesc, clampUi, {})) {
                    CHECK(keel::abs(clampWin->GetDpiScale() - 1.0f) < 0.01f);
                    CHECK(clampWin->GetFramebufferWidth() == 420);
                    CHECK(clampWin->GetFramebufferHeight() == 280);
                    CHECK(clampWin->GetLogicalWidth() == 420);
                    CHECK(clampWin->GetLogicalHeight() == 280);
                    clampWin->Destroy();
                }
            }
        } else {
            keel::println("  -> Native display unreachable in current environment; skipping live GL test.");
        }

        // 4. On dual-stack Linux (Wayland + XWayland), also smoke-test X11PlatformWindow directly
        //    (verifies EGL visual matching, XCreateWindow attributes, and EWMH _NET_WM_SYNC_REQUEST).
        if (WaylandPlatformWindow::IsRuntimeAvailable() && X11PlatformWindow::IsRuntimeAvailable()) {
            auto x11Win = CreateX11PlatformWindow();
            CHECK(x11Win != nullptr);
            Context x11Ui;
            PlatformWindowDesc x11Desc{};
            x11Desc.title = "GuiKit Native X11 Smoke";
            x11Desc.width = 320;
            x11Desc.height = 240;
            x11Desc.vsync = false;
            x11Desc.graphicsApi = GraphicsApi::OpenGLES3;
            if (x11Win && x11Win->Create(x11Desc, x11Ui, {})) {
                CHECK(x11Win->MakeContextCurrent());
                GlEs3Canvas x11Canvas(x11Win->GetGlProcAddressFn(), false);
                CHECK(x11Canvas.IsInitialized());
                x11Canvas.Begin(320, 240, 1.0f);
                x11Canvas.Clear(Color(18, 24, 38));
                x11Canvas.End();
                x11Win->SwapBuffers();
                x11Win->Destroy();
                keel::println("  -> Secondary X11 + EGL + XSync smoke test passed.");
            }
        }

        // 5. Desktop OpenGL 3.3 Core + msaaSamples + dual-source multi-color LCD text batching smoke test
        if (auto gl3Win = CreateNativePlatformWindow(NativePlatform::Auto)) {
            Context gl3Ui;
            PlatformWindowDesc gl3Desc{};
            gl3Desc.title = "GuiKit Native GL3 DualSource & MSAA Smoke";
            gl3Desc.width = 320;
            gl3Desc.height = 200;
            gl3Desc.vsync = false;
            gl3Desc.msaaSamples = 4;
            gl3Desc.graphicsApi = GraphicsApi::OpenGL3;
            if (gl3Win->Create(gl3Desc, gl3Ui, {})) {
                CHECK(gl3Win->MakeContextCurrent());
                GlEs3Canvas gl3Canvas(gl3Win->GetGlProcAddressFn(), true);
                CHECK(gl3Canvas.IsInitialized());
                TextRenderSettings lcdCfg = gl3Canvas.GetTextRenderSettings();
                lcdCfg.smoothing = FontSmoothing::SubpixelRGB;
                gl3Canvas.SetTextRenderSettings(lcdCfg);
                gl3Canvas.Begin(320, 200, 1.0f);
                gl3Canvas.Clear(Color(16, 20, 28));
                gl3Canvas.DrawRect(Rect(0.0f, 0.0f, 320.0f, 200.0f), Color(20, 26, 36));
                gl3Canvas.DrawText("const", {12.0f, 24.0f}, 14.0f, Color(198, 120, 221));
                gl3Canvas.DrawText("f32",   {68.0f, 24.0f}, 14.0f, Color(86, 182, 194));
                gl3Canvas.DrawText("fps",   {108.0f, 24.0f}, 14.0f, Color(224, 108, 117));
                gl3Canvas.DrawText("= 144;", {144.0f, 24.0f}, 14.0f, Color(152, 195, 121));
                gl3Canvas.End();
                gl3Win->SwapBuffers();
                gl3Win->Destroy();
            }
        }
    }

    // 6. Linear-light premultiplied mipmap generation tests
    {
        using mipmap_detail::BuildPremultipliedMipChain;
        using mipmap_detail::PackRgba;

        // 6a. Power-of-two (16x16) -> 5 levels (16, 8, 4, 2, 1) and opaque bit-exact level 0
        keel::Array<keel::u32> pot;
        pot.resize(16u * 16u);
        for (keel::u32 i = 0u; i < 16u * 16u; ++i) {
            pot[i] = PackRgba(93u, 95u, 236u, 255u);
        }
        const auto potMips = BuildPremultipliedMipChain(pot.as_ref(), 16u, 16u);
        CHECK(potMips.size() == 5u);
        if (potMips.size() == 5u) {
            CHECK(potMips[0].width == 16u && potMips[0].height == 16u);
            CHECK(potMips[1].width == 8u && potMips[1].height == 8u);
            CHECK(potMips[2].width == 4u && potMips[2].height == 4u);
            CHECK(potMips[3].width == 2u && potMips[3].height == 2u);
            CHECK(potMips[4].width == 1u && potMips[4].height == 1u);
            CHECK(potMips[0].premulRgba[0] == PackRgba(93u, 95u, 236u, 255u));
        }

        // 6b. Odd NPOT (7x5) -> 3 levels (7x5, 3x2, 1x1)
        keel::Array<keel::u32> npot;
        npot.resize(7u * 5u);
        for (keel::u32 i = 0u; i < 7u * 5u; ++i) {
            npot[i] = ((i & 1u) == 0u) ? PackRgba(255u, 255u, 255u, 255u) : PackRgba(40u, 80u, 200u, 128u);
        }
        const auto npotMips = BuildPremultipliedMipChain(npot.as_ref(), 7u, 5u);
        CHECK(npotMips.size() == 3u);
        if (npotMips.size() == 3u) {
            CHECK(npotMips[0].width == 7u && npotMips[0].height == 5u);
            CHECK(npotMips[1].width == 3u && npotMips[1].height == 2u);
            CHECK(npotMips[2].width == 1u && npotMips[2].height == 1u);
            for (const auto& lv : npotMips) {
                for (keel::u32 px : lv.premulRgba) {
                    const keel::u8 r = keel::as<keel::u8>(px & 0xFFu);
                    const keel::u8 g = keel::as<keel::u8>((px >> 8u) & 0xFFu);
                    const keel::u8 b = keel::as<keel::u8>((px >> 16u) & 0xFFu);
                    const keel::u8 a = keel::as<keel::u8>((px >> 24u) & 0xFFu);
                    CHECK(r <= a && g <= a && b <= a);
                }
            }
        }

        // 6c. Half opaque indigo + half transparent black -> no black halo when unpremultiplied
        keel::Array<keel::u32> edge;
        edge.resize(2u * 2u);
        edge[0] = PackRgba(93u, 95u, 236u, 255u);
        edge[1] = PackRgba(93u, 95u, 236u, 255u);
        edge[2] = PackRgba(0u, 0u, 0u, 0u);
        edge[3] = PackRgba(0u, 0u, 0u, 0u);
        const auto edgeMips = BuildPremultipliedMipChain(edge.as_ref(), 2u, 2u);
        CHECK(edgeMips.size() == 2u);
        if (edgeMips.size() == 2u) {
            const keel::u32 p = edgeMips[1].premulRgba[0];
            const keel::u8 r = keel::as<keel::u8>(p & 0xFFu);
            const keel::u8 g = keel::as<keel::u8>((p >> 8u) & 0xFFu);
            const keel::u8 b = keel::as<keel::u8>((p >> 16u) & 0xFFu);
            const keel::u8 a = keel::as<keel::u8>((p >> 24u) & 0xFFu);
            CHECK(a >= 127u && a <= 129u);
            const keel::f32 af = keel::as<keel::f32>(a) / 255.0f;
            const keel::i32 ur = keel::as<keel::i32>(keel::floor(keel::as<keel::f32>(r) / af + 0.5f));
            const keel::i32 ug = keel::as<keel::i32>(keel::floor(keel::as<keel::f32>(g) / af + 0.5f));
            const keel::i32 ub = keel::as<keel::i32>(keel::floor(keel::as<keel::f32>(b) / af + 0.5f));
            CHECK(keel::abs(ur - 93) <= 2);
            CHECK(keel::abs(ug - 95) <= 2);
            CHECK(keel::abs(ub - 236) <= 2);
            CHECK(r <= a && g <= a && b <= a);
        }

        // 6d. White/black checkerboard -> linear-light 0.5 average encodes to sRGB ~188 (not 128)
        keel::Array<keel::u32> checker;
        checker.resize(2u * 2u);
        checker[0] = PackRgba(255u, 255u, 255u, 255u);
        checker[1] = PackRgba(0u, 0u, 0u, 255u);
        checker[2] = PackRgba(0u, 0u, 0u, 255u);
        checker[3] = PackRgba(255u, 255u, 255u, 255u);
        const auto checkerMips = BuildPremultipliedMipChain(checker.as_ref(), 2u, 2u);
        CHECK(checkerMips.size() == 2u);
        if (checkerMips.size() == 2u) {
            const keel::u32 p = checkerMips[1].premulRgba[0];
            const keel::u8 r = keel::as<keel::u8>(p & 0xFFu);
            const keel::u8 g = keel::as<keel::u8>((p >> 8u) & 0xFFu);
            const keel::u8 b = keel::as<keel::u8>((p >> 16u) & 0xFFu);
            const keel::u8 a = keel::as<keel::u8>((p >> 24u) & 0xFFu);
            CHECK(a == 255u);
            CHECK(r >= 186u && r <= 190u);
            CHECK(g >= 186u && g <= 190u);
            CHECK(b >= 186u && b <= 190u);
        }
        keel::println("  -> Linear-light premultiplied mipmap tests passed.");
    }

    if (g_failures == 0) {
        keel::println("[PASS] All GuiKit Native tests passed successfully!");
        return 0;
    }
    keel::eprintln("[FAIL] Total failures: {}", g_failures);
    return 1;
}
