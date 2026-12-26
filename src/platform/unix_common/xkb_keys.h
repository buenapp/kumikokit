#pragma once

// Shared keyboard helpers for the Unix backends (XCB, Wayland): xkbcommon
// keysym → kumiko vk mapping and UTF-8 → Char event decoding, so both
// backends emit identical key semantics.

#include <xkbcommon/xkbcommon.h>

#include "kumikokit/window.h"

namespace kumiko::unix {

inline uint32_t map_keysym(xkb_keysym_t sym) {
  switch (sym) {
    case XKB_KEY_BackSpace: return kKeyBackspace;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter: return kKeyEnter;
    case XKB_KEY_Escape: return kKeyEscape;
    case XKB_KEY_Delete:
    case XKB_KEY_KP_Delete: return kKeyDelete;
    case XKB_KEY_Left:
    case XKB_KEY_KP_Left: return kKeyLeft;
    case XKB_KEY_Right:
    case XKB_KEY_KP_Right: return kKeyRight;
    case XKB_KEY_Home:
    case XKB_KEY_KP_Home: return kKeyHome;
    case XKB_KEY_End:
    case XKB_KEY_KP_End: return kKeyEnd;
    case XKB_KEY_Prior:
    case XKB_KEY_KP_Prior: return kKeyPageUp;
    case XKB_KEY_Next:
    case XKB_KEY_KP_Next: return kKeyPageDown;
    case XKB_KEY_Tab:
    case XKB_KEY_ISO_Left_Tab: return kKeyTab;  // Shift+Tab
    case XKB_KEY_space: return kKeySpace;
    case XKB_KEY_Up:
    case XKB_KEY_KP_Up: return kKeyUp;
    case XKB_KEY_Down:
    case XKB_KEY_KP_Down: return kKeyDown;
    case XKB_KEY_F10: return kKeyF10;
    default:
      // Fold a-z to the uppercase vk used by win32, so shortcuts compare
      // uniformly regardless of shift state.
      if (sym >= XKB_KEY_a && sym <= XKB_KEY_z) return sym - 0x20;
      return sym;
  }
}

// Decodes a UTF-8 buffer and emits one KeyKind::Char event per codepoint.
// Stops when `still_open()` is false: each event may delete the window and
// the delegate with it.
template <typename StillOpen>
void emit_utf8_chars(WindowDelegate& delegate, const char* buf, int n,
                     bool ctrl, bool alt, bool shift, StillOpen still_open) {
  const char* p = buf;
  const char* end = buf + n;
  while (p < end && still_open()) {
    char32_t cp;
    uint8_t c = static_cast<uint8_t>(*p);
    if (c < 0x80) {
      cp = c;
      p += 1;
    } else if ((c & 0xE0) == 0xC0) {
      cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
      p += 2;
    } else if ((c & 0xF0) == 0xE0) {
      cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
      p += 3;
    } else {
      cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
           ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
      p += 4;
    }
    delegate.on_key({KeyKind::Char, cp, 0, ctrl, alt, shift});
  }
}

}  // namespace kumiko::unix
