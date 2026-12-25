#include "guikit/native/emscripten_platform_window.hpp"

#if defined(__EMSCRIPTEN__)

#include <emscripten.h>
#include <emscripten/html5.h>
#include <emscripten/html5_webgl.h>

#include "guikit/context.hpp"
#include "keel/array.h"
#include "keel/format.h"
#include "keel/fs.h"
#include "keel/math.h"
#include "keel/string.h"
#include "keel/time.h"
#include "keel/utf8.h"

#endif

namespace guikit::native {

#if defined(__EMSCRIPTEN__)

namespace {

static constexpr const char* kCanvasSelector = "#canvas";

void* EmscriptenGlProcSentinel(const char* /*procName*/) noexcept {
    // GlEs3Api binds GLES3/WebGL2 entry points directly on Emscripten; non-null sentinel signals active context.
    static keel::u8 s_sentinel = 1u;
    return &s_sentinel;
}

[[nodiscard]] const char* MapCssCursor(CursorType cursor) noexcept {
    switch (cursor) {
        case CursorType::Pointer:    return "pointer";
        case CursorType::Text:       return "text";
        case CursorType::Crosshair:  return "crosshair";
        case CursorType::Move:       return "move";
        case CursorType::Grab:       return "grab";
        case CursorType::Grabbing:   return "grabbing";
        case CursorType::ResizeEW:   return "ew-resize";
        case CursorType::ResizeNS:   return "ns-resize";
        case CursorType::ResizeNWSE: return "nwse-resize";
        case CursorType::ResizeNESW: return "nesw-resize";
        case CursorType::ResizeRow:  return "row-resize";
        case CursorType::ResizeCol:  return "col-resize";
        case CursorType::Wait:       return "wait";
        case CursorType::Progress:   return "progress";
        case CursorType::NotAllowed: return "not-allowed";
        case CursorType::ZoomIn:     return "zoom-in";
        case CursorType::ZoomOut:    return "zoom-out";
        case CursorType::Hidden:     return "none";
        case CursorType::Default:
        case CursorType::Count:
        default:                     return "default";
    }
}

[[nodiscard]] Key MapDomKey(keel::StringRef code, keel::StringRef key) noexcept {
    if (key == "Insert" || code == "Insert") return Key::Insert;
    if (key == "Backspace" || code == "Backspace") return Key::Backspace;
    if (key == "Delete" || code == "Delete") return Key::Delete;
    if (code == "NumpadEnter") return Key::NumpadEnter;
    if (key == "Enter" || code == "Enter") return Key::Enter;
    if (key == "Escape" || code == "Escape") return Key::Escape;
    if (key == "Tab" || code == "Tab") return Key::Tab;
    if (code == "Space" || key == " ") return Key::Space;
    if (key == "CapsLock" || code == "CapsLock") return Key::CapsLock;
    if (key == "PrintScreen" || code == "PrintScreen") return Key::PrintScreen;
    if (key == "Pause" || code == "Pause") return Key::Pause;

    if (key == "ArrowLeft" || code == "ArrowLeft") return Key::Left;
    if (key == "ArrowRight" || code == "ArrowRight") return Key::Right;
    if (key == "ArrowUp" || code == "ArrowUp") return Key::Up;
    if (key == "ArrowDown" || code == "ArrowDown") return Key::Down;
    if (key == "Home" || code == "Home") return Key::Home;
    if (key == "End" || code == "End") return Key::End;
    if (key == "PageUp" || code == "PageUp") return Key::PageUp;
    if (key == "PageDown" || code == "PageDown") return Key::PageDown;

    // Match letters & digits by physical key code so shortcuts work across non-Latin layouts
    if (code.size() == 4u && code[0] == 'K' && code[1] == 'e' && code[2] == 'y') {
        const char ch = code[3];
        if (ch >= 'A' && ch <= 'Z') {
            return keel::from_underlying<Key>(keel::as<keel::u16>(Key::A) + keel::as<keel::u16>(ch - 'A'));
        }
    }
    if (code.size() == 6u && code.starts_with("Digit")) {
        const char ch = code[5];
        if (ch >= '0' && ch <= '9') {
            return keel::from_underlying<Key>(keel::as<keel::u16>(Key::Digit0) + keel::as<keel::u16>(ch - '0'));
        }
    }
    if (code.size() == 7u && code.starts_with("Numpad")) {
        const char ch = code[6];
        if (ch >= '0' && ch <= '9') {
            return keel::from_underlying<Key>(keel::as<keel::u16>(Key::Numpad0) + keel::as<keel::u16>(ch - '0'));
        }
    }
    if (code == "NumpadAdd") return Key::NumpadAdd;
    if (code == "NumpadSubtract") return Key::NumpadSubtract;
    if (code == "NumpadMultiply") return Key::NumpadMultiply;
    if (code == "NumpadDivide") return Key::NumpadDivide;
    if (code == "NumpadDecimal") return Key::NumpadDecimal;

    // Match physical punctuation codes BEFORE layout-dependent `key` strings
    // (e.g. on Russian layout, physical Slash has `code == "Slash"` and `key == "."`)
    if (code == "Minus") return Key::Minus;
    if (code == "Equal") return Key::Equal;
    if (code == "BracketLeft") return Key::LeftBracket;
    if (code == "BracketRight") return Key::RightBracket;
    if (code == "Backslash" || code == "IntlBackslash") return Key::Backslash;
    if (code == "Semicolon") return Key::Semicolon;
    if (code == "Quote") return Key::Apostrophe;
    if (code == "Backquote") return Key::Grave;
    if (code == "Comma") return Key::Comma;
    if (code == "Period") return Key::Period;
    if (code == "Slash") return Key::Slash;

    if (code == "F1" || key == "F1") return Key::F1;
    if (code == "F2" || key == "F2") return Key::F2;
    if (code == "F3" || key == "F3") return Key::F3;
    if (code == "F4" || key == "F4") return Key::F4;
    if (code == "F5" || key == "F5") return Key::F5;
    if (code == "F6" || key == "F6") return Key::F6;
    if (code == "F7" || key == "F7") return Key::F7;
    if (code == "F8" || key == "F8") return Key::F8;
    if (code == "F9" || key == "F9") return Key::F9;
    if (code == "F10" || key == "F10") return Key::F10;
    if (code == "F11" || key == "F11") return Key::F11;
    if (code == "F12" || key == "F12") return Key::F12;

    if (key == "-") return Key::Minus;
    if (key == "=" || key == "+") return Key::Equal;
    if (key == "[") return Key::LeftBracket;
    if (key == "]") return Key::RightBracket;
    if (key == "\\") return Key::Backslash;
    if (key == ";") return Key::Semicolon;
    if (key == "'") return Key::Apostrophe;
    if (key == "`") return Key::Grave;
    if (key == ",") return Key::Comma;
    if (key == ".") return Key::Period;
    if (key == "/") return Key::Slash;
    return Key::None;
}

[[nodiscard]] bool IsPrintableUtf8SingleChar(keel::StringRef key) noexcept {
    if (key.empty() || key.size() > 4u) return false;
    const keel::u8 first = keel::as<keel::u8>(key[0]);
    if (first < 0x20u || first == 0x7Fu) return false;
    // Named DOM keys like "Tab", "End", "Alt", "Meta", "Dead", "Home", "F1".."F12" are ASCII multi-byte strings
    if (first < 0x80u) {
        return key.size() == 1u;
    }
    return keel::utf8_codepoint_count(key) == 1u;
}

[[nodiscard]] bool ShouldPreventDefaultKey(Key logicalKey, const KeyModifiers& mods) noexcept {
    if (logicalKey == Key::Tab || logicalKey == Key::Backspace ||
        logicalKey == Key::Left || logicalKey == Key::Right ||
        logicalKey == Key::Up || logicalKey == Key::Down ||
        logicalKey == Key::PageUp || logicalKey == Key::PageDown ||
        logicalKey == Key::Home || logicalKey == Key::End ||
        logicalKey == Key::Space || logicalKey == Key::F3 || logicalKey == Key::F5) {
        return true;
    }
    if (mods.ctrl) {
        // Leave Ctrl+V un-prevented so the browser fires the synchronous DOM `paste` event with OS clipboard text
        if (logicalKey == Key::V) {
            return false;
        }
        return logicalKey == Key::A || logicalKey == Key::B || logicalKey == Key::C ||
               logicalKey == Key::D || logicalKey == Key::F || logicalKey == Key::G ||
               logicalKey == Key::H || logicalKey == Key::I || logicalKey == Key::K ||
               logicalKey == Key::N || logicalKey == Key::O || logicalKey == Key::P ||
               logicalKey == Key::S || logicalKey == Key::W || logicalKey == Key::X ||
               logicalKey == Key::Y || logicalKey == Key::Z || logicalKey == Key::Equal ||
               logicalKey == Key::NumpadAdd || logicalKey == Key::Minus ||
               logicalKey == Key::NumpadSubtract || logicalKey == Key::Digit0 ||
               logicalKey == Key::Numpad0 || logicalKey == Key::Slash ||
               logicalKey == Key::NumpadDivide;
    }
    return false;
}

[[nodiscard]] MouseButton MapDomMouseButton(keel::u16 domButton) noexcept {
    if (domButton == 0u) return MouseButton::Left;
    if (domButton == 1u) return MouseButton::Middle;
    if (domButton == 2u) return MouseButton::Right;
    if (domButton == 3u) return MouseButton::Back;
    if (domButton == 4u) return MouseButton::Forward;
    return MouseButton::Count;
}

// clang-format off
EM_JS(keel::f64, guikit_js_canvas_rect_left, (), {
    var el = document.querySelector('#canvas');
    return el ? el.getBoundingClientRect().left : 0;
});

EM_JS(keel::f64, guikit_js_canvas_rect_top, (), {
    var el = document.querySelector('#canvas');
    return el ? el.getBoundingClientRect().top : 0;
});

EM_JS(void, guikit_js_focus_canvas, (), {
    var el = document.querySelector('#canvas');
    if (el && typeof el.focus === 'function') {
        el.focus({ preventScroll: true });
    }
});

EM_JS(void, guikit_js_write_clipboard, (const char* ptr, keel::i32 len), {
    var txt = new TextDecoder().decode(HEAPU8.subarray(ptr, ptr + len));
    if (navigator.clipboard && typeof navigator.clipboard.writeText === 'function') {
        navigator.clipboard.writeText(txt).catch(function() {});
    }
});

EM_JS(void, guikit_js_set_cursor, (const char* ptr, keel::i32 len), {
    var el = document.querySelector('#canvas');
    if (el) {
        el.style.cursor = new TextDecoder().decode(HEAPU8.subarray(ptr, ptr + len));
    }
});

EM_JS(void, guikit_js_open_url, (const char* ptr, keel::i32 len), {
    var target = new TextDecoder().decode(HEAPU8.subarray(ptr, ptr + len));
    window.open(target, '_blank', 'noopener');
});

EM_JS(void, guikit_js_alert, (const char* ptr, keel::i32 len), {
    window.alert(new TextDecoder().decode(HEAPU8.subarray(ptr, ptr + len)));
});

EM_JS(keel::i32, guikit_js_confirm, (const char* ptr, keel::i32 len), {
    return window.confirm(new TextDecoder().decode(HEAPU8.subarray(ptr, ptr + len))) ? 1 : 0;
});

EM_JS(void, guikit_js_install_paste_listener, (), {
    if (!window.__guikitPasteInstalled) {
        window.__guikitPasteInstalled = true;
        window.addEventListener('paste', function(ev) {
            var data = ev.clipboardData || window.clipboardData;
            if (!data) return;
            var txt = data.getData('text/plain');
            if (typeof txt !== 'string' || txt.length === 0) return;
            var bytes = new TextEncoder().encode(txt);
            var ptr = _guikit_native_emscripten_paste_alloc(bytes.length);
            if (!ptr) return;
            HEAPU8.set(bytes, ptr);
            _guikit_native_emscripten_paste_commit(bytes.length);
            ev.preventDefault();
        });
    }
});

EM_JS(void, guikit_js_schedule_idbfs_sync, (), {
    if (typeof window !== 'undefined' && typeof window.__guikitScheduleIdbfsSync === 'function') {
        window.__guikitScheduleIdbfsSync();
    }
});

EM_JS(void, guikit_js_download_file, (const char* namePtr, keel::i32 nameLen, const keel::u8* dataPtr, keel::i32 dataLen), {
    var dec = new TextDecoder();
    var fileName = dec.decode(HEAPU8.subarray(namePtr, namePtr + nameLen));
    var copy = HEAPU8.slice(dataPtr, dataPtr + dataLen);
    var blob = new Blob([copy], { type: 'application/octet-stream' });
    var url = URL.createObjectURL(blob);
    var a = document.createElement('a');
    a.href = url;
    a.download = fileName;
    a.style.display = 'none';
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    setTimeout(function() { URL.revokeObjectURL(url); }, 30000);
});

EM_JS(void, guikit_js_open_file_input, (const char* acceptPtr, keel::i32 acceptLen, keel::i32 allowMultiple), {
    var accept = "";
    if (acceptPtr && acceptLen > 0) {
        accept = new TextDecoder().decode(HEAPU8.subarray(acceptPtr, acceptPtr + acceptLen));
    }
    var inp = document.createElement('input');
    inp.type = 'file';
    if (accept.length > 0) inp.accept = accept;
    if (allowMultiple) inp.multiple = true;
    inp.style.position = 'fixed';
    inp.style.left = '-9999px';
    inp.style.top = '-9999px';
    document.body.appendChild(inp);

    var cleaned = false;
    function cleanup() {
        if (!cleaned) {
            cleaned = true;
            if (inp.parentNode) inp.parentNode.removeChild(inp);
        }
    }

    inp.addEventListener('cancel', function() {
        cleanup();
        _guikit_native_emscripten_import_finish(0);
    });

    inp.addEventListener('change', function() {
        var files = inp.files ? Array.prototype.slice.call(inp.files) : [];
        cleanup();
        if (files.length === 0) {
            _guikit_native_emscripten_import_finish(0);
            return;
        }
        var enc = new TextEncoder();
        var chain = Promise.resolve();
        files.forEach(function(file) {
            chain = chain.then(function() {
                return file.arrayBuffer().then(function(buf) {
                    var u8 = new Uint8Array(buf);
                    var dataPtr = _guikit_native_emscripten_import_alloc(u8.length);
                    if (u8.length > 0 && !dataPtr) return;
                    if (u8.length > 0) HEAPU8.set(u8, dataPtr);
                    var nameBytes = enc.encode(file.name || 'imported.bin');
                    var namePtr = _guikit_native_emscripten_import_name_alloc(nameBytes.length);
                    if (nameBytes.length > 0 && namePtr) {
                        HEAPU8.set(nameBytes, namePtr);
                    }
                    _guikit_native_emscripten_import_commit_file(nameBytes.length, u8.length);
                }).catch(function() {});
            });
        });
        chain.then(function() {
            _guikit_native_emscripten_import_finish(1);
        });
    });

    inp.click();
});

EM_JS(void, guikit_js_install_drop_listener, (), {
    if (!window.__guikitDropInstalled) {
        window.__guikitDropInstalled = true;
        window.addEventListener('dragover', function(ev) {
            if (ev.dataTransfer && ev.dataTransfer.types && Array.prototype.indexOf.call(ev.dataTransfer.types, 'Files') >= 0) {
                ev.preventDefault();
                ev.dataTransfer.dropEffect = 'copy';
            }
        });
        window.addEventListener('drop', function(ev) {
            var files = (ev.dataTransfer && ev.dataTransfer.files) ? Array.prototype.slice.call(ev.dataTransfer.files) : [];
            if (files.length === 0) return;
            ev.preventDefault();
            var cx = ev.clientX || 0;
            var cy = ev.clientY || 0;
            var enc = new TextEncoder();
            _guikit_native_emscripten_drop_begin();
            var chain = Promise.resolve();
            files.forEach(function(file) {
                chain = chain.then(function() {
                    return file.arrayBuffer().then(function(buf) {
                        var u8 = new Uint8Array(buf);
                        var dataPtr = _guikit_native_emscripten_import_alloc(u8.length);
                        if (u8.length > 0 && !dataPtr) return;
                        if (u8.length > 0) HEAPU8.set(u8, dataPtr);
                        var nameBytes = enc.encode(file.name || 'dropped.bin');
                        var namePtr = _guikit_native_emscripten_import_name_alloc(nameBytes.length);
                        if (nameBytes.length > 0 && namePtr) {
                            HEAPU8.set(nameBytes, namePtr);
                        }
                        _guikit_native_emscripten_drop_commit_file(nameBytes.length, u8.length);
                    }).catch(function() {});
                });
            });
            chain.then(function() {
                _guikit_native_emscripten_drop_finish(cx, cy);
            });
        });
    }
});
// clang-format on

void QueryCanvasRectOriginCss(keel::f64& outLeft, keel::f64& outTop) noexcept {
    outLeft = guikit_js_canvas_rect_left();
    outTop = guikit_js_canvas_rect_top();
}

void FocusBrowserCanvas() noexcept {
    guikit_js_focus_canvas();
}

void WriteBrowserClipboardAsync(const char* utf8Text, keel::usize len) noexcept {
    if (!utf8Text) return;
    guikit_js_write_clipboard(utf8Text, keel::as<keel::i32>(len));
}

using PasteCallbackFn = void(*)(void* userData, keel::StringRef utf8Text);
using DropCallbackFn = void(*)(void* userData, keel::ArrayRef<keel::String> paths, keel::f64 clientX, keel::f64 clientY);
using WakeCallbackFn = void(*)(void* userData);
void* g_pasteUserData = nullptr;
PasteCallbackFn g_pasteCallback = nullptr;
DropCallbackFn g_dropCallback = nullptr;
WakeCallbackFn g_wakeCallback = nullptr;
keel::Array<char> g_pasteScratch;

keel::Array<keel::u8> g_importDataScratch;
keel::Array<char> g_importNameScratch;
keel::String g_importDestDir;
keel::Array<keel::String> g_importPaths;
keel::Function<void(FileDialogResult)> g_importCallback;
keel::Array<keel::String> g_dropPaths;

[[nodiscard]] keel::String BuildHtmlAcceptAttribute(keel::ArrayRef<FileDialogFilter> filters) {
    keel::String accept;
    for (keel::usize i = 0u; i < filters.size(); ++i) {
        const keel::StringRef pat = filters[i].pattern;
        keel::usize pos = 0u;
        while (pos < pat.size()) {
            keel::usize end = pos;
            while (end < pat.size() && pat[end] != ';' && pat[end] != ',') {
                ++end;
            }
            const keel::StringRef tok = pat.substr(pos, end - pos).trim();
            if (tok == "*" || tok == "*.*") {
                return {};
            }
            if (tok.starts_with("*.")) {
                const keel::StringRef ext = tok.substr(1u);
                if (ext.size() >= 2u) {
                    if (!accept.empty()) {
                        accept.push_back(',');
                    }
                    accept.append(ext);
                }
            }
            pos = end + 1u;
        }
    }
    return accept;
}

[[nodiscard]] keel::String StageIncomingVfsFile(keel::StringRef destDir, keel::i32 nameLen, keel::i32 dataLen) {
    if (nameLen <= 0 || keel::as<keel::usize>(nameLen) > g_importNameScratch.size()) {
        return {};
    }
    const keel::StringRef rawName(g_importNameScratch.data(), keel::as<keel::usize>(nameLen));
    const keel::StringRef safeBase = keel::path_basename(rawName);
    if (safeBase.empty() || safeBase == "." || safeBase == ".." || safeBase == "/") {
        return {};
    }
    const keel::usize byteCount = (dataLen > 0) ? keel::as<keel::usize>(dataLen) : 0u;
    if (byteCount > g_importDataScratch.size()) {
        return {};
    }
    keel::discard(keel::fs_create_dirs(destDir));
    keel::String destPath = keel::path_normalize(keel::path_join_buf(destDir, safeBase).as_ref());
    const keel::ByteRef bytes(byteCount > 0u ? g_importDataScratch.data() : nullptr, byteCount);
    if (!keel::fs_write_file(destPath.as_ref(), bytes).is_ok()) {
        return {};
    }
    return destPath;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE
char* guikit_native_emscripten_paste_alloc(keel::i32 byteLen) {
    if (byteLen <= 0 || byteLen > 1024 * 1024) {
        return nullptr;
    }
    g_pasteScratch.resize(keel::as<keel::usize>(byteLen), '\0');
    return g_pasteScratch.data();
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_paste_commit(keel::i32 byteLen) {
    if (g_pasteCallback && g_pasteUserData && byteLen > 0 &&
        keel::as<keel::usize>(byteLen) <= g_pasteScratch.size()) {
        g_pasteCallback(g_pasteUserData, keel::StringRef(g_pasteScratch.data(), keel::as<keel::usize>(byteLen)));
    }
}

EMSCRIPTEN_KEEPALIVE
keel::u8* guikit_native_emscripten_import_alloc(keel::i32 byteLen) {
    if (byteLen <= 0) {
        g_importDataScratch.clear();
        return nullptr;
    }
    if (byteLen > 256 * 1024 * 1024) {
        return nullptr;
    }
    g_importDataScratch.resize(keel::as<keel::usize>(byteLen), 0u);
    return g_importDataScratch.data();
}

EMSCRIPTEN_KEEPALIVE
char* guikit_native_emscripten_import_name_alloc(keel::i32 byteLen) {
    if (byteLen <= 0 || byteLen > 4096) {
        return nullptr;
    }
    g_importNameScratch.resize(keel::as<keel::usize>(byteLen), '\0');
    return g_importNameScratch.data();
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_import_commit_file(keel::i32 nameLen, keel::i32 dataLen) {
    const keel::String targetDir = g_importDestDir.empty() ? keel::String::from("/examples") : g_importDestDir.clone();
    keel::String saved = StageIncomingVfsFile(targetDir.as_ref(), nameLen, dataLen);
    if (!saved.empty()) {
        g_importPaths.push_back(keel::move(saved));
    }
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_import_finish(keel::i32 accepted) {
    g_importDataScratch.clear();
    g_importNameScratch.clear();
    auto cb = keel::move(g_importCallback);
    g_importCallback = {};
    keel::Array<keel::String> paths = keel::move(g_importPaths);
    g_importPaths.clear();
    const bool ok = (accepted != 0) && !paths.empty();
    if (ok) {
        guikit_js_schedule_idbfs_sync();
    }
    if (cb) {
        cb(FileDialogResult{.accepted = ok, .supported = true, .paths = keel::move(paths)});
    }
    if (g_wakeCallback && g_pasteUserData) {
        g_wakeCallback(g_pasteUserData);
    }
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_drop_begin() {
    g_dropPaths.clear();
    keel::discard(keel::fs_create_dirs("/tmp/.guikit_drop"));
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_drop_commit_file(keel::i32 nameLen, keel::i32 dataLen) {
    keel::String saved = StageIncomingVfsFile("/tmp/.guikit_drop", nameLen, dataLen);
    if (!saved.empty()) {
        g_dropPaths.push_back(keel::move(saved));
    }
}

EMSCRIPTEN_KEEPALIVE
void guikit_native_emscripten_drop_finish(keel::f64 clientX, keel::f64 clientY) {
    g_importDataScratch.clear();
    g_importNameScratch.clear();
    keel::Array<keel::String> dropped = keel::move(g_dropPaths);
    g_dropPaths.clear();
    if (!dropped.empty() && g_dropCallback && g_pasteUserData) {
        g_dropCallback(g_pasteUserData, dropped.as_ref(), clientX, clientY);
    }
}

} // extern "C"

struct EmscriptenPlatformWindow::Impl {
    EMSCRIPTEN_WEBGL_CONTEXT_HANDLE webglCtx{0};
    Context* ui{nullptr};
    WindowHostCallbacks callbacks{};
    keel::Function<bool()> stepFn;

    keel::i32 width{1280};
    keel::i32 height{720};
    keel::i32 logicalWidth{1280};
    keel::i32 logicalHeight{720};
    keel::f32 dpiScale{1.0f};
    bool highDpi{true};
    bool vsync{true};
    bool minimized{false};
    bool skipRenderThisStep{false};
    bool wakeRequested{false};
    bool hadEventSinceLastStep{false};
    bool alive{false};
    bool touchActive{false};
    keel::u64 lastRenderNs{0u};

    CursorType activeCursor{CursorType::Default};
    keel::String clipboardText;

    void SyncCanvasSize(bool notifyCallbacks) noexcept {
        keel::f64 cssW = 0.0;
        keel::f64 cssH = 0.0;
        if (emscripten_get_element_css_size(kCanvasSelector, &cssW, &cssH) != EMSCRIPTEN_RESULT_SUCCESS ||
            cssW < 64.0 || cssH < 64.0) {
            return;
        }
        keel::f64 dpr = highDpi ? emscripten_get_device_pixel_ratio() : 1.0;
        if (dpr <= 0.1 || dpr > 8.0) {
            dpr = 1.0;
        }
        const keel::i32 logW = keel::max(64, keel::round_i32(cssW));
        const keel::i32 logH = keel::max(64, keel::round_i32(cssH));
        const keel::i32 physW = keel::max(64, keel::round_i32(cssW * dpr));
        const keel::i32 physH = keel::max(64, keel::round_i32(cssH * dpr));
        const keel::f32 newDpr = keel::as<keel::f32>(dpr);

        logicalWidth = logW;
        logicalHeight = logH;
        if (physW != width || physH != height || keel::abs(newDpr - dpiScale) > 0.01f) {
            width = physW;
            height = physH;
            dpiScale = newDpr;
            keel::discard(emscripten_set_canvas_element_size(kCanvasSelector, width, height));
            if (notifyCallbacks) {
                if (callbacks.onResize) {
                    callbacks.onResize(width, height);
                }
                if (ui) {
                    ui->InvalidateAll();
                    ui->RequestRepaint(2);
                }
                hadEventSinceLastStep = true;
            }
        }
    }

    [[nodiscard]] Vec2 ClientToPhysical(keel::f64 clientX, keel::f64 clientY) const noexcept {
        keel::f64 left = 0.0;
        keel::f64 top = 0.0;
        QueryCanvasRectOriginCss(left, top);
        return Vec2{
            keel::as<keel::f32>((clientX - left) * keel::as<keel::f64>(dpiScale)),
            keel::as<keel::f32>((clientY - top) * keel::as<keel::f64>(dpiScale))
        };
    }

    static constexpr KeyModifiers BuildModifiers(EM_BOOL ctrl, EM_BOOL meta, EM_BOOL shift, EM_BOOL alt) noexcept {
        KeyModifiers mods{};
        mods.ctrl = (ctrl != 0) || (meta != 0);
        mods.shift = (shift != 0);
        mods.alt = (alt != 0);
        return mods;
    }

    void ApplyModifiers(EM_BOOL ctrl, EM_BOOL meta, EM_BOOL shift, EM_BOOL alt) noexcept {
        if (!ui) return;
        ui->SetKeyModifiers(BuildModifiers(ctrl, meta, shift, alt));
    }

    void OnDomPaste(keel::StringRef text) {
        if (!ui) return;
        clipboardText = keel::String::from(text);
        KeyModifiers mods{};
        mods.ctrl = true;
        ui->SetKeyModifiers(mods);
        ui->OnKeyDown(Key::V, mods);
        hadEventSinceLastStep = true;
        ui->RequestRepaint(2);
    }

    static EM_BOOL OnMouseMove(keel::i32 /*type*/, const EmscriptenMouseEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;
        self->ApplyModifiers(e->ctrlKey, e->metaKey, e->shiftKey, e->altKey);
        self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(e->clientX), keel::as<keel::f64>(e->clientY)));
        self->hadEventSinceLastStep = true;
        return EM_FALSE;
    }

    static EM_BOOL OnMouseDown(keel::i32 /*type*/, const EmscriptenMouseEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;
        FocusBrowserCanvas();
        self->ApplyModifiers(e->ctrlKey, e->metaKey, e->shiftKey, e->altKey);
        self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(e->clientX), keel::as<keel::f64>(e->clientY)));
        const MouseButton btn = MapDomMouseButton(keel::as<keel::u16>(e->button));
        if (btn != MouseButton::Count) {
            self->ui->OnMouseDown(btn);
            self->hadEventSinceLastStep = true;
            return EM_TRUE;
        }
        return EM_FALSE;
    }

    static EM_BOOL OnMouseUp(keel::i32 /*type*/, const EmscriptenMouseEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;
        self->ApplyModifiers(e->ctrlKey, e->metaKey, e->shiftKey, e->altKey);
        self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(e->clientX), keel::as<keel::f64>(e->clientY)));
        const MouseButton btn = MapDomMouseButton(keel::as<keel::u16>(e->button));
        if (btn != MouseButton::Count) {
            self->ui->OnMouseUp(btn);
            self->hadEventSinceLastStep = true;
        }
        return EM_FALSE;
    }

