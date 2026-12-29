#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace kumiko::xsettings {

struct Settings {
  std::string icon_theme;
  bool icon_theme_invalid = false;
  bool has_double_click_time = false;
  int32_t double_click_time_ms = 0;
  bool has_double_click_distance = false;
  int32_t double_click_distance = 0;
};

// Parses an XSETTINGS property blob into out. Returns false for truncated,
// malformed or unsupported payloads, but keeps any settings read before the
// error. Integer settings must be non-negative to be reported. A bad icon
// theme does not discard the other settings.
inline bool parse_settings(const uint8_t* data, size_t len, Settings* out) {
  if (!out) return false;
  *out = Settings{};
  if (!data || len < 12) return false;
  if (data[0] > 1) return false;
  const bool lsb = data[0] == 0;
  auto u16 = [&](size_t pos, uint16_t* value) -> bool {
    if (pos + 2 > len) return false;
    *value = lsb ? static_cast<uint16_t>(data[pos] |
                                         (data[pos + 1] << 8))
                 : static_cast<uint16_t>((data[pos] << 8) | data[pos + 1]);
    return true;
  };
  auto u32 = [&](size_t pos, uint32_t* value) -> bool {
    if (pos + 4 > len) return false;
    *value = lsb
                 ? (static_cast<uint32_t>(data[pos]) |
                    (static_cast<uint32_t>(data[pos + 1]) << 8) |
                    (static_cast<uint32_t>(data[pos + 2]) << 16) |
                    (static_cast<uint32_t>(data[pos + 3]) << 24))
                 : ((static_cast<uint32_t>(data[pos]) << 24) |
                    (static_cast<uint32_t>(data[pos + 1]) << 16) |
                    (static_cast<uint32_t>(data[pos + 2]) << 8) |
                    static_cast<uint32_t>(data[pos + 3]));
    return true;
  };
  uint32_t serial = 0;
  uint32_t count = 0;
  if (!u32(4, &serial) || !u32(8, &count)) return false;
  (void)serial;
  size_t pos = 12;
  for (uint32_t i = 0; i < count; ++i) {
    if (pos + 4 > len) return false;
    const uint8_t type = data[pos];
    uint16_t name_len = 0;
    if (!u16(pos + 2, &name_len)) return false;
    pos += 4;
    if (pos + name_len > len) return false;
    const std::string name(reinterpret_cast<const char*>(data + pos),
                           name_len);
    pos += name_len;
    const size_t name_pad = (4 - (name_len % 4)) % 4;
    if (pos + name_pad > len) return false;
    pos += name_pad;
    if (type == 0) {
      uint32_t raw = 0;
      if (!u32(pos, &raw)) return false;
      pos += 4;
      const int32_t value = static_cast<int32_t>(raw);
      if (name == "Net/DoubleClickTime" && value >= 0) {
        out->has_double_click_time = true;
        out->double_click_time_ms = value;
      } else if (name == "Net/DoubleClickDistance" && value >= 0) {
        out->has_double_click_distance = true;
        out->double_click_distance = value;
      }
    } else if (type == 1) {
      uint32_t value_len = 0;
      if (!u32(pos, &value_len)) return false;
      pos += 4;
      if (pos + value_len > len) return false;
      if (name == "Net/IconThemeName") {
        if (value_len == 0 || value_len > 255) {
          out->icon_theme_invalid = true;
        } else {
          out->icon_theme.assign(
              reinterpret_cast<const char*>(data + pos), value_len);
          out->icon_theme_invalid = false;
        }
      }
      pos += value_len;
      const size_t value_pad = (4 - (value_len % 4)) % 4;
      if (pos + value_pad > len) return false;
      pos += value_pad;
    } else if (type == 2) {
      if (pos + 8 > len) return false;
      pos += 8;
    } else {
      return false;
    }
  }
  return true;
}

// Extracts only Net/IconThemeName. A theme read before a later malformed
// entry is kept in out even though false is returned.
inline bool parse_icon_theme(const uint8_t* data, size_t len,
                             std::string* out) {
  if (!out) return false;
  Settings settings;
  const bool complete = parse_settings(data, len, &settings);
  if (!settings.icon_theme.empty())
    *out = std::move(settings.icon_theme);
  return complete && !settings.icon_theme_invalid;
}

}  // namespace kumiko::xsettings
