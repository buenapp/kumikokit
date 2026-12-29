#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace kumiko::platform {

// Length of the valid UTF-8 sequence at `i`, or 0 when there is none
// (stray bytes, truncation, overlong forms, surrogates, past U+10FFFF).
inline size_t utf8_sequence_length(std::string_view s, size_t i) {
  const auto byte = [&](size_t k) {
    return k < s.size() ? static_cast<unsigned char>(s[k]) : 0u;
  };
  const unsigned lead = byte(i);
  if (lead < 0x80) return 1;
  const size_t len = lead >= 0xC2 && lead <= 0xDF   ? 2
                     : lead >= 0xE0 && lead <= 0xEF ? 3
                     : lead >= 0xF0 && lead <= 0xF4 ? 4
                                                    : 0;
  for (size_t k = 1; k < len; ++k)
    if ((byte(i + k) & 0xC0) != 0x80) return 0;
  const unsigned second = byte(i + 1);
  if ((lead == 0xE0 && second < 0xA0) || (lead == 0xED && second > 0x9F) ||
      (lead == 0xF0 && second < 0x90) || (lead == 0xF4 && second > 0x8F))
    return 0;
  return len;
}

// Replaces invalid UTF-8 bytes with U+FFFD, optionally treating NUL as
// invalid, and truncates at a character boundary to at most max_bytes.
inline std::string sanitize_utf8(std::string_view s,
                                 size_t max_bytes = static_cast<size_t>(-1),
                                 bool replace_nul = false) {
  std::string out;
  out.reserve(s.size() < max_bytes ? s.size() : max_bytes);
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const size_t len =
        (replace_nul && c == 0) ? 0 : utf8_sequence_length(s, i);
    if (len) {
      if (out.size() + len > max_bytes) break;
      out.append(s.data() + i, len);
      i += len;
    } else {
      static constexpr std::string_view kReplacement = "\xEF\xBF\xBD";
      if (out.size() + kReplacement.size() > max_bytes) break;
      out.append(kReplacement);
      ++i;
    }
  }
  return out;
}

// Replaces invalid UTF-8 bytes and NUL with U+FFFD, then truncates at a
// character boundary to at most max_bytes bytes.
inline std::string sanitize_window_title(
    std::string_view title,
    size_t max_bytes = static_cast<size_t>(-1)) {
  return sanitize_utf8(title, max_bytes, true);
}

}  // namespace kumiko::platform
