// Native palette from the win32 system colors.
#include "kumikokit/theme.h"

#include <windows.h>

namespace {

kumiko::Color sys(int id) {
  const DWORD c = GetSysColor(id);
  return kumiko::Color::rgb(GetRValue(c), GetGValue(c), GetBValue(c));
}

}  // namespace

namespace kumiko::platform {

ThemeColors native_theme_colors() {
  const Color face = sys(COLOR_BTNFACE);
  const Color accent = sys(COLOR_HIGHLIGHT);
  ThemeColors t;
  t.chrome = face;
  t.edge = sys(COLOR_3DSHADOW);
  t.text = sys(COLOR_WINDOWTEXT);
  t.text_dim = sys(COLOR_GRAYTEXT);
  t.accent = accent;
  t.selection = with_alpha(accent, 64);
  t.field_bg = sys(COLOR_WINDOW);
  t.button = face;
  t.button_hover = mix(face, accent, 0.12f);
  t.button_down = mix(face, accent, 0.25f);
  t.button_disabled = face;
  t.panel = sys(COLOR_BTNFACE);
  t.card = sys(COLOR_BTNFACE);
  t.card_border = sys(COLOR_3DSHADOW);
  t.text_disabled = sys(COLOR_GRAYTEXT);
  t.control_border = sys(COLOR_3DSHADOW);
  t.field_border = sys(COLOR_3DSHADOW);
  t.selection_border = accent;
  t.selection_face_top = mix(face, accent, 0.15f);
  t.selection_face_bottom = mix(face, accent, 0.30f);
  t.bevel_light = Color::rgb(0xff, 0xff, 0xff);
  t.bevel_shadow = sys(COLOR_3DSHADOW);
  t.accent_strong = mix(accent, colors::kBlack, 0.25f);
  t.accent_soft = mix(face, accent, 0.15f);
  const Color caption = sys(COLOR_ACTIVECAPTION);
  t.titlebar_top = mix(caption, colors::kWhite, 0.20f);
  t.titlebar_middle = caption;
  t.titlebar_bottom = mix(caption, colors::kBlack, 0.25f);
  t.titlebar_text = sys(COLOR_CAPTIONTEXT);
  t.danger = Color::rgb(0xd4, 0x37, 0x4a);
  return t;
}

}  // namespace kumiko::platform
