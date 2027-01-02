#pragma once

#include <string>

#include "kumikokit/canvas.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Static text: single-line by default, optionally word-wrapped. The theme
// text color applies unless overridden; FontSpec carries size/bold/mono/italic
// and an optional font family.
// A tab draws as space to the next stop using the default tab width of 4.
class Label : public View {
 public:
  explicit Label(std::string text = {});

  void set_text(std::string text);
  const std::string& text() const { return text_; }

  void set_font(FontSpec font) { font_ = font; laid_width_ = -1; invalidate(); }
  void set_color(Color color) {
    color_ = color;
    has_color_ = true;
    laid_width_ = -1;
    invalidate();
  }
  void set_bold(bool bold) { font_.bold = bold; laid_width_ = -1; invalidate(); }
  void set_wrap(bool wrap) { wrap_ = wrap; laid_width_ = -1; invalidate(); }

  // Natural single-line extent (unwrapped).
  Size preferred_size() const;
  float preferred_height_for_width(float width) const override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::StaticText; }
  std::string a11y_name() const override { return text_; }

 private:
  bool has_tab() const { return text_.find('\t') != std::string::npos; }
  void ensure_layout(float width, Color c) const;

  std::string text_;
  FontSpec font_{13};
  Color color_{0, 0, 0, 255};
  bool has_color_ = false;
  bool wrap_ = false;
  // Wrap mode renders through the layout engine; cached by width+color.
  mutable text::Layout layout_;
  mutable float laid_width_ = -1;
  mutable Color laid_color_{0, 0, 0, 0};
};

}  // namespace kumiko