    static EM_BOOL OnWheel(keel::i32 /*type*/, const EmscriptenWheelEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;
        self->ApplyModifiers(e->mouse.ctrlKey, e->mouse.metaKey, e->mouse.shiftKey, e->mouse.altKey);
        self->ui->OnMouseMove(
            self->ClientToPhysical(keel::as<keel::f64>(e->mouse.clientX), keel::as<keel::f64>(e->mouse.clientY))
        );

        keel::f64 scale = 1.0 / 100.0; // DOM_DELTA_PIXEL
        if (e->deltaMode == DOM_DELTA_LINE) {
            scale = 1.0 / 3.0;
        } else if (e->deltaMode == DOM_DELTA_PAGE) {
            scale = 3.0;
        }
        const keel::f32 dx = keel::as<keel::f32>(-e->deltaX * scale);
        const keel::f32 dy = keel::as<keel::f32>(-e->deltaY * scale);
        self->ui->OnMouseWheel(dx, dy);
        self->hadEventSinceLastStep = true;
        return EM_TRUE;
    }

    static EM_BOOL OnTouchStart(keel::i32 /*type*/, const EmscriptenTouchEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e || e->numTouches <= 0) return EM_FALSE;
        FocusBrowserCanvas();
        const EmscriptenTouchPoint& tp = e->touches[0];
        self->touchActive = true;
        self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(tp.clientX), keel::as<keel::f64>(tp.clientY)));
        self->ui->OnMouseDown(MouseButton::Left);
        self->hadEventSinceLastStep = true;
        return EM_TRUE;
    }

    static EM_BOOL OnTouchMove(keel::i32 /*type*/, const EmscriptenTouchEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e || e->numTouches <= 0 || !self->touchActive) return EM_FALSE;
        const EmscriptenTouchPoint& tp = e->touches[0];
        self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(tp.clientX), keel::as<keel::f64>(tp.clientY)));
        self->hadEventSinceLastStep = true;
        return EM_TRUE;
    }

    static EM_BOOL OnTouchEnd(keel::i32 /*type*/, const EmscriptenTouchEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !self->touchActive) return EM_FALSE;
        if (e && e->numTouches > 0) {
            const EmscriptenTouchPoint& tp = e->touches[0];
            self->ui->OnMouseMove(self->ClientToPhysical(keel::as<keel::f64>(tp.clientX), keel::as<keel::f64>(tp.clientY)));
        }
        self->touchActive = false;
        self->ui->OnMouseUp(MouseButton::Left);
        self->hadEventSinceLastStep = true;
        return EM_TRUE;
    }

    static EM_BOOL OnKeyDown(keel::i32 /*type*/, const EmscriptenKeyboardEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;

        const KeyModifiers mods = BuildModifiers(e->ctrlKey, e->metaKey, e->shiftKey, e->altKey);
        self->ui->SetKeyModifiers(mods);

        const keel::StringRef code(e->code);
        const keel::StringRef key(e->key);
        const Key logicalKey = MapDomKey(code, key);
        if (logicalKey != Key::None) {
            // Defer Ctrl+V dispatch to the browser `paste` event so OS clipboard content is ingested synchronously
            if (!(mods.ctrl && logicalKey == Key::V)) {
                self->ui->OnKeyDown(logicalKey, mods);
            }
        }

        const bool isAsciiAlpha = (key.size() == 1u) &&
            ((key[0] >= 'a' && key[0] <= 'z') || (key[0] >= 'A' && key[0] <= 'Z'));
        const bool allowPlainOrAltGr = (!mods.ctrl && !mods.alt && !mods.super) ||
                                       (mods.ctrl && mods.alt && !mods.super && !isAsciiAlpha);
        if (allowPlainOrAltGr && IsPrintableUtf8SingleChar(key)) {
            self->ui->OnTextInput(key);
        }

        self->hadEventSinceLastStep = true;
        return ShouldPreventDefaultKey(logicalKey, mods) ? EM_TRUE : EM_FALSE;
    }

    static EM_BOOL OnKeyUp(keel::i32 /*type*/, const EmscriptenKeyboardEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || !e) return EM_FALSE;
        const KeyModifiers mods = BuildModifiers(e->ctrlKey, e->metaKey, e->shiftKey, e->altKey);
        self->ui->SetKeyModifiers(mods);
        const Key logicalKey = MapDomKey(keel::StringRef(e->code), keel::StringRef(e->key));
        if (logicalKey != Key::None) {
            self->ui->OnKeyUp(logicalKey, mods);
        }
        self->hadEventSinceLastStep = true;
        return EM_FALSE;
    }

    static EM_BOOL OnBlur(keel::i32 /*type*/, const EmscriptenFocusEvent* /*e*/, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui) return EM_FALSE;
        self->touchActive = false;
        self->ui->OnFocusLost();
        return EM_FALSE;
    }

    static EM_BOOL OnResize(keel::i32 /*type*/, const EmscriptenUiEvent* /*e*/, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (self) {
            self->SyncCanvasSize(true);
        }
        return EM_FALSE;
    }

    static EM_BOOL OnVisibilityChange(keel::i32 /*type*/, const EmscriptenVisibilityChangeEvent* e, void* ud) noexcept {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !e) return EM_FALSE;
        self->minimized = (e->hidden != 0);
        if (!self->minimized && self->ui) {
            self->ui->InvalidateAll();
            self->ui->RequestRepaint(2);
            self->hadEventSinceLastStep = true;
        }
        return EM_FALSE;
    }

    void UnregisterDomCallbacks() noexcept {
        keel::discard(emscripten_set_mousemove_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_mousedown_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_wheel_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_touchstart_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_touchmove_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_touchend_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_touchcancel_callback(kCanvasSelector, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, nullptr, EM_FALSE, nullptr));
        keel::discard(emscripten_set_visibilitychange_callback(nullptr, EM_FALSE, nullptr));
    }

    static void DispatchPasteThunk(void* ud, keel::StringRef text) {
        if (auto* self = static_cast<Impl*>(ud)) {
            self->OnDomPaste(text);
        }
    }

    static void DispatchDropThunk(void* ud, keel::ArrayRef<keel::String> paths, keel::f64 clientX, keel::f64 clientY) {
        auto* self = static_cast<Impl*>(ud);
        if (!self || !self->ui || paths.empty()) return;
        keel::Array<keel::StringRef> refs;
        refs.reserve(paths.size());
        for (keel::usize i = 0u; i < paths.size(); ++i) {
            refs.push_back(paths[i].as_ref());
        }
        self->ui->OnFilesDropped(refs.as_ref(), self->ClientToPhysical(clientX, clientY));
        self->wakeRequested = true;
        self->hadEventSinceLastStep = true;
        self->ui->RequestRepaint(2);
    }

    static void DispatchWakeThunk(void* ud) {
        auto* self = static_cast<Impl*>(ud);
        if (!self) return;
        self->wakeRequested = true;
        self->hadEventSinceLastStep = true;
        if (self->ui) {
            self->ui->RequestRepaint(2);
        }
    }

    void DestroyAll() noexcept {
        alive = false;
        UnregisterDomCallbacks();
        if (webglCtx > 0) {
            keel::discard(emscripten_webgl_destroy_context(webglCtx));
            webglCtx = 0;
        }
        ui = nullptr;
        callbacks = {};
        stepFn = {};
    }
};

