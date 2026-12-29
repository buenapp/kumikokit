#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "kumikokit/color.h"
#include "kumikokit/image.h"
#include "kumikokit/ui/icon_button.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

// Toolbar button with an icon and an optional label. The icon comes from a
// built-in ButtonIcon glyph, an app-provided Image, or an app-provided draw
// callback. The callback receives the canvas in button-local coordinates,
// the icon Rect and the theme foreground color (the disabled color while
// disabled). The label, when present, sits beside or below the icon.
//
// The accessible name is the label unless set_accessible_name() overrides
// it; an empty string clears the override. An icon-only button with no label
// has no accessible name, so the app must call set_accessible_name() on it.
//
// Keyboard activation follows the backend sequence Down, Char, Up. Enter
// activates on key-down. Space arms on its key-down and activates on the
// matching Char ' ', so a click handler that moves focus cannot let the
// space leak into the new focus, and a Char ' ' without this button's own
// Space Down does not activate it. A Char, Up, loss of focus or disabling
// clears the pending Space. A click (mouse, keyboard, accessibility, or
// click()) flips a checkable button before invoking on_click once;
// set_checked() changes the state without invoking on_click. Handlers may
// delete the button or its window. A checked checkable button paints the
// active face, which hides emphasized styling.
class ToolbarButton : public View {
 public:
  enum class LabelPlacement { Beside, Below };
  using IconDraw = std::function<void(Canvas&, const Rect&, Color)>;

  ToolbarButton();
  ToolbarButton(ButtonIcon icon, std::string label = {});
  ToolbarButton(std::shared_ptr<const Image> image, std::string label = {});
  ToolbarButton(IconDraw draw, std::string label = {});

  void set_label(std::string label);
  const std::string& label() const { return label_; }
  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return accessible_name_; }
  void set_label_placement(LabelPlacement placement);
  LabelPlacement label_placement() const { return label_placement_; }

  void set_icon(ButtonIcon icon);
  void set_icon(std::shared_ptr<const Image> image);
  void set_icon(IconDraw draw);

  // Only checkable buttons can be checked; call set_checkable(true) first.
  void set_checkable(bool checkable);
  bool checkable() const { return checkable_; }
  void set_checked(bool checked);
  bool checked() const { return checked_; }

  // Primary/emphasized styling and accessibility default action. Checked
  // styling takes precedence when the button is checked.
  void set_emphasized(bool emphasized);
  bool emphasized() const { return emphasized_; }

  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  void set_on_click(std::function<void()> cb) { on_click_ = std::move(cb); }

  // Natural size in logical units (the coordinate space of set_bounds()) at
  // which the current icon and label fit with normal edge padding on every
  // side. Width and height include the icon box when there is an icon, the
  // icon/label gap, and the label's measured extent for the current label
  // placement (beside or below the icon), plus padding. With neither icon
  // nor label only the padding remains. Text is measured through
  // measure_ui_text() and ui_line_height() with the same platform faces and
  // rounding used for painting, so the result is stable before and after
  // paint. Exception: on Haiku the native BFont metrics start with the
  // BApplication object that Window::create makes, so a size asked before
  // the first window uses the Blend2D fallback and can change when the
  // first window is created. The result follows label, icon and placement
  // changes; it excludes any outer spacing or minimum size.
  Size preferred_size() const;

  // Performs the activation action; a checkable button flips first.
  void click();

  bool can_focus() const override { return enabled_; }
  bool focusable_via_mouse() const override { return false; }
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_blur() override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Button; }
  std::string a11y_name() const override;
  std::string a11y_value() const override;
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override;
  bool a11y_checkable() const override { return checkable_; }
  bool a11y_checked() const override { return checked_; }
  bool a11y_default_action() const override { return emphasized_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  enum class IconSource { None, Builtin, Image, Draw };

  bool has_icon() const;
  void paint_icon(Canvas& canvas, const Rect& bounds, Color color) const;

  std::string label_;
  std::string accessible_name_;
  LabelPlacement label_placement_ = LabelPlacement::Beside;
  IconSource icon_source_ = IconSource::None;
  ButtonIcon glyph_ = ButtonIcon::Search;
  std::shared_ptr<const Image> image_;
  IconDraw draw_;
  std::function<void()> on_click_;
  bool checkable_ = false;
  bool checked_ = false;
  bool emphasized_ = false;
  bool enabled_ = true;
  bool hovered_ = false;
  bool pressed_ = false;
  bool space_down_ = false;
};

}  // namespace kumiko
