#pragma once

#include <functional>
#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Owner-drawn check box with optional tri-state (indeterminate) support.
class CheckBox : public View {
 public:
  explicit CheckBox(std::string label = {}, bool checked = false);

  void set_label(std::string label);
  const std::string& label() const { return label_; }
  void set_checked(bool checked);
  bool checked() const { return checked_; }
  void set_indeterminate(bool mixed);
  bool indeterminate() const { return mixed_; }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  void set_on_toggled(std::function<void(bool)> cb) {
    on_toggled_ = std::move(cb);
  }

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return enabled_; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::CheckBox; }
  std::string a11y_name() const override { return label_; }
  std::string a11y_value() const override;
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override { return a11y::Action::Toggle; }
  bool a11y_checkable() const override { return true; }
  bool a11y_checked() const override { return checked_; }
  bool a11y_mixed() const override { return mixed_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  void toggle();

  std::string label_;
  bool checked_ = false;
  bool mixed_ = false;
  bool enabled_ = true;
  bool hovered_ = false;
  std::function<void(bool)> on_toggled_;
};

}  // namespace kumiko
