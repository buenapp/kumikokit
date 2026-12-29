#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "kumikokit/clipboard.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Multi-style, wrapping, read-only rich text: mixed fonts, colors and
// clickable links, with grapheme-cluster mouse selection and clipboard
// copy. Reports its wrapped height via preferred_height_for_width, so it
// drops into ScrollView/ListView directly (chat messages, logs).
class TextView : public View {
 public:
  TextView();

  void set_runs(std::vector<text::Run> runs);
  void set_plain_text(std::string text);
  const text::Layout& layout_data() const { return layout_; }

  void set_base_style(FontSpec font, Color color);
  void set_selectable(bool selectable);
  void set_on_link_clicked(std::function<void(std::string_view href)> cb);
  // Fires on the left-button release of a plain click: press and release
  // without dragging a selection and not starting on a link. The offset is
  // a UTF-8 byte offset into layout_data().text() (the runs concatenated),
  // so it indexes the original text directly. It works on selectable and
  // non-selectable views; points outside the text clamp like caret_pos_for
  // (below the last line is the last line, empty text reports 0). Links take
  // precedence. The callback may replace the text or destroy the view.
  void set_on_click(std::function<void(size_t)> cb);
  // Test seam; defaults to the platform clipboard.
  void set_clipboard(Clipboard* clipboard) { clipboard_ = clipboard; }

  // Selection as normalized caret indices [begin, end).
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
  void ensure_layout();

  text::Layout layout_;
  float laid_width_ = -1;
  bool selectable_ = true;
  bool dragging_ = false;
  bool pressed_ = false;
  bool pressed_on_link_ = false;
  bool has_selection_ = false;
  uint32_t anchor_ = 0, caret_ = 0;
  std::string armed_href_;  // link under the mouse-down, fires on up
  std::function<void(std::string_view)> on_link_;
  std::function<void(size_t)> on_click_;
  Clipboard* clipboard_ = nullptr;
};

}  // namespace kumiko