EmscriptenPlatformWindow::EmscriptenPlatformWindow() noexcept
    : m_impl(keel::make_unique<Impl>()) {
}

EmscriptenPlatformWindow::~EmscriptenPlatformWindow() {
    Destroy();
}

bool EmscriptenPlatformWindow::IsRuntimeAvailable() noexcept {
    return true;
}

bool EmscriptenPlatformWindow::Create(
    const PlatformWindowDesc& desc,
    Context& ui,
    WindowHostCallbacks callbacks
) {
    if (!m_impl) return false;
    m_impl->DestroyAll();

    m_impl->ui = &ui;
    m_impl->callbacks = keel::move(callbacks);
    m_impl->highDpi = desc.highDpi;
    m_impl->vsync = desc.vsync;
    m_impl->logicalWidth = keel::max(desc.width, 64);
    m_impl->logicalHeight = keel::max(desc.height, 64);
    keel::f64 initDpr = desc.highDpi ? emscripten_get_device_pixel_ratio() : 1.0;
    if (initDpr <= 0.1 || initDpr > 8.0) {
        initDpr = 1.0;
    }
    m_impl->dpiScale = keel::as<keel::f32>(initDpr);
    m_impl->width = keel::max(64, keel::round_i32(keel::as<keel::f64>(m_impl->logicalWidth) * initDpr));
    m_impl->height = keel::max(64, keel::round_i32(keel::as<keel::f64>(m_impl->logicalHeight) * initDpr));
    m_impl->minimized = false;
    m_impl->skipRenderThisStep = false;
    m_impl->hadEventSinceLastStep = true;

    const keel::String titleStr = keel::String::from(desc.title.as_ref());
    emscripten_set_window_title(titleStr.c_str());

    // Size the HTML5 canvas to match CSS viewport * devicePixelRatio before creating WebGL2 context
    m_impl->SyncCanvasSize(false);
    keel::discard(emscripten_set_canvas_element_size(kCanvasSelector, m_impl->width, m_impl->height));

    if (desc.graphicsApi != GraphicsApi::None) {
        EmscriptenWebGLContextAttributes attrs{};
        emscripten_webgl_init_context_attributes(&attrs);
        attrs.alpha = EM_FALSE;
        attrs.depth = EM_FALSE;
        attrs.stencil = EM_TRUE;
        attrs.antialias = (desc.msaaSamples > 1) ? EM_TRUE : EM_FALSE;
        attrs.premultipliedAlpha = EM_FALSE;
        attrs.preserveDrawingBuffer = EM_FALSE;
        attrs.powerPreference = EM_WEBGL_POWER_PREFERENCE_HIGH_PERFORMANCE;
        attrs.failIfMajorPerformanceCaveat = EM_FALSE;
        attrs.majorVersion = 2;
        attrs.minorVersion = 0;

        m_impl->webglCtx = emscripten_webgl_create_context(kCanvasSelector, &attrs);
        if (m_impl->webglCtx <= 0) {
            keel::eprintln("[EmscriptenPlatformWindow] Failed to create WebGL 2.0 context on #canvas");
            m_impl->DestroyAll();
            return false;
        }
        if (emscripten_webgl_make_context_current(m_impl->webglCtx) != EMSCRIPTEN_RESULT_SUCCESS) {
            keel::eprintln("[EmscriptenPlatformWindow] emscripten_webgl_make_context_current() failed");
            m_impl->DestroyAll();
            return false;
        }
    }

    // Bind DOM mouse, touch, wheel, keyboard, resize, and visibility events
    Impl* rawImpl = m_impl.get();
    keel::discard(emscripten_set_mousemove_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnMouseMove));
    keel::discard(emscripten_set_mousedown_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnMouseDown));
    keel::discard(emscripten_set_mouseup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnMouseUp));
    keel::discard(emscripten_set_wheel_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnWheel));
    keel::discard(emscripten_set_touchstart_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnTouchStart));
    keel::discard(emscripten_set_touchmove_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnTouchMove));
    keel::discard(emscripten_set_touchend_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnTouchEnd));
    keel::discard(emscripten_set_touchcancel_callback(kCanvasSelector, rawImpl, EM_FALSE, &Impl::OnTouchEnd));
    keel::discard(emscripten_set_keydown_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnKeyDown));
    keel::discard(emscripten_set_keyup_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnKeyUp));
    keel::discard(emscripten_set_blur_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnBlur));
    keel::discard(emscripten_set_resize_callback(EMSCRIPTEN_EVENT_TARGET_WINDOW, rawImpl, EM_FALSE, &Impl::OnResize));
    keel::discard(emscripten_set_visibilitychange_callback(rawImpl, EM_FALSE, &Impl::OnVisibilityChange));

    g_pasteUserData = rawImpl;
    g_pasteCallback = &Impl::DispatchPasteThunk;
    g_dropCallback = &Impl::DispatchDropThunk;
    g_wakeCallback = &Impl::DispatchWakeThunk;
    guikit_js_install_paste_listener();
    guikit_js_install_drop_listener();

    ui.SetClipboardCallbacks(
        [rawImpl]() -> keel::String { return rawImpl->clipboardText.clone(); },
        [rawImpl](keel::StringRef txt) {
            rawImpl->clipboardText = keel::String::from(txt);
            WriteBrowserClipboardAsync(rawImpl->clipboardText.c_str(), rawImpl->clipboardText.size());
        }
    );

    m_impl->lastRenderNs = keel::monotonic_ns();
    m_impl->alive = true;
    return true;
}

