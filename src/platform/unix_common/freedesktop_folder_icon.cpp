#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#include "kumikokit/image.h"
#include "../folder_icon.h"

namespace kumiko::platform {

namespace {

namespace fs = std::filesystem;

std::mutex g_theme_mutex;
std::string g_icon_theme_override;

std::vector<fs::path> icon_roots() {
  std::vector<fs::path> roots;
  auto add = [&](fs::path path) {
    if (path.empty()) return;
    if (std::find(roots.begin(), roots.end(), path) == roots.end())
      roots.push_back(std::move(path));
  };
  if (const char* home = std::getenv("HOME")) {
    if (*home) {
      add(fs::path(home) / ".icons");
      add(fs::path(home) / ".local" / "share" / "icons");
    }
  }
  if (const char* data_home = std::getenv("XDG_DATA_HOME")) {
    if (*data_home) add(fs::path(data_home) / "icons");
  }
  if (const char* data_dirs = std::getenv("XDG_DATA_DIRS")) {
    std::string value(data_dirs);
    size_t start = 0;
    while (start <= value.size()) {
      const size_t sep = value.find(':', start);
      const std::string dir = value.substr(
          start, sep == std::string::npos ? std::string::npos : sep - start);
      if (!dir.empty()) add(fs::path(dir) / "icons");
      if (sep == std::string::npos) break;
      start = sep + 1;
    }
  }
  add("/usr/local/share/icons");
  add("/usr/share/icons");
  return roots;
}

std::vector<std::string> theme_names() {
  std::vector<std::string> names;
  auto add = [&](const std::string& name) {
    if (name.empty()) return;
    if (std::find(names.begin(), names.end(), name) == names.end())
      names.push_back(name);
  };
  if (const char* preferred = std::getenv("KUMIKOKIT_ICON_THEME"))
    add(preferred);
  {
    std::lock_guard<std::mutex> lock(g_theme_mutex);
    add(g_icon_theme_override);
  }
  for (const char* name :
       {"Adwaita", "gnome", "HighContrast", "breeze", "oxygen", "Papirus",
        "elementary", "Tango", "hicolor"}) {
    add(name);
  }
  return names;
}

bool parse_size_directory(const std::string& name, int* size) {
  const size_t x = name.find('x');
  if (x == std::string::npos || x == 0 || x + 1 >= name.size()) return false;
  const std::string left = name.substr(0, x);
  const std::string right = name.substr(x + 1);
  if (left != right) return false;
  int value = 0;
  for (char c : left) {
    if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    value = value * 10 + (c - '0');
    if (value > 4096) return false;
  }
  if (value <= 0) return false;
  *size = value;
  return true;
}

std::vector<int> available_sizes(const fs::path& theme_dir) {
  std::vector<int> sizes;
  std::error_code ec;
  fs::directory_iterator it(theme_dir, ec);
  const fs::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const fs::directory_entry& entry = *it;
    if (!entry.is_directory(ec)) {
      ec.clear();
      continue;
    }
    int size = 0;
    if (parse_size_directory(entry.path().filename().string(), &size) &&
        std::find(sizes.begin(), sizes.end(), size) == sizes.end())
      sizes.push_back(size);
  }
  std::sort(sizes.begin(), sizes.end());
  return sizes;
}

std::shared_ptr<Image> try_file(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec) || ec) return nullptr;
  auto image = Image::decode_file(path.c_str());
  if (!image || image->empty()) return nullptr;
  return image;
}

std::shared_ptr<Image> find_icon(const fs::path& theme_dir, int pixel_size,
                                 bool expanded) {
  const std::vector<int> sizes = available_sizes(theme_dir);
  for (int size : sizes) {
    if (size < pixel_size) continue;
    const fs::path places =
        theme_dir / (std::to_string(size) + "x" + std::to_string(size)) /
        "places";
    if (expanded) {
      for (const char* name : {"folder-open", "folder_open"}) {
        if (auto image = try_file(places / (std::string(name) + ".png")))
          return image;
      }
    }
    if (auto image = try_file(places / "folder.png")) return image;
  }
  return nullptr;
}

}  // namespace

std::shared_ptr<Image> load_folder_icon(int pixel_size, bool expanded) {
  if (pixel_size <= 0) return nullptr;
  const std::vector<fs::path> roots = icon_roots();
  for (const std::string& theme : theme_names()) {
    for (const fs::path& root : roots) {
      const fs::path theme_dir = root / theme;
      std::error_code ec;
      if (!fs::is_directory(theme_dir, ec) || ec) continue;
      if (auto image = find_icon(theme_dir, pixel_size, expanded))
        return image;
    }
  }
  return nullptr;
}

void set_freedesktop_icon_theme(const std::string& theme) {
  std::lock_guard<std::mutex> lock(g_theme_mutex);
  g_icon_theme_override = theme;
}

}  // namespace kumiko::platform
