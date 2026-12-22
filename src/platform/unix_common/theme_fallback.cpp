// X11 and Wayland have no canonical system palette; resolve theme roles
// from the built-in palette. (FreeDesktop dark-mode hints live behind the
// xdg-settings D-Bus portal — out of shim scope.)
#include "kumikokit/theme.h"

namespace kumiko::platform {

ThemeColors native_theme_colors() { return classic_modern_theme(); }

}  // namespace kumiko::platform