void EmscriptenPlatformWindow::Destroy() noexcept {
    if (m_impl) {
        if (g_pasteUserData == m_impl.get()) {
            g_pasteUserData = nullptr;
            g_pasteCallback = nullptr;
            g_dropCallback = nullptr;
            g_wakeCallback = nullptr;
            g_importCallback = {};
        }
        m_impl->DestroyAll();
    }
}

bool EmscriptenPlatformWindow::PumpEvents(Context& ui, bool reactiveMode, keel::i32 sleepTimeoutMs) {
    if (!m_impl || !m_impl->alive) return false;
    m_impl->skipRenderThisStep = false;
    m_impl->SyncCanvasSize(true);

    if (m_impl->wakeRequested) {
        m_impl->wakeRequested = false;
        m_impl->hadEventSinceLastStep = true;
        ui.RequestRepaint(1);
    }

    const bool hadEvent = m_impl->hadEventSinceLastStep;
    m_impl->hadEventSinceLastStep = false;

    if (m_impl->minimized) {
        m_impl->skipRenderThisStep = true;
        return true;
    }

    if (reactiveMode && !hadEvent && !ui.NeedsRepaint()) {
        if (sleepTimeoutMs <= 0) {
            m_impl->skipRenderThisStep = true;
            return true;
        }
        const keel::u64 nowNs = keel::monotonic_ns();
        const keel::f64 elapsedMs = keel::as<keel::f64>(nowNs - m_impl->lastRenderNs) * 1e-6;
        if (elapsedMs < keel::as<keel::f64>(sleepTimeoutMs)) {
            m_impl->skipRenderThisStep = true;
            return true;
        }
    }

    m_impl->lastRenderNs = keel::monotonic_ns();
    return true;
}

