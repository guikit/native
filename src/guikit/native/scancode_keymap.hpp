#pragma once

#include "guikit/input/keymap.hpp"
#include "keel/core.h"

namespace guikit::native::scancode_detail {

/// Maps an IBM PC AT Scan Code Set 1 / Linux `evdev` (`xkbKeycode - 8`) printable main-block code
/// (`0x02..0x35`, plus ISO `0x56`) to a layout-independent `guikit::Key`.
/// Shared across Linux (`X11` & `Wayland`) and `Win32` (`WM_KEYDOWN` / `WM_KEYUP` non-extended `lParam` bits 16..23).
[[nodiscard]] constexpr Key MapPcSet1PrintableScanCode(keel::u32 scancode) noexcept {
    switch (scancode) {
        case 0x02u: return Key::Digit1;       // KEY_1
        case 0x03u: return Key::Digit2;       // KEY_2
        case 0x04u: return Key::Digit3;       // KEY_3
        case 0x05u: return Key::Digit4;       // KEY_4
        case 0x06u: return Key::Digit5;       // KEY_5
        case 0x07u: return Key::Digit6;       // KEY_6
        case 0x08u: return Key::Digit7;       // KEY_7
        case 0x09u: return Key::Digit8;       // KEY_8
        case 0x0Au: return Key::Digit9;       // KEY_9
        case 0x0Bu: return Key::Digit0;       // KEY_0
        case 0x0Cu: return Key::Minus;        // KEY_MINUS
        case 0x0Du: return Key::Equal;        // KEY_EQUAL

        case 0x10u: return Key::Q;            // KEY_Q
        case 0x11u: return Key::W;            // KEY_W
        case 0x12u: return Key::E;            // KEY_E
        case 0x13u: return Key::R;            // KEY_R
        case 0x14u: return Key::T;            // KEY_T
        case 0x15u: return Key::Y;            // KEY_Y
        case 0x16u: return Key::U;            // KEY_U
        case 0x17u: return Key::I;            // KEY_I
        case 0x18u: return Key::O;            // KEY_O
        case 0x19u: return Key::P;            // KEY_P
        case 0x1Au: return Key::LeftBracket;  // KEY_LEFTBRACE
        case 0x1Bu: return Key::RightBracket; // KEY_RIGHTBRACE

        case 0x1Eu: return Key::A;            // KEY_A
        case 0x1Fu: return Key::S;            // KEY_S
        case 0x20u: return Key::D;            // KEY_D
        case 0x21u: return Key::F;            // KEY_F
        case 0x22u: return Key::G;            // KEY_G
        case 0x23u: return Key::H;            // KEY_H
        case 0x24u: return Key::J;            // KEY_J
        case 0x25u: return Key::K;            // KEY_K
        case 0x26u: return Key::L;            // KEY_L
        case 0x27u: return Key::Semicolon;    // KEY_SEMICOLON
        case 0x28u: return Key::Apostrophe;   // KEY_APOSTROPHE
        case 0x29u: return Key::Grave;        // KEY_GRAVE
        case 0x2Bu: return Key::Backslash;    // KEY_BACKSLASH

        case 0x2Cu: return Key::Z;            // KEY_Z
        case 0x2Du: return Key::X;            // KEY_X
        case 0x2Eu: return Key::C;            // KEY_C
        case 0x2Fu: return Key::V;            // KEY_V
        case 0x30u: return Key::B;            // KEY_B
        case 0x31u: return Key::N;            // KEY_N
        case 0x32u: return Key::M;            // KEY_M
        case 0x33u: return Key::Comma;        // KEY_COMMA
        case 0x34u: return Key::Period;       // KEY_DOT
        case 0x35u: return Key::Slash;        // KEY_SLASH
        case 0x56u: return Key::Backslash;    // KEY_102ND / OEM_102
        default:    return Key::None;
    }
}

} // namespace guikit::native::scancode_detail
