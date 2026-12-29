#pragma once

#include <cmath>
#include <cstdint>

#include "kumikokit/events.h"
#include "kumikokit/geometry.h"

namespace kumiko::platform {

// Fallbacks used when no desktop setting is available (Wayland, and X11
// without an XSETTINGS value). 500 ms and 4 logical pixels match the old
// TextArea timing.
inline constexpr uint32_t kDefaultDoubleClickTimeMs = 500;
inline constexpr float kDefaultDoubleClickDistance = 4.0f;

// Maximum time and per-axis movement between clicks in one sequence.
// Positions and distances must use the same unit; callers pick logical or
// physical pixels to match their event source.
struct ClickThresholds {
  uint32_t time_ms = kDefaultDoubleClickTimeMs;
  float max_dx = kDefaultDoubleClickDistance;
  float max_dy = kDefaultDoubleClickDistance;
};

// Win32 reports the full width and height of a double-click rectangle
// centered on the first click.
inline ClickThresholds thresholds_from_rectangle(uint32_t time_ms,
                                                 float width, float height) {
  return {time_ms, width > 0 ? width * 0.5f : 0.0f,
          height > 0 ? height * 0.5f : 0.0f};
}

// Shared plain click counter for backends without native click counts.
// A sequence restarts at 1 after a slow click, movement beyond the
// thresholds, a different button, or a different window.
class ClickCounter {
 public:
  int press(uint32_t time_ms, Point pos, MouseButton button,
            uintptr_t window, const ClickThresholds& thresholds) {
    const uint32_t elapsed = time_ms - last_time_ms_;  // wraps at 2^32
    const bool continues =
        valid_ && button == button_ && window == window_ &&
        elapsed <= thresholds.time_ms &&
        std::fabs(pos.x - x_) <= thresholds.max_dx &&
        std::fabs(pos.y - y_) <= thresholds.max_dy;
    count_ = continues ? count_ + 1 : 1;
    valid_ = true;
    last_time_ms_ = time_ms;
    x_ = pos.x;
    y_ = pos.y;
    button_ = button;
    window_ = window;
    return count_;
  }

  void reset() {
    valid_ = false;
    count_ = 0;
  }

 private:
  bool valid_ = false;
  uint32_t last_time_ms_ = 0;
  float x_ = 0, y_ = 0;
  MouseButton button_ = MouseButton::None;
  uintptr_t window_ = 0;
  int count_ = 0;
};

}  // namespace kumiko::platform
