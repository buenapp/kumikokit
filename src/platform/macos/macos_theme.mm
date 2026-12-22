// Native palette from NSColor. System colors are dynamic; the shim
// resolves them once (first Theme::colors() call, i.e. first paint on
// the main thread) under the app's effective appearance.
#include "kumikokit/theme.h"

#import <Cocoa/Cocoa.h>

namespace {

kumiko::Color from_nscolor(NSColor* color) {
  NSColor* srgb = [color colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
  if (!srgb) return kumiko::Color::rgb(0, 0, 0);
  CGFloat r, g, b, a;
  [srgb getRed:&r green:&g blue:&b alpha:&a];
  auto ch = [](CGFloat v) {
    return static_cast<uint8_t>(v * 255 + 0.5f);
  };
  return kumiko::Color::rgba(ch(r), ch(g), ch(b), ch(a));
}

}  // namespace

namespace kumiko::platform {

ThemeColors native_theme_colors() {
  @autoreleasepool {
    const Color accent = from_nscolor(NSColor.controlAccentColor);
    const Color button = from_nscolor(NSColor.controlColor);
    ThemeColors t;
    t.chrome = from_nscolor(NSColor.windowBackgroundColor);
    t.edge = from_nscolor(NSColor.separatorColor);
    t.text = from_nscolor(NSColor.labelColor);
    t.text_dim = from_nscolor(NSColor.secondaryLabelColor);
    t.accent = accent;
    // The system highlight color is opaque; kumiko draws the wash under
    // the text, so keep the platform hue but at the shared alpha.
    t.selection = with_alpha(
        from_nscolor(NSColor.selectedTextBackgroundColor), 64);
    t.field_bg = from_nscolor(NSColor.textBackgroundColor);
    t.button = button;
    t.button_hover = mix(button, accent, 0.12f);
    t.button_down = mix(button, accent, 0.25f);
    t.button_disabled = mix(button, t.chrome, 0.5f);
    return t;
  }
}

}  // namespace kumiko::platform
