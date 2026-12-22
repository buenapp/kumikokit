#pragma once

#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Segmented classic-modern progress bar; value is clamped to 0..1.
class ProgressBar : public View {
 public:
  ProgressBar() = default;
  explicit ProgressBar(float value);

  void set_value(float value);
  float value() const { return value_; }

  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::ProgressBar; }
  std::string a11y_name() const override { return "Progress"; }
  std::string a11y_value() const override;
  bool a11y_read_only() const override { return true; }
  bool a11y_range(double* min_value, double* max_value, double* step,
                  double* value) const override;

 private:
  float value_ = 0.0f;
};

}  // namespace kumiko
