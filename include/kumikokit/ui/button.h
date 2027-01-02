#pragma once

#include <functional>
#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Owner-drawn push button. States: normal / hover / pressed / disabled.
// Activation: left mouse press+release inside, or Enter/Space while
// focused. Buttons don't take focus on click (Windows chrome behavior);
// they are reachable via Tab and show a focus ring.
class Button : public View {
 public:
  explicit Button(std::string label);

  void set_label(std::string label);
  const std::string& label() const { return label_; }
  void set_on_click(std::function<void()> cb) { on_click_ = std::move(cb); }

  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }

  // Natural size in logical units (the coordinate space of set_bounds()) at
  // which the current label fits: the measured text plus 12 logical pixels
  // on each side, and the line height plus 5 above and below. An empty label
  // gives only the padding. Text uses measure_ui_text() and ui_line_height()
  // with the same font painting uses, so the result is stable before and
  // after paint and follows label changes; it excludes outer spacing and
  // minimum size. Exception: on Haiku the native BFont metrics start with
  // the BApplication object that Window::create makes, so a size asked
  // before the first window uses the Blend2D fallback and can change when
  // the first window is created.
  Size preferred_size() const;

  // Default/primary action styling (emphasized border and face).
  void set_default(bool is_default) {
    if (default_ == is_default) return;
    default_ = is_default;
    invalidate();
  }
  bool is_default() const { return default_; }

  // Fires on_click_ (mouse, keyboard and tests all funnel here).
  void click();

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return false; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Button; }
  std::string a11y_name() const override { return label_; }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override { return a11y::Action::Press; }
  bool a11y_default_action() const override { return default_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  std::string label_;
  std::function<void()> on_click_;
  bool enabled_ = true;
  bool hovered_ = false;
  bool pressed_ = false;
  bool default_ = false;
};

}  // namespace kumiko
