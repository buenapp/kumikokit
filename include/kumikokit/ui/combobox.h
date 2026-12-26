#pragma once

#include <functional>
#include <string>
#include <vector>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Owner-drawn drop-down combo box. Opens an in-window popup list overlay
// (keyboard: Enter/Space to open, arrows to choose, Escape to close).
class ComboBox : public View {
 public:
  ComboBox();
  ~ComboBox() override;

  void set_items(std::vector<std::string> items);
  const std::vector<std::string>& items() const { return items_; }
  void set_selected(int index);
  int selected() const { return selected_; }
  std::string value() const;
  void set_placeholder(std::string placeholder) {
    placeholder_ = std::move(placeholder);
    a11y::notify(*this, a11y::Change::Name);
    invalidate();
  }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  void set_on_changed(std::function<void(int, const std::string&)> cb) {
    on_changed_ = std::move(cb);
  }

  // Width of the right-hand arrow button in logical pixels; default 22.
  // The arrow glyph scales with this width.
  void set_arrow_width(float width);
  float arrow_width() const { return arrow_width_; }
  // Arrow button rectangle in view-local coordinates (test/geometry).
  Rect arrow_rect() const;

  void open();

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return enabled_; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::ComboBox; }
  std::string a11y_name() const override;
  std::string a11y_value() const override { return value(); }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override {
    return a11y::Action::Press | a11y::Action::Expand |
           a11y::Action::Collapse | a11y::Action::SetValue;
  }
  bool a11y_expandable() const override { return true; }
  bool a11y_expanded() const override { return popup_ != nullptr; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  class Popup;
  friend class Popup;

  void choose(int index);

  std::vector<std::string> items_;
  std::string placeholder_ = "Select...";
  int selected_ = -1;
  bool enabled_ = true;
  bool hovered_ = false;
  float arrow_width_ = 22.0f;
  Popup* popup_ = nullptr;
  std::function<void(int, const std::string&)> on_changed_;
};

}  // namespace kumiko
