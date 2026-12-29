#pragma once

#include <cstdint>

#include "kumikokit/geometry.h"

namespace kumiko {

enum class MouseKind { Move, Down, Up, Leave, Wheel };
enum class MouseButton { None, Left, Middle, Right };

struct MouseEvent {
  MouseKind kind;
  Point pos;  // logical
  MouseButton button = MouseButton::None;
  float wheel_delta = 0;  // in wheel lines, positive = up
  // Click count for MouseKind::Down: 1 is a single click, 2 double, 3
  // triple, and 4, 5, ... continuing fast clicks. It is 0 for Up, Move,
  // Leave and Wheel. A hand-built Down left at 0 is treated as a single
  // click.
  int click_count = 0;
};

enum class KeyKind { Down, Char, Up };

struct KeyEvent {
  KeyKind kind;
  char32_t ch = 0;     // KeyKind::Char only
  uint32_t vk = 0;     // platform virtual key, KeyKind::Down/Up
  bool ctrl = false;
  bool alt = false;
  bool shift = false;
  // Platform shortcut modifier: Ctrl on win32/X11/Wayland, Command on
  // macOS and Haiku. Widgets use accel for keyboard shortcuts so the
  // native editing chords (Cmd+C/V/X/A on macOS/Haiku, Ctrl elsewhere)
  // work on every backend.
  bool accel = false;
  // True when this Down repeats a key that is still held. The initial press
  // of a key has false.
  bool repeat = false;
};

// Well-known virtual keys (mapped per platform; values are kumikokit-internal).
enum Key : uint32_t {
  kKeyBackspace = 0x1000,
  kKeyEnter,
  kKeyEscape,
  kKeyDelete,
  kKeyLeft,
  kKeyRight,
  kKeyHome,
  kKeyEnd,
  kKeyPageUp,
  kKeyPageDown,
  kKeyTab,
  kKeySpace,
  kKeyUp,
  kKeyDown,
  // Sent by the X11 and Wayland backends for XKB_KEY_F10. Windows, macOS
  // and Haiku leave F10 to their native menu bars and never send it.
  kKeyF10,
};
// vk values for printable keys are platform-native but normalized so that
// letters A-Z are always uppercase on every backend (keyboard shortcuts
// compare against 'A'..'Z' regardless of shift state).

}  // namespace kumiko
