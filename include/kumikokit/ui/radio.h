#pragma once

#include <functional>
#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Owner-drawn radio button. Group mutual exclusion is managed by the
// owning view (each button reports selection through on_selected).
class RadioButton : public View {
 public:
  explicit RadioButton(std::string label = {}, bool selected = false);

  void set_label(std::string label);
  const std::string& label() const { return label_; }
  void set_selected(bool selected);
  bool selected() const { return selected_; }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  void set_on_selected(std::function<void()> cb) {
    on_selected_ = std::move(cb);
  }

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return enabled_; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::RadioButton; }
  std::string a11y_name() const override { return label_; }
  std::string a11y_value() const override {
    return selected_ ? "selected" : "unselected";
  }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override {
    return a11y::Action::Select | a11y::Action::Press;
  }
  bool a11y_selected() const override { return selected_; }
  bool a11y_checkable() const override { return true; }
  bool a11y_checked() const override { return selected_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  void choose();

  std::string label_;
  bool selected_ = false;
  bool enabled_ = true;
  bool hovered_ = false;
  std::function<void()> on_selected_;
};

}  // namespace kumiko
