#pragma once

#include <string_view>

#include "kumikokit/canvas.h"

namespace kumiko {

// Custom event-time text metrics provider. The platform raster layer
// supplies native metrics by default so hit-testing, layout and caret
// placement agree with the glyphs Canvas draws. An explicit measurer
// overrides that default for tests or embedding.
class TextMeasurer {
 public:
  virtual ~TextMeasurer() = default;

  // Advance width of `utf8` and line height, both in logical units.
  virtual float measure(std::string_view utf8, const FontSpec& font) = 0;
  virtual float line_height(const FontSpec& font) = 0;
};

// Installs `measurer` for subsequent measure_ui_text/ui_line_height calls;
// nullptr restores the platform default (native metrics on native-canvas
// builds, the Blend2D raster fallback otherwise).
void set_ui_text_measurer(TextMeasurer* measurer);

// Text metrics outside paint frames (layout, hit-testing, caret placement),
// using the same platform UI font faces and device-size rounding that
// Canvas draws with, including named font family resolution and the Blend2D
// default-face glyph fallback. The native platform service, or the Blend2D
// fallback when native metrics are unavailable or disabled, is installed by
// the raster layer itself and does not depend on a window or canvas lifetime.
// Safe to call before the first window, after any window closes, and from
// any thread. Exception: on Haiku the native BFont service needs the
// BApplication object that the first Window::create makes; calls before
// that use the Blend2D fallback and can change once the first window is
// created.
float measure_ui_text(std::string_view utf8, const FontSpec& font);
float ui_line_height(const FontSpec& font);

// Device scale text metrics are computed at. One global value applies to
// the process: before the first window it is the main display scale where
// the platform can report one, window creation/activation publishes the
// active window's scale before its first paint, and a canvas attach
// publishes the painting window's scale. With several windows on different
// scale displays the last created, activated or painted window wins; when
// no window remains the main display scale applies again.
void set_ui_scale(float scale);
float ui_scale();

// Regular-weight proportional UI font convenience overloads.
inline float measure_ui_text(std::string_view utf8, float size) {
  return measure_ui_text(utf8, FontSpec{size});
}
inline float ui_line_height(float size) {
  return ui_line_height(FontSpec{size});
}

}  // namespace kumiko
