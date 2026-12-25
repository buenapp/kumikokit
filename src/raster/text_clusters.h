#pragma once

// Shared UTF-8 decoding and grapheme-ish clustering for the text layout
// engine and the shared editing model. Malformed bytes decode as one
// U+FFFD cluster per invalid byte without consuming past the end.

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace kumiko::text::utf8 {

struct Decoded {
  uint32_t cp;
  uint32_t len;  // bytes consumed; never runs past the end of the text
};

inline Decoded decode_cp(std::string_view s, size_t i) {
  const auto c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) return {c, 1};
  uint32_t want = 0;
  uint32_t cp = 0;
  if ((c & 0xE0) == 0xC0) { want = 2; cp = c & 0x1F; }
  else if ((c & 0xF0) == 0xE0) { want = 3; cp = c & 0x0F; }
  else if ((c & 0xF8) == 0xF0) { want = 4; cp = c & 0x07; }
  else return {0xFFFD, 1};
  uint32_t len = 1;
  while (len < want && i + len < s.size() &&
         (static_cast<unsigned char>(s[i + len]) & 0xC0) == 0x80) {
    cp = (cp << 6) | (static_cast<unsigned char>(s[i + len]) & 0x3F);
    ++len;
  }
  return {len == want ? cp : 0xFFFD, len};
}

inline bool in(uint32_t cp, uint32_t lo, uint32_t hi) {
  return cp >= lo && cp <= hi;
}

// Combining/extend code points that join the preceding cluster.
inline bool is_extend(uint32_t cp) {
  return in(cp, 0x0300, 0x036F) || in(cp, 0x1AB0, 0x1AFF) ||
         in(cp, 0x1DC0, 0x1DFF) || in(cp, 0x20D0, 0x20FF) ||
         in(cp, 0xFE00, 0xFE0F) || in(cp, 0xFE20, 0xFE2F) ||
         in(cp, 0xE0100, 0xE01EF) || in(cp, 0x1F3FB, 0x1F3FF) ||
         in(cp, 0xE0020, 0xE007F);
}

inline bool is_zwj(uint32_t cp) { return cp == 0x200D; }

inline bool is_regional(uint32_t cp) { return in(cp, 0x1F1E6, 0x1F1FF); }

// CJK and wide scripts allow a line break between any two clusters.
inline bool is_cjk(uint32_t cp) {
  return in(cp, 0x2E80, 0x2FDF) || in(cp, 0x3000, 0x303F) ||
         in(cp, 0x3040, 0x30FF) || in(cp, 0x3400, 0x4DBF) ||
         in(cp, 0x4E00, 0x9FFF) || in(cp, 0xF900, 0xFAFF) ||
         in(cp, 0xFF00, 0xFFEF) || in(cp, 0x20000, 0x2FA1F);
}

// Appends one Unicode scalar as UTF-8.
inline void append_cp(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

// Byte offset just past the cluster starting at `pos`. This is the one
// forward grapheme walk used by layout, editing and backwards navigation.
inline size_t cluster_end(std::string_view s, size_t pos,
                          size_t* steps = nullptr) {
  if (pos >= s.size()) return s.size();
  const auto decode = [&](size_t at) {
    if (steps) ++*steps;
    return decode_cp(s, at);
  };
  const Decoded first = decode(pos);
  size_t i = pos + first.len;
  if (first.cp == '\r' && i < s.size() && s[i] == '\n') {
    if (steps) ++*steps;
    ++i;  // CRLF is one cluster and one hard line break
  }
  bool regional = is_regional(first.cp);
  while (i < s.size()) {
    const Decoded next = decode(i);
    if (is_extend(next.cp)) {
      i += next.len;
    } else if (is_zwj(next.cp)) {
      i += next.len;  // ZWJ joins the following cluster as well
      if (i < s.size()) i += decode(i).len;
    } else if (regional && is_regional(next.cp)) {
      i += next.len;
      regional = false;  // RI pairs only
    } else {
      break;
    }
  }
  return i;
}

// Splits `s` into grapheme-ish clusters, returning their byte lengths.
inline std::vector<uint32_t> cluster_lengths(std::string_view s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    const size_t start = i;
    i = cluster_end(s, i);
    out.push_back(static_cast<uint32_t>(i - start));
  }
  return out;
}

}  // namespace kumiko::text::utf8