void EmscriptenPlatformWindow::WakeUp() noexcept {
    if (m_impl) {
        m_impl->wakeRequested = true;
    }
}

bool EmscriptenPlatformWindow::UsesMainLoopCallback() const noexcept {
    return true;
}

void EmscriptenPlatformWindow::RunMainLoopCallback(keel::Function<bool()> stepFn) {
    if (!m_impl) return;
    m_impl->stepFn = keel::move(stepFn);
    emscripten_set_main_loop_arg(
        [](void* arg) {
            auto* impl = static_cast<Impl*>(arg);
            if (!impl || !impl->stepFn || !impl->stepFn()) {
                emscripten_cancel_main_loop();
            }
        },
        m_impl.get(),
        0,
        true
    );
}

bool EmscriptenPlatformWindow::MakeContextCurrent() noexcept {
    if (!m_impl || m_impl->webglCtx <= 0) return true;
    return emscripten_webgl_make_context_current(m_impl->webglCtx) == EMSCRIPTEN_RESULT_SUCCESS;
}

void EmscriptenPlatformWindow::SwapBuffers() noexcept {
    // WebGL presents automatically at the end of the requestAnimationFrame callback.
}

GlProcAddressFn EmscriptenPlatformWindow::GetGlProcAddressFn() const noexcept {
    return (m_impl && m_impl->webglCtx > 0) ? &EmscriptenGlProcSentinel : nullptr;
}

