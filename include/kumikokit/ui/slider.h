#pragma once

#include <functional>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Horizontal slider/trackbar. Drag the thumb or use arrow/Home/End keys.
class Slider : public View {
 public:
  Slider();

  void set_range(double min_value, double max_value);
  void set_value(double value);
  double value() const { return value_; }
  double min_value() const { return min_; }
  double max_value() const { return max_; }
  void set_step(double step) { step_ = step > 0 ? step : 1; }
  double step() const { return step_; }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  void set_on_changed(std::function<void(double)> cb) {
    on_changed_ = std::move(cb);
  }

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return enabled_; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Slider; }
  std::string a11y_name() const override { return "Slider"; }
  std::string a11y_value() const override;
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override {
    return a11y::Action::Increment | a11y::Action::Decrement |
           a11y::Action::SetValue;
  }
  bool a11y_range(double* min_value, double* max_value, double* step,
                  double* value) const override;
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  static constexpr float kThumbMargin = 7.0f;
  float value_to_x(double value) const;
  double x_to_value(float x) const;
  void set_from_x(float x, bool notify);

  double min_ = 0.0;
  double max_ = 100.0;
  double value_ = 0.0;
  double step_ = 1.0;
  bool enabled_ = true;
  bool dragging_ = false;
  std::function<void(double)> on_changed_;
};

}  // namespace kumiko
