#pragma once

// Picks a face from a font family's styles by style name and face flags.
// The flag bits are the Haiku face flags (B_ITALIC_FACE and friends), kept
// here as plain constants so the choice can be tested without Haiku headers.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kumiko::raster {

struct FontStyleOption {
  std::string_view name;
  uint16_t flags = 0;
};

struct FontStyleChoice {
  size_t index = static_cast<size_t>(-1);
  bool italic = false;
  bool synthetic_italic = false;
};

namespace font_style_detail {

constexpr uint16_t kItalicFace = 0x0001;
constexpr uint16_t kRegularFace = 0x0040;
constexpr uint16_t kCondensedFace = 0x0080;
constexpr uint16_t kLightFace = 0x0100;
constexpr uint16_t kHeavyFace = 0x0200;
constexpr uint16_t kBoldFace = 0x0020;

inline std::string compact_style_name(std::string_view name) {
  std::string out;
  out.reserve(name.size());
  for (unsigned char ch : name) {
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<unsigned char>(ch - 'A' + 'a');
    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
      out.push_back(static_cast<char>(ch));
  }
  return out;
}

inline bool contains(std::string_view text, std::string_view part) {
  return text.find(part) != std::string_view::npos;
}

inline int style_weight(std::string_view compact, uint16_t flags) {
  if (contains(compact, "thin")) return 100;
  if (contains(compact, "extralight") || contains(compact, "ultralight"))
    return 200;
  if (contains(compact, "semilight") || contains(compact, "demilight"))
    return 350;
  if (contains(compact, "light")) return 300;
  if (contains(compact, "extrabold") || contains(compact, "ultrabold"))
    return 800;
  if (contains(compact, "semibold") || contains(compact, "demibold"))
    return 600;
  if (contains(compact, "black") || contains(compact, "heavy")) return 900;
  if (contains(compact, "bold")) return 700;
  if (contains(compact, "medium")) return 500;
  if (contains(compact, "regular") || contains(compact, "book") ||
      contains(compact, "roman") || contains(compact, "normal"))
    return 400;
  if (contains(compact, "italic") || contains(compact, "oblique"))
    return 400;
  if (flags & kHeavyFace) return 900;
  if (flags & kBoldFace) return 700;
  if (flags & kLightFace) return 300;
  if (flags & kRegularFace) return 400;
  return 400;
}

}  // namespace font_style_detail

inline FontStyleChoice choose_font_style(
    std::span<const FontStyleOption> styles, bool bold, bool italic) {
  using namespace font_style_detail;
  if (styles.empty()) return {};

  struct Info {
    size_t index = 0;
    bool italic = false;
    bool condensed = false;
    bool light = false;
    int weight = 400;
  };
  std::vector<Info> infos;
  infos.reserve(styles.size());
  for (size_t i = 0; i < styles.size(); ++i) {
    const std::string compact = compact_style_name(styles[i].name);
    const uint16_t flags = styles[i].flags;
    Info info;
    info.index = i;
    info.italic = (flags & kItalicFace) != 0 || contains(compact, "italic") ||
                  contains(compact, "oblique");
    info.condensed = (flags & kCondensedFace) != 0 ||
                     contains(compact, "condensed") ||
                     contains(compact, "narrow");
    info.weight = style_weight(compact, flags);
    info.light = info.weight <= 350 ||
                 ((flags & kLightFace) != 0 && info.weight < 400);
    infos.push_back(info);
  }

  constexpr size_t kNone = static_cast<size_t>(-1);
  auto choose_group = [&](bool want_italic) -> FontStyleChoice {
    std::vector<const Info*> candidates;
    for (const Info& info : infos)
      if (info.italic == want_italic) candidates.push_back(&info);
    if (candidates.empty()) return {};

    bool has_normal_width = false;
    for (const Info* candidate : candidates)
      if (!candidate->condensed) {
        has_normal_width = true;
        break;
      }
    if (has_normal_width) {
      std::vector<const Info*> normal;
      normal.reserve(candidates.size());
      for (const Info* candidate : candidates)
        if (!candidate->condensed) normal.push_back(candidate);
      candidates = std::move(normal);
    }

    const int target = bold ? 700 : 400;
    auto distance = [&](const Info* info) {
      return info->weight > target ? info->weight - target
                                   : target - info->weight;
    };
    const Info* best = nullptr;
    for (const Info* candidate : candidates) {
      if (!best) {
        best = candidate;
        continue;
      }
      const int candidate_distance = distance(candidate);
      const int best_distance = distance(best);
      if (candidate_distance != best_distance) {
        if (candidate_distance < best_distance) best = candidate;
        continue;
      }
      if (candidate->light != best->light) {
        if (!candidate->light) best = candidate;
        continue;
      }
      if (candidate->weight != best->weight) {
        if (candidate->weight < best->weight) best = candidate;
        continue;
      }
      if (candidate->index < best->index) best = candidate;
    }
    if (!best) return {};
    return {best->index, best->italic, false};
  };

  if (italic) {
    FontStyleChoice choice = choose_group(true);
    if (choice.index != kNone) return choice;
    choice = choose_group(false);
    if (choice.index != kNone) {
      choice.synthetic_italic = true;
      return choice;
    }
    return {};
  }
  FontStyleChoice choice = choose_group(false);
  if (choice.index != kNone) return choice;
  return choose_group(true);
}

}  // namespace kumiko::raster