keel::i32 EmscriptenPlatformWindow::GetFramebufferWidth() const noexcept {
    return m_impl ? m_impl->width : 0;
}

keel::i32 EmscriptenPlatformWindow::GetFramebufferHeight() const noexcept {
    return m_impl ? m_impl->height : 0;
}

keel::i32 EmscriptenPlatformWindow::GetLogicalWidth() const noexcept {
    return m_impl ? m_impl->logicalWidth : 0;
}

keel::i32 EmscriptenPlatformWindow::GetLogicalHeight() const noexcept {
    return m_impl ? m_impl->logicalHeight : 0;
}

keel::f32 EmscriptenPlatformWindow::GetDpiScale() const noexcept {
    return m_impl ? m_impl->dpiScale : 1.0f;
}

keel::f32 EmscriptenPlatformWindow::GetDisplayPixelsPerMm() const noexcept {
    return (96.0f * GetDpiScale()) / 25.4f;
}

bool EmscriptenPlatformWindow::IsMinimized() const noexcept {
    return m_impl ? m_impl->minimized : false;
}

bool EmscriptenPlatformWindow::ShouldRenderFrame() const noexcept {
    return m_impl && m_impl->alive && !m_impl->minimized && !m_impl->skipRenderThisStep;
}

bool EmscriptenPlatformWindow::IsLiveResizeFrame() const noexcept {
    return false;
}

