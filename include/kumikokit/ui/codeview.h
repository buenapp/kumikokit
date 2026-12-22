#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/clipboard.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Read-only code display: monospace rich-text runs, optional line-number
// gutter, padded code surface, wrapping and grapheme-cluster selection
// with Ctrl+C copy / Ctrl+A select all. Continuation lines of a wrapped
// logical line share its line number.
class CodeView : public View {
 public:
  CodeView();

  void set_runs(std::vector<text::Run> runs);
  void set_plain_text(std::string text);
  const text::Layout& layout_data() const { return layout_; }

  void set_base_style(FontSpec font, Color color);
  void set_selectable(bool selectable);
  void set_line_numbers(bool enabled);
  bool line_numbers() const { return line_numbers_; }
  void set_padding(float padding);
  float padding() const { return padding_; }
  void set_background(Color color) {
    background_ = color;
    invalidate();
  }
  // Test seam; defaults to the platform clipboard.
  void set_clipboard(Clipboard* clipboard) { clipboard_ = clipboard; }

  std::pair<uint32_t, uint32_t> selection() const;
  std::string selected_text() const;
  void select_all();
  void clear_selection();

  float preferred_height_for_width(float width) const override;
  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;

  bool can_focus() const override { return selectable_; }
  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::StaticText; }
  std::string a11y_name() const override { return layout_.text(); }

 private:
  FontSpec number_font() const;
  int digits_for_lines() const;
  float gutter_right() const;
  float separator_x() const;
  float code_x() const;
  float code_width_for(float view_width) const;
  void ensure_layout(float view_width) const;

  mutable text::Layout layout_;
  mutable float laid_view_width_ = -1;
  mutable float laid_code_width_ = -1;
  bool selectable_ = true;
  bool line_numbers_ = true;
  bool dragging_ = false;
  bool has_selection_ = false;
  uint32_t anchor_ = 0, caret_ = 0;
  float padding_ = 12.0f;
  std::optional<Color> background_;
  Clipboard* clipboard_ = nullptr;
};

}  // namespace kumiko
