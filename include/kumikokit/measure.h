#pragma once

#include <string_view>

#include "kumikokit/canvas.h"

namespace kumiko {

// Event-time text metrics provider. The canvas that paints a window
// installs its own implementation so hit-testing, layout and caret
// placement agree with the glyphs it draws.
class TextMeasurer {
 public:
  virtual ~TextMeasurer() = default;

  // Advance width of `utf8` and line height, both in logical units.
  virtual float measure(std::string_view utf8, const FontSpec& font) = 0;
  virtual float line_height(const FontSpec& font) = 0;
};

// Installs `measurer` for subsequent measure_ui_text/ui_line_height calls;
// nullptr restores the raster default.
void set_ui_text_measurer(TextMeasurer* measurer);

// Text metrics outside paint frames (hit-testing, caret placement), using
// the platform UI font — the same faces Canvas draws text with. Implemented
// by the raster layer; safe to call at any time.
float measure_ui_text(std::string_view utf8, const FontSpec& font);
float ui_line_height(const FontSpec& font);

// Device scale text metrics are computed at. The raster canvas updates it
// when a window attaches, so layout, hit-testing and caret placement match
// the glyphs that get painted.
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