bool EmscriptenPlatformWindow::IsVsyncEnabled() const noexcept {
    return m_impl ? m_impl->vsync : true;
}

void EmscriptenPlatformWindow::SetVsyncEnabled(bool enabled) noexcept {
    if (m_impl) {
        m_impl->vsync = enabled;
    }
}

void EmscriptenPlatformWindow::SetCursor(CursorType cursor) noexcept {
    if (!m_impl || cursor == m_impl->activeCursor) return;
    m_impl->activeCursor = cursor;
    const keel::StringRef css = MapCssCursor(cursor);
    guikit_js_set_cursor(css.data(), keel::as<keel::i32>(css.size()));
}

void EmscriptenPlatformWindow::OpenUrl(keel::StringRef url) const noexcept {
    if (url.empty()) return;
    const keel::String urlStr = keel::String::from(url);
    guikit_js_open_url(urlStr.c_str(), keel::as<keel::i32>(urlStr.size()));
}

void EmscriptenPlatformWindow::SetTitle(keel::StringRef title) noexcept {
    const keel::String titleStr = keel::String::from(title);
    emscripten_set_window_title(titleStr.c_str());
}

bool EmscriptenPlatformWindow::SupportsMultiWindow() const noexcept {
    return false;
}

bool EmscriptenPlatformWindow::SupportsWindowClose() const noexcept {
    return false;
}

bool EmscriptenPlatformWindow::SupportsCustomTitleBar() const noexcept {
    return false;
}

bool EmscriptenPlatformWindow::SupportsFileDialogs() const noexcept {
    return false;
}

FileDialogResult EmscriptenPlatformWindow::ShowFileDialog(const FileDialogOptions&) {
    return FileDialogResult{.accepted = false, .supported = false, .paths = {}};
}

