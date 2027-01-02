#include "kumikokit/canvas.h"

#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "font_family_backend.h"

namespace kumiko {

namespace {

std::string ascii_lower(std::string_view text) {
  std::string out(text);
  for (char& ch : out)
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  return out;
}

std::string names_key(const std::vector<std::string>& names) {
  std::string key;
  for (const std::string& name : names) {
    const std::string lower = ascii_lower(name);
    const uint32_t len = static_cast<uint32_t>(lower.size());
    for (int shift = 0; shift < 32; shift += 8)
      key.push_back(static_cast<char>((len >> shift) & 0xFF));
    key += lower;
  }
  return key;
}

struct FamilyTable {
  FamilyTable() { names.emplace_back(); }

  std::mutex mutex;
  std::unordered_map<std::string, uint32_t> ids;
  std::vector<std::vector<std::string>> names;
};

// Deliberately leaked: handles and backend caches live for the process.
FamilyTable& family_table() {
  static FamilyTable* table = new FamilyTable();
  return *table;
}

uint32_t intern_names(std::vector<std::string> names) {
  if (names.empty()) return 0;
  FamilyTable& table = family_table();
  const std::string key = names_key(names);
  std::lock_guard<std::mutex> lock(table.mutex);
  const auto it = table.ids.find(key);
  if (it != table.ids.end()) return it->second;
  const uint32_t id = static_cast<uint32_t>(table.names.size());
  table.names.push_back(std::move(names));
  table.ids.emplace(key, id);
  return id;
}

}  // namespace

FontFamily::FontFamily(std::string_view name) {
  if (!name.empty()) id_ = intern_names({std::string(name)});
}

FontFamily::FontFamily(std::initializer_list<std::string_view> names) {
  std::vector<std::string> filtered;
  filtered.reserve(names.size());
  for (std::string_view name : names)
    if (!name.empty()) filtered.emplace_back(name);
  id_ = intern_names(std::move(filtered));
}

std::vector<std::string> FontFamily::names() const {
  if (id_ == 0) return {};
  FamilyTable& table = family_table();
  std::lock_guard<std::mutex> lock(table.mutex);
  if (id_ >= table.names.size()) return {};
  return table.names[id_];
}

bool font_family_installed(std::string_view name) {
  if (name.empty()) return false;
#if defined(_WIN32)
#if KUMIKOKIT_WIN32_NATIVE_CANVAS
  return raster::d2d_font_family_installed(name);
#else
  (void)name;
  return false;
#endif
#elif defined(__APPLE__)
#if KUMIKOKIT_MACOS_NATIVE_CANVAS
  return raster::cg_font_family_installed(name);
#else
  (void)name;
  return false;
#endif
#elif defined(__HAIKU__)
#if KUMIKOKIT_HAIKU_NATIVE_CANVAS
  return raster::haiku_font_family_installed(name);
#else
  (void)name;
  return false;
#endif
#elif defined(KUMIKOKIT_HAVE_FONTCONFIG)
  return raster::blend2d_font_family_installed(name);
#else
  (void)name;
  return false;
#endif
}

}  // namespace kumiko
