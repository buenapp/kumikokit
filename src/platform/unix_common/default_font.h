#pragma once

// Default UI font paths for Unix desktops: DejaVu Sans, checked at the
// usual per-distro locations.

#include <string>
#include <unistd.h>

#include "kumikokit/app.h"

namespace kumiko::unix {

inline std::string ui_font_path(platform::FontRole role) {
  static const char* kDirs[] = {
      "/usr/local/share/fonts/dejavu",       // FreeBSD
      "/usr/share/fonts/truetype/dejavu",    // Debian/Ubuntu
      "/usr/share/fonts/dejavu-sans-fonts",  // Fedora
      "/usr/share/fonts/dejavu",
      "/usr/share/fonts/TTF",  // Arch
  };
  const char* file = "DejaVuSans.ttf";
  if (role == platform::FontRole::kBold) file = "DejaVuSans-Bold.ttf";
  if (role == platform::FontRole::kMonospace) file = "DejaVuSansMono.ttf";
  std::string first;
  for (const char* dir : kDirs) {
    std::string path = std::string(dir) + "/" + file;
    if (first.empty()) first = path;
    if (access(path.c_str(), R_OK) == 0) return path;
  }
  return first;
}

inline std::string default_ui_font_path() {
  return kumiko::unix::ui_font_path(platform::FontRole::kRegular);
}

}  // namespace kumiko::unix