MessageBoxChoice EmscriptenPlatformWindow::ShowMessageBox(const MessageBoxOptions& opts) {
    const char* ptr = opts.message.data() ? opts.message.data() : "";
    const keel::i32 len = keel::as<keel::i32>(opts.message.size());
    if (opts.buttons == MessageBoxButtons::Ok) {
        guikit_js_alert(ptr, len);
        return MessageBoxChoice::Ok;
    }
    const keel::i32 ok = guikit_js_confirm(ptr, len);
    if (ok != 0) {
        return (opts.buttons == MessageBoxButtons::YesNo || opts.buttons == MessageBoxButtons::YesNoCancel)
            ? MessageBoxChoice::Yes
            : MessageBoxChoice::Ok;
    }
    return (opts.buttons == MessageBoxButtons::YesNo) ? MessageBoxChoice::No : MessageBoxChoice::Cancel;
}

bool EmscriptenPlatformWindow::SupportsVirtualFileTransfer() const noexcept {
    return true;
}

void EmscriptenPlatformWindow::ImportVirtualFilesAsync(
    keel::StringRef destDir,
    keel::ArrayRef<FileDialogFilter> filters,
    bool allowMultiple,
    keel::Function<void(FileDialogResult)> onDone
) {
    if (g_importCallback) {
        auto prev = keel::move(g_importCallback);
        g_importCallback = {};
        prev(FileDialogResult{.accepted = false, .supported = true, .paths = {}});
    }
    if (!destDir.empty()) {
        g_importDestDir = keel::path_normalize(destDir);
    } else if (keel::fs_is_dir("/examples")) {
        g_importDestDir = keel::String::from("/examples");
    } else {
        g_importDestDir = keel::String::from("/");
    }
    keel::discard(keel::fs_create_dirs(g_importDestDir.as_ref()));
    g_importPaths.clear();
    g_importCallback = keel::move(onDone);

    const keel::String accept = BuildHtmlAcceptAttribute(filters);
    guikit_js_open_file_input(
        accept.data(),
        keel::as<keel::i32>(accept.size()),
        allowMultiple ? 1 : 0
    );
}

bool EmscriptenPlatformWindow::DownloadVirtualFileToHost(
    keel::StringRef vfsPath,
    keel::StringRef suggestedName
) const {
    if (vfsPath.empty()) {
        return false;
    }
    auto dataRes = keel::fs_read_file(vfsPath);
    if (!dataRes.is_ok()) {
        return false;
    }
    const keel::StringRef base = !suggestedName.empty() ? suggestedName : keel::path_basename(vfsPath);
    const keel::String fileName = base.empty() ? keel::String::from("download.bin") : keel::String::from(base);
    const auto& bytes = dataRes.value();
    guikit_js_download_file(
        fileName.c_str(),
        keel::as<keel::i32>(fileName.size()),
        bytes.data(),
        keel::as<keel::i32>(bytes.size())
    );
    return true;
}

void EmscriptenPlatformWindow::SyncVirtualFilesystem() const noexcept {
    guikit_js_schedule_idbfs_sync();
}

keel::StringRef EmscriptenPlatformWindow::GetPlatformName() const noexcept {
    return "Emscripten + WebGL2";
}

#else // !__EMSCRIPTEN__

struct EmscriptenPlatformWindow::Impl {};

EmscriptenPlatformWindow::EmscriptenPlatformWindow() noexcept = default;
EmscriptenPlatformWindow::~EmscriptenPlatformWindow() = default;
bool EmscriptenPlatformWindow::IsRuntimeAvailable() noexcept { return false; }
bool EmscriptenPlatformWindow::Create(const PlatformWindowDesc&, Context&, WindowHostCallbacks) { return false; }
void EmscriptenPlatformWindow::Destroy() noexcept {}
bool EmscriptenPlatformWindow::PumpEvents(Context&, bool, keel::i32) { return false; }
void EmscriptenPlatformWindow::WakeUp() noexcept {}
bool EmscriptenPlatformWindow::UsesMainLoopCallback() const noexcept { return false; }
void EmscriptenPlatformWindow::RunMainLoopCallback(keel::Function<bool()>) {}
bool EmscriptenPlatformWindow::MakeContextCurrent() noexcept { return false; }
void EmscriptenPlatformWindow::SwapBuffers() noexcept {}
GlProcAddressFn EmscriptenPlatformWindow::GetGlProcAddressFn() const noexcept { return nullptr; }
keel::i32 EmscriptenPlatformWindow::GetFramebufferWidth() const noexcept { return 0; }
keel::i32 EmscriptenPlatformWindow::GetFramebufferHeight() const noexcept { return 0; }
keel::i32 EmscriptenPlatformWindow::GetLogicalWidth() const noexcept { return 0; }
keel::i32 EmscriptenPlatformWindow::GetLogicalHeight() const noexcept { return 0; }
keel::f32 EmscriptenPlatformWindow::GetDpiScale() const noexcept { return 1.0f; }
keel::f32 EmscriptenPlatformWindow::GetDisplayPixelsPerMm() const noexcept { return 96.0f / 25.4f; }
bool EmscriptenPlatformWindow::IsMinimized() const noexcept { return false; }
bool EmscriptenPlatformWindow::ShouldRenderFrame() const noexcept { return false; }
bool EmscriptenPlatformWindow::IsLiveResizeFrame() const noexcept { return false; }
bool EmscriptenPlatformWindow::IsVsyncEnabled() const noexcept { return true; }
void EmscriptenPlatformWindow::SetVsyncEnabled(bool) noexcept {}
void EmscriptenPlatformWindow::SetCursor(CursorType) noexcept {}
void EmscriptenPlatformWindow::OpenUrl(keel::StringRef) const noexcept {}
void EmscriptenPlatformWindow::SetTitle(keel::StringRef) noexcept {}
bool EmscriptenPlatformWindow::SupportsMultiWindow() const noexcept { return false; }
bool EmscriptenPlatformWindow::SupportsWindowClose() const noexcept { return false; }
bool EmscriptenPlatformWindow::SupportsCustomTitleBar() const noexcept { return false; }
bool EmscriptenPlatformWindow::SupportsFileDialogs() const noexcept { return false; }
FileDialogResult EmscriptenPlatformWindow::ShowFileDialog(const FileDialogOptions&) { return {.accepted = false, .supported = false, .paths = {}}; }
MessageBoxChoice EmscriptenPlatformWindow::ShowMessageBox(const MessageBoxOptions&) { return MessageBoxChoice::Cancel; }
bool EmscriptenPlatformWindow::SupportsVirtualFileTransfer() const noexcept { return false; }
void EmscriptenPlatformWindow::ImportVirtualFilesAsync(
    keel::StringRef,
    keel::ArrayRef<FileDialogFilter>,
    bool,
    keel::Function<void(FileDialogResult)> onDone
) {
    if (onDone) {
        onDone(FileDialogResult{.accepted = false, .supported = false, .paths = {}});
    }
}
bool EmscriptenPlatformWindow::DownloadVirtualFileToHost(keel::StringRef, keel::StringRef) const { return false; }
void EmscriptenPlatformWindow::SyncVirtualFilesystem() const noexcept {}
keel::StringRef EmscriptenPlatformWindow::GetPlatformName() const noexcept { return "Emscripten (Unavailable)"; }

#endif // __EMSCRIPTEN__

} // namespace guikit::native
