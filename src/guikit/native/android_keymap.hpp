#pragma once

#include "guikit/input/keymap.hpp"
#include "keel/core.h"

namespace guikit::native::android_detail {

// Android NDK <android/keycodes.h> ABI-stable keycode constants.
inline constexpr keel::i32 kKeycodeBack          = 4;
inline constexpr keel::i32 kKeycode0             = 7;
inline constexpr keel::i32 kKeycode9             = 16;
inline constexpr keel::i32 kKeycodeDpadUp        = 19;
inline constexpr keel::i32 kKeycodeDpadDown      = 20;
inline constexpr keel::i32 kKeycodeDpadLeft      = 21;
inline constexpr keel::i32 kKeycodeDpadRight     = 22;
inline constexpr keel::i32 kKeycodeA             = 29;
inline constexpr keel::i32 kKeycodeZ             = 54;
inline constexpr keel::i32 kKeycodeComma         = 55;
inline constexpr keel::i32 kKeycodePeriod        = 56;
inline constexpr keel::i32 kKeycodeTab           = 61;
inline constexpr keel::i32 kKeycodeSpace         = 62;
inline constexpr keel::i32 kKeycodeEnter         = 66;
inline constexpr keel::i32 kKeycodeDel           = 67; // Backspace
inline constexpr keel::i32 kKeycodeGrave         = 68;
inline constexpr keel::i32 kKeycodeMinus         = 69;
inline constexpr keel::i32 kKeycodeEquals        = 70;
inline constexpr keel::i32 kKeycodeLeftBracket   = 71;
inline constexpr keel::i32 kKeycodeRightBracket  = 72;
inline constexpr keel::i32 kKeycodeBackslash     = 73;
inline constexpr keel::i32 kKeycodeSemicolon     = 74;
inline constexpr keel::i32 kKeycodeApostrophe    = 75;
inline constexpr keel::i32 kKeycodeSlash         = 76;
inline constexpr keel::i32 kKeycodePageUp        = 92;
inline constexpr keel::i32 kKeycodePageDown      = 93;
inline constexpr keel::i32 kKeycodeEscape        = 111;
inline constexpr keel::i32 kKeycodeForwardDel    = 112; // Delete
inline constexpr keel::i32 kKeycodeCapsLock      = 115;
inline constexpr keel::i32 kKeycodeSysrq         = 120;
inline constexpr keel::i32 kKeycodeBreak         = 121;
inline constexpr keel::i32 kKeycodeMoveHome      = 122;
inline constexpr keel::i32 kKeycodeMoveEnd       = 123;
inline constexpr keel::i32 kKeycodeInsert        = 124;
inline constexpr keel::i32 kKeycodeF1            = 131;
inline constexpr keel::i32 kKeycodeF12           = 142;
inline constexpr keel::i32 kKeycodeNumpad0       = 144;
inline constexpr keel::i32 kKeycodeNumpad9       = 153;
inline constexpr keel::i32 kKeycodeNumpadDivide  = 154;
inline constexpr keel::i32 kKeycodeNumpadMultiply = 155;
inline constexpr keel::i32 kKeycodeNumpadSubtract = 156;
inline constexpr keel::i32 kKeycodeNumpadAdd     = 157;
inline constexpr keel::i32 kKeycodeNumpadDot     = 158;
inline constexpr keel::i32 kKeycodeNumpadEnter   = 160;

// Android NDK <android/input.h> meta state bitmasks.
inline constexpr keel::i32 kMetaAltOn            = 0x02;
inline constexpr keel::i32 kMetaShiftOn          = 0x01;
inline constexpr keel::i32 kMetaCtrlOn           = 0x1000;
inline constexpr keel::i32 kMetaMetaOn           = 0x10000;

[[nodiscard]] constexpr KeyModifiers MapAndroidMetaState(keel::i32 metaState) noexcept {
    return KeyModifiers{
        .ctrl  = (metaState & kMetaCtrlOn) != 0,
        .shift = (metaState & kMetaShiftOn) != 0,
        .alt   = (metaState & kMetaAltOn) != 0,
        .super = (metaState & kMetaMetaOn) != 0
    };
}

[[nodiscard]] constexpr Key MapAndroidKeyCode(keel::i32 keyCode) noexcept {
    if (keyCode >= kKeycodeA && keyCode <= kKeycodeZ) {
        return keel::from_underlying<Key>(
            keel::as<keel::u16>(Key::A) + keel::as<keel::u16>(keyCode - kKeycodeA)
        );
    }
    if (keyCode >= kKeycode0 && keyCode <= kKeycode9) {
        return keel::from_underlying<Key>(
            keel::as<keel::u16>(Key::Digit0) + keel::as<keel::u16>(keyCode - kKeycode0)
        );
    }
    if (keyCode >= kKeycodeF1 && keyCode <= kKeycodeF12) {
        return keel::from_underlying<Key>(
            keel::as<keel::u16>(Key::F1) + keel::as<keel::u16>(keyCode - kKeycodeF1)
        );
    }
    if (keyCode >= kKeycodeNumpad0 && keyCode <= kKeycodeNumpad9) {
        return keel::from_underlying<Key>(
            keel::as<keel::u16>(Key::Numpad0) + keel::as<keel::u16>(keyCode - kKeycodeNumpad0)
        );
    }

    switch (keyCode) {
        case kKeycodeBack:           return Key::Escape;
        case kKeycodeEscape:         return Key::Escape;
        case kKeycodeTab:            return Key::Tab;
        case kKeycodeSpace:          return Key::Space;
        case kKeycodeEnter:          return Key::Enter;
        case kKeycodeDel:            return Key::Backspace;
        case kKeycodeForwardDel:     return Key::Delete;
        case kKeycodeInsert:         return Key::Insert;
        case kKeycodeCapsLock:       return Key::CapsLock;
        case kKeycodeSysrq:          return Key::PrintScreen;
        case kKeycodeBreak:          return Key::Pause;

        case kKeycodeDpadUp:         return Key::Up;
        case kKeycodeDpadDown:       return Key::Down;
        case kKeycodeDpadLeft:       return Key::Left;
        case kKeycodeDpadRight:      return Key::Right;
        case kKeycodeMoveHome:       return Key::Home;
        case kKeycodeMoveEnd:        return Key::End;
        case kKeycodePageUp:         return Key::PageUp;
        case kKeycodePageDown:       return Key::PageDown;

        case kKeycodeMinus:          return Key::Minus;
        case kKeycodeEquals:         return Key::Equal;
        case kKeycodeLeftBracket:    return Key::LeftBracket;
        case kKeycodeRightBracket:   return Key::RightBracket;
        case kKeycodeBackslash:      return Key::Backslash;
        case kKeycodeSemicolon:      return Key::Semicolon;
        case kKeycodeApostrophe:     return Key::Apostrophe;
        case kKeycodeGrave:          return Key::Grave;
        case kKeycodeComma:          return Key::Comma;
        case kKeycodePeriod:         return Key::Period;
        case kKeycodeSlash:          return Key::Slash;

        case kKeycodeNumpadDivide:   return Key::NumpadDivide;
        case kKeycodeNumpadMultiply: return Key::NumpadMultiply;
        case kKeycodeNumpadSubtract: return Key::NumpadSubtract;
        case kKeycodeNumpadAdd:      return Key::NumpadAdd;
        case kKeycodeNumpadDot:      return Key::NumpadDecimal;
        case kKeycodeNumpadEnter:    return Key::NumpadEnter;
        default:                     return Key::None;
    }
}

} // namespace guikit::native::android_detail
