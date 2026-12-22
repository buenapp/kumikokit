#pragma once

#include <memory>
#include <string>

namespace kumiko {

class Image;

namespace platform {

// Loads a native folder icon at `pixel_size` device pixels. When `expanded`
// is true, the platform open-folder variant is preferred when one exists.
// Returns nullptr when the platform has no suitable icon; callers fall back
// to the vector folder artwork.
std::shared_ptr<Image> load_folder_icon(int pixel_size, bool expanded);

// Freedesktop loader: preferred icon theme reported by the desktop
// environment (for example XSETTINGS Net/IconThemeName). An empty string
// clears the override and restores the built-in theme probe order.
void set_freedesktop_icon_theme(const std::string& theme);

}  // namespace platform
}  // namespace kumiko
