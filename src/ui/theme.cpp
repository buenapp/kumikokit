#include "kumikokit/theme.h"

namespace kumiko {

namespace {
ThemeColors g_override;
bool g_has_override = false;
}  // namespace

ThemeColors classic_modern_theme() {
  ThemeColors t;
  t.chrome = Color::rgb(0xec, 0xee, 0xf1);
  t.edge = Color::rgb(0x8a, 0x90, 0x99);
  t.text = Color::rgb(0x1e, 0x29, 0x37);
  t.text_dim = Color::rgb(0x5e, 0x69, 0x78);
  t.text_disabled = Color::rgb(0x8d, 0x94, 0x9d);
  t.accent = Color::rgb(0x2c, 0x62, 0xb6);
  t.accent_strong = Color::rgb(0x1e, 0x4c, 0x94);
  t.accent_soft = Color::rgb(0xdc, 0xe9, 0xfb);
  t.selection = with_alpha(t.accent, 64);
  t.selection_border = Color::rgb(0x86, 0xae, 0xde);
  t.selection_face_top = Color::rgb(0xdf, 0xed, 0xff);
  t.selection_face_bottom = Color::rgb(0xc9, 0xdd, 0xf9);
  t.field_bg = Color::rgb(0xff, 0xff, 0xff);
  t.field_border = Color::rgb(0x7e, 0x87, 0x93);
  t.button = Color::rgb(0xf2, 0xf4, 0xf7);
  t.button_hover = Color::rgb(0xe8, 0xf1, 0xfb);
  t.button_down = Color::rgb(0xde, 0xe3, 0xea);
  t.button_disabled = Color::rgb(0xef, 0xf1, 0xf4);
  t.control_border = Color::rgb(0x8a, 0x90, 0x99);
  t.panel = Color::rgb(0xf0, 0xf2, 0xf5);
  t.card = Color::rgb(0xf9, 0xfa, 0xfc);
  t.card_border = Color::rgb(0x9a, 0xa0, 0xa8);
  t.bevel_light = Color::rgb(0xff, 0xff, 0xff);
  t.bevel_shadow = Color::rgb(0xb3, 0xb9, 0xc2);
  t.titlebar_top = Color::rgb(0x3c, 0x6e, 0xb9);
  t.titlebar_middle = Color::rgb(0x2d, 0x5d, 0xa8);
  t.titlebar_bottom = Color::rgb(0x23, 0x49, 0x8c);
  t.titlebar_text = Color::rgb(0xff, 0xff, 0xff);
  t.danger = Color::rgb(0xd4, 0x37, 0x4a);
  return t;
}

const ThemeColors& Theme::colors() {
  if (g_has_override) return g_override;
  static const ThemeColors kNative = platform::native_theme_colors();
  return kNative;
}

void Theme::set_override(const ThemeColors& colors) {
  g_override = colors;
  g_has_override = true;
}

void Theme::clear_override() { g_has_override = false; }

Theme::Scope::Scope(const ThemeColors& colors)
    : previous_(g_override), had_override_(g_has_override) {
  g_override = colors;
  g_has_override = true;
}

Theme::Scope::~Scope() {
  g_override = previous_;
  g_has_override = had_override_;
}

}  // namespace kumiko
