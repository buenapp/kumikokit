#pragma once

#include "kumikokit/color.h"

namespace kumiko {

// Chrome-widget palette. Roles are platform-neutral; each backend
// resolves them against the native theme (win32 system colors, NSColor,
// Haiku ui_color) and Unix desktops fall back to the built-in palette
// (X11/Wayland have no canonical system palette).
//
// Resolution happens once, on first access; native colors are not
// re-resolved on OS theme/dark-mode changes (shim scope).
struct ThemeColors {
  Color chrome;      // window background / chrome surfaces
  Color edge;        // control borders
  Color text;        // primary text
  Color text_dim;    // secondary / disabled text
  Color accent;      // focus rings and other accent marks
  Color selection;   // text-selection wash (alpha < 255)
  Color field_bg;    // text-input background
  Color button;      // button face
  Color button_hover;
  Color button_down;
  Color button_disabled;

  // Classic-modern bevel/chrome tokens. Defaults match the built-in
  // classic-modern palette; platform providers may override them.
  Color panel = Color::rgb(0xf0, 0xf2, 0xf5);
  Color card = Color::rgb(0xf9, 0xfa, 0xfc);
  Color card_border = Color::rgb(0x9a, 0xa0, 0xa8);
  Color text_disabled = Color::rgb(0x8d, 0x94, 0x9d);
  Color control_border = Color::rgb(0x8a, 0x90, 0x99);
  Color field_border = Color::rgb(0x7e, 0x87, 0x93);
  Color selection_border = Color::rgb(0x86, 0xae, 0xde);
  Color selection_face_top = Color::rgb(0xdf, 0xed, 0xff);
  Color selection_face_bottom = Color::rgb(0xc9, 0xdd, 0xf9);
  Color bevel_light = Color::rgb(0xff, 0xff, 0xff);
  Color bevel_shadow = Color::rgb(0xb3, 0xb9, 0xc2);
  Color accent_strong = Color::rgb(0x1e, 0x4c, 0x94);
  Color accent_soft = Color::rgb(0xdc, 0xe9, 0xfb);
  Color titlebar_top = Color::rgb(0x3c, 0x6e, 0xb9);
  Color titlebar_middle = Color::rgb(0x2d, 0x5d, 0xa8);
  Color titlebar_bottom = Color::rgb(0x23, 0x49, 0x8c);
  Color titlebar_text = Color::rgb(0xff, 0xff, 0xff);
  Color danger = Color::rgb(0xd4, 0x37, 0x4a);
  // Text highlight washes under glyphs, readable over light and dark fields.
  Color text_highlight = Color::rgba(0xff, 0xd6, 0x40, 80);
  Color text_highlight_current = Color::rgba(0xff, 0x96, 0x00, 112);
};

// The classic-modern palette proposed by the widget gallery: Win2000
// structure with restrained 1 px bevels, silver chrome and steel
// blue accents. Cross-platform and deterministic.
ThemeColors classic_modern_theme();

class Theme {
 public:
  // The active palette: the override if one is installed, otherwise the
  // platform-resolved native colors.
  static const ThemeColors& colors();

  // Apps/tests may replace the palette. clear_override() returns to the
  // platform-resolved colors.
  static void set_override(const ThemeColors& colors);
  static void clear_override();

  // Installs an override for the lifetime of the scope and restores the
  // palette that was active before it (including no override) on exit,
  // whether by return or exception.
  class Scope {
   public:
    explicit Scope(const ThemeColors& colors);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    ThemeColors previous_{};
    bool had_override_ = false;
  };
};

namespace platform {

// Backed by src/platform/*/…_theme.*; Unix desktops share the built-in
// palette in unix_common/theme_fallback.cpp.
ThemeColors native_theme_colors();

}  // namespace platform

}  // namespace kumiko
