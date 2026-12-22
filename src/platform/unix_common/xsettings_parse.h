#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace kumiko::xsettings {

// Parses an XSETTINGS property blob and extracts the Net/IconThemeName
// string. Returns false for truncated, malformed or non-string payloads.
inline bool parse_icon_theme(const uint8_t* data, size_t len,
                             std::string* out) {
  if (!data || !out || len < 12) return false;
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
      if (pos + 4 > len) return false;
      pos += 4;
    } else if (type == 1) {
      uint32_t value_len = 0;
      if (!u32(pos, &value_len)) return false;
      pos += 4;
      if (pos + value_len > len) return false;
      if (name == "Net/IconThemeName") {
        if (value_len == 0 || value_len > 255) return false;
        *out = std::string(reinterpret_cast<const char*>(data + pos),
                           value_len);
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

}  // namespace kumiko::xsettings
