#pragma once

#include "../scancode_keymap.hpp"
#include "guikit/input/keymap.hpp"
#include "keel/core.h"

namespace guikit::native::linux_detail {

/// Maps non-printable control, navigation, keypad, and function X11/XKB keysyms to `Key`.
[[nodiscard]] inline Key MapLinuxControlKeySym(keel::u32 sym) noexcept {
    switch (sym) {
        case 0xFF63u:
        case 0xFF9Eu: return Key::Insert;        // XK_Insert / XK_KP_Insert
        case 0xFF08u: return Key::Backspace;     // XK_BackSpace
        case 0xFFFFu:
        case 0xFF9Fu: return Key::Delete;        // XK_Delete / XK_KP_Delete
        case 0xFF0Du: return Key::Enter;         // XK_Return
        case 0xFF8Du: return Key::NumpadEnter;   // XK_KP_Enter
        case 0xFF1Bu: return Key::Escape;        // XK_Escape
        case 0xFF09u:
        case 0xFE20u: return Key::Tab;           // XK_Tab / XK_ISO_Left_Tab
        case 0x0020u: return Key::Space;         // XK_space
        case 0xFFE5u: return Key::CapsLock;      // XK_Caps_Lock
        case 0xFF61u:
        case 0xFD1Du: return Key::PrintScreen;   // XK_Print / XK_3270_PrintScreen
        case 0xFF13u: return Key::Pause;         // XK_Pause

        case 0xFF51u:
        case 0xFF96u: return Key::Left;          // XK_Left / XK_KP_Left
        case 0xFF53u:
        case 0xFF98u: return Key::Right;         // XK_Right / XK_KP_Right
        case 0xFF50u:
        case 0xFF95u: return Key::Home;          // XK_Home / XK_KP_Home
        case 0xFF57u:
        case 0xFF9Cu: return Key::End;           // XK_End / XK_KP_End
        case 0xFF52u:
        case 0xFF97u: return Key::Up;            // XK_Up / XK_KP_Up
        case 0xFF54u:
        case 0xFF99u: return Key::Down;          // XK_Down / XK_KP_Down
        case 0xFF55u:
        case 0xFF9Au: return Key::PageUp;        // XK_Page_Up / XK_KP_Page_Up
        case 0xFF56u:
        case 0xFF9Bu: return Key::PageDown;      // XK_Page_Down / XK_KP_Page_Down

        case 0xFFB0u: return Key::Numpad0;
        case 0xFFB1u: return Key::Numpad1;
        case 0xFFB2u: return Key::Numpad2;
        case 0xFFB3u: return Key::Numpad3;
        case 0xFFB4u: return Key::Numpad4;
        case 0xFFB5u: return Key::Numpad5;
        case 0xFFB6u: return Key::Numpad6;
        case 0xFFB7u: return Key::Numpad7;
        case 0xFFB8u: return Key::Numpad8;
        case 0xFFB9u: return Key::Numpad9;
        case 0xFFABu: return Key::NumpadAdd;
        case 0xFFADu: return Key::NumpadSubtract;
        case 0xFFAAu: return Key::NumpadMultiply;
        case 0xFFAFu: return Key::NumpadDivide;
        case 0xFFAEu: return Key::NumpadDecimal;

        case 0xFFBEu: return Key::F1;
        case 0xFFBFu: return Key::F2;
        case 0xFFC0u: return Key::F3;
        case 0xFFC1u: return Key::F4;
        case 0xFFC2u: return Key::F5;
        case 0xFFC3u: return Key::F6;
        case 0xFFC4u: return Key::F7;
        case 0xFFC5u: return Key::F8;
        case 0xFFC6u: return Key::F9;
        case 0xFFC7u: return Key::F10;
        case 0xFFC8u: return Key::F11;
        case 0xFFC9u: return Key::F12;
        default:      return Key::None;
    }
}

/// Maps an X11 KeySym / XKB keysym (identical numeric standard) to a GuiKit logical `Key`.
[[nodiscard]] inline Key MapLinuxKeySym(keel::u32 sym) noexcept {
    if (const Key ctrl = MapLinuxControlKeySym(sym); ctrl != Key::None) {
        return ctrl;
    }
    switch (sym) {
        case 'a': case 'A': return Key::A;
        case 'b': case 'B': return Key::B;
        case 'c': case 'C': return Key::C;
        case 'd': case 'D': return Key::D;
        case 'e': case 'E': return Key::E;
        case 'f': case 'F': return Key::F;
        case 'g': case 'G': return Key::G;
        case 'h': case 'H': return Key::H;
        case 'i': case 'I': return Key::I;
        case 'j': case 'J': return Key::J;
        case 'k': case 'K': return Key::K;
        case 'l': case 'L': return Key::L;
        case 'm': case 'M': return Key::M;
        case 'n': case 'N': return Key::N;
        case 'o': case 'O': return Key::O;
        case 'p': case 'P': return Key::P;
        case 'q': case 'Q': return Key::Q;
        case 'r': case 'R': return Key::R;
        case 's': case 'S': return Key::S;
        case 't': case 'T': return Key::T;
        case 'u': case 'U': return Key::U;
        case 'v': case 'V': return Key::V;
        case 'w': case 'W': return Key::W;
        case 'x': case 'X': return Key::X;
        case 'y': case 'Y': return Key::Y;
        case 'z': case 'Z': return Key::Z;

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

        case '-': case '_': return Key::Minus;
        case '=': case '+': return Key::Equal;
        case '[': case '{': return Key::LeftBracket;
        case ']': case '}': return Key::RightBracket;
        case '\\': case '|': return Key::Backslash;
        case ';': case ':': return Key::Semicolon;
        case '\'': case '"': return Key::Apostrophe;
        case '`': case '~': return Key::Grave;
        case ',': case '<': return Key::Comma;
        case '.': case '>': return Key::Period;
        case '/': case '?': return Key::Slash;
        default: return Key::None;
    }
}

/// Resolves an X11/XKB hardware keycode (`evdev + 8`) + keysym pair into a layout-independent `Key`.
/// Control/navigation/numpad/F-keys honor XKB remaps (`CapsLock -> Escape`, `NumLock`), while letters,
/// digits, and punctuation always use physical scancodes so shortcuts work across EN / RU / DE / FR layouts.
[[nodiscard]] inline Key MapLinuxKey(keel::u32 xkbKeycode, keel::u32 sym) noexcept {
    if (const Key ctrl = MapLinuxControlKeySym(sym); ctrl != Key::None) {
        return ctrl;
    }
    if (xkbKeycode >= 8u) {
        if (const Key phys = scancode_detail::MapPcSet1PrintableScanCode(xkbKeycode - 8u); phys != Key::None) {
            return phys;
        }
    }
    return MapLinuxKeySym(sym);
}

} // namespace guikit::native::linux_detail
