#pragma once

#include <optional>
#include <string>

#include "kumikokit/color.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Card/group container with a beveled border and legend title. Children
// are positioned manually (or by an owning container); the box paints
// the classic-modern surface behind them.
class GroupBox : public View {
 public:
  explicit GroupBox(std::string title = {});

  void set_title(std::string title);
  const std::string& title() const { return title_; }
  // Color behind the legend gap; defaults to the panel color.
  void set_legend_background(Color color) {
    legend_background_ = color;
    invalidate();
  }

  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Group; }
  std::string a11y_name() const override { return title_; }

 private:
  std::string title_;
  std::optional<Color> legend_background_;
};

}  // namespace kumiko
