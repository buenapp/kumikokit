#pragma once

#include <functional>
#include <string>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Vector glyphs available to IconButton. The accessible name and optional
// tooltip come from the application so icons never ship unlabeled.
enum class ButtonIcon { Search, Refresh, Plus, Close };

// Square push button that paints a centered vector icon using the shared
// classic-modern button chrome. Mouse activation requires down+up inside;
// Enter/Space activates while focused; disabled buttons ignore input.
class IconButton : public View {
 public:
  IconButton(ButtonIcon icon, std::string accessible_name);

  void set_icon(ButtonIcon icon);
  ButtonIcon icon() const { return icon_; }

  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return accessible_name_; }

  void set_on_click(std::function<void()> cb) { on_click_ = std::move(cb); }
  void set_on_hover(std::function<void(bool)> cb) {
    on_hover_ = std::move(cb);
  }

  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }

  // Fires on_click_ (mouse, keyboard and tests funnel here).
  void click();

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return false; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Button; }
  std::string a11y_name() const override { return accessible_name_; }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override { return a11y::Action::Press; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  void set_hovered(bool hovered);

  ButtonIcon icon_ = ButtonIcon::Search;
  std::string accessible_name_;
  std::function<void()> on_click_;
  std::function<void(bool)> on_hover_;
  bool enabled_ = true;
  bool hovered_ = false;
  bool pressed_ = false;
};

}  // namespace kumiko
