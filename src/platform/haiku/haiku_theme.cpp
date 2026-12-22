// Native palette from Haiku's ui_color table. ui_color needs the
// Interface Kit up (BApplication); headless tools fall back to the
// built-in palette.
#include "kumikokit/theme.h"

#include <Application.h>
#include <InterfaceDefs.h>

#include "ui/ui_colors.h"

namespace kumiko::platform {

ThemeColors native_theme_colors() {
  if (!be_app) {
    return ThemeColors{
        .chrome = ui_colors::kChrome,
        .edge = ui_colors::kEdge,
        .text = ui_colors::kText,
        .text_dim = ui_colors::kTextDim,
        .accent = ui_colors::kAccent,
        .selection = ui_colors::kSelection,
        .field_bg = ui_colors::kFieldBg,
        .button = ui_colors::kButton,
        .button_hover = ui_colors::kButtonHover,
        .button_down = ui_colors::kButtonDown,
        .button_disabled = ui_colors::kButtonDisabled,
    };
  }
  auto col = [](color_which which) {
    const rgb_color c = ui_color(which);
    return Color::rgb(c.red, c.green, c.blue);
  };
  const Color accent = col(B_KEYBOARD_NAVIGATION_COLOR);
  const Color button = col(B_CONTROL_BACKGROUND_COLOR);
  ThemeColors t;
  t.chrome = col(B_PANEL_BACKGROUND_COLOR);
  t.edge = col(B_CONTROL_BORDER_COLOR);
  t.text = col(B_PANEL_TEXT_COLOR);
  t.text_dim = mix(t.text, t.chrome, 0.45f);
  t.accent = accent;
  t.selection = with_alpha(accent, 64);
  t.field_bg = col(B_DOCUMENT_BACKGROUND_COLOR);
  t.button = button;
  t.button_hover = mix(button, accent, 0.12f);
  t.button_down = mix(button, accent, 0.25f);
  t.button_disabled = button;
  return t;
}

}  // namespace kumiko::platform
