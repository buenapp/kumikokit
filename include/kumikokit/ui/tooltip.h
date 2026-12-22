#pragma once

#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Floating tooltip surface. Hit-testing is transparent (returns nullptr)
// so the owner can place it over the root without stealing pointer input.
class Tooltip : public View {
 public:
  Tooltip() = default;
  explicit Tooltip(std::string text);

  void set_text(std::string text);
  const std::string& text() const { return text_; }
  Size preferred_size() const;

  View* hit_test(Point) override { return nullptr; }
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return false; }

 private:
  std::string text_;
};

}  // namespace kumiko
