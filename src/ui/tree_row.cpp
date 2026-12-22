#include "kumikokit/ui/tree_row.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <string>

#include "kumikokit/theme.h"

#ifndef KUMIKOKIT_TREE_CONNECTIONS
#define KUMIKOKIT_TREE_CONNECTIONS 1
#endif

namespace kumiko::tree {

namespace {

constexpr int kMaxVisualDepth = 12;

constexpr float kLegacyRowHeight = 24.0f;
constexpr float kLegacyBaseCenter = 13.0f;
constexpr float kLegacyIndent = 14.0f;
constexpr float kLegacyIconOffset = 7.0f;
constexpr float kLegacyLabelOffset = 27.0f;

std::atomic<bool> g_connections{KUMIKOKIT_TREE_CONNECTIONS != 0};

constexpr Color kConnector = {0x93, 0x9e, 0xac, 0xff};
constexpr Color kBoxBorder = {0x9a, 0xa3, 0xaf, 0xff};
constexpr Color kBoxHover = {0x6e, 0x8f, 0xbf, 0xff};
constexpr Color kBoxOpenBorder = {0x7f, 0x9b, 0xc0, 0xff};
constexpr Color kBoxFillTop = {0xfb, 0xfa, 0xf8, 0xff};
constexpr Color kBoxFillBottom = {0xf1, 0xef, 0xea, 0xff};
constexpr Color kBoxOpenTop = {0xfb, 0xfd, 0xff, 0xff};
constexpr Color kBoxOpenBottom = {0xed, 0xf4, 0xfd, 0xff};
constexpr Color kGlyph = {0x48, 0x55, 0x66, 0xff};
constexpr Color kGlyphOpen = {0x36, 0x5a, 0x8f, 0xff};
constexpr Color kFolderBack = {0x92, 0xb5, 0xee, 0xff};
constexpr Color kFolderFront = {0x6b, 0x99, 0xe4, 0xff};
constexpr Color kFolderFrontSelected = {0x5b, 0x8e, 0xe0, 0xff};
constexpr Color kFolderKeyDot = {0x36, 0x4f, 0x7c, 0xff};
constexpr Color kKeyIcon = {0x7a, 0x87, 0x98, 0xff};
constexpr Color kKeyIconSelected = {0x34, 0x74, 0xcf, 0xff};
constexpr Color kHoverFill = {0xee, 0xf3, 0xf9, 0xff};

int visual_depth(int depth) {
  return std::clamp(depth, 0, kMaxVisualDepth);
}

TreeStyle& mutable_style() {
  static TreeStyle current = classic_modern_style();
  return current;
}

float center_x_for_style(const TreeStyle& st, int depth) {
  return st.base_center_x + visual_depth(depth) * st.indent;
}

float icon_left_for_style(const TreeStyle& st, int depth) {
  return center_x_for_style(st, depth) + st.icon_offset;
}

float label_left_for_style(const TreeStyle& st, int depth) {
  return center_x_for_style(st, depth) + st.label_offset;
}

float legacy_center_x(int depth) {
  return kLegacyBaseCenter + visual_depth(depth) * kLegacyIndent;
}

Color connector_color(const TreeStyle& st) {
  if (!st.crisp) return kConnector;
  const ThemeColors& colors = Theme::colors();
  return mix(colors.text_disabled, colors.text_dim, 0.35f);
}

void dot(Canvas& canvas, float x, float y, Color color, bool crisp) {
  if (crisp) {
    canvas.fill_rect({x, y, 1.0f, 1.0f}, color);
    return;
  }
  constexpr float r = 0.65f;
  canvas.fill_rounded_rect({x - r, y - r, r * 2, r * 2}, r, color);
}

void paint_sharp_connectors(Canvas& canvas, const Rect& row,
                            const TreeRowInfo& info, const TreeStyle& st) {
  const int depth = visual_depth(info.depth);
  const Color color = connector_color(st);
  const int box_px =
      std::max(1, static_cast<int>(std::lround(st.expander_size)));
  const int box_top =
      static_cast<int>(std::floor((row.h - box_px) * 0.5f));
  const int center_y = box_top + box_px / 2;
  const int phase = center_y & 1;
  const int first_y = phase ? 1 : 2;
  const int last_limit = static_cast<int>(std::floor(row.h)) - 1;
  int last_y = last_limit;
  while (last_y > 0 && (last_y & 1) != phase) --last_y;
  const float cx_f = column_center_x(depth);
  const int cx = static_cast<int>(std::floor(cx_f));
  const bool is_folder = info.is_folder;

  auto vertical = [&](int x, int y0, int y1) {
    if (y1 < y0) return;
    int start = first_y;
    while (start < y0) start += 2;
    for (int y = start; y <= y1; y += 2)
      dot(canvas, static_cast<float>(x), row.y + static_cast<float>(y),
          color, true);
  };
  auto horizontal = [&](int x0, int x1, int y) {
    for (int x = x0; x <= x1; x += 2)
      dot(canvas, static_cast<float>(x),
          row.y + static_cast<float>(y), color, true);
  };

  if (depth > 0) {
    for (int col = 0; col < depth; ++col) {
      bool draw = false;
      bool full = false;
      if (col == depth - 1) {
        draw = true;
        full = info.has_next_sibling;
      } else if (col < 32 &&
                 ((info.connector_mask >> col) & 1u) != 0) {
        draw = true;
        full = true;
      }
      if (!draw) continue;
      const int x = static_cast<int>(
          std::floor(column_center_x(col)));
      vertical(x, first_y, full ? last_y : center_y);
    }
    const int parent_x = static_cast<int>(
        std::floor(column_center_x(depth - 1)));
    const int icon_x = static_cast<int>(
        std::floor(icon_left(depth))) - 2;
    horizontal(parent_x + 2, icon_x, center_y);
  } else if (is_folder) {
    const int icon_x = static_cast<int>(
        std::floor(icon_left(0))) - 2;
    horizontal(cx + box_px / 2 + 1, icon_x, center_y);
  } else if (info.has_previous_sibling || info.has_next_sibling) {
    const int icon_x = static_cast<int>(
        std::floor(icon_left(0))) - 2;
    horizontal(cx + 2, icon_x, center_y);
    const int y0 = info.has_previous_sibling ? 0 : center_y;
    const int y1 = info.has_next_sibling ? last_y : center_y;
    vertical(cx, y0, y1);
  }

  if (is_folder) {
    if (depth == 0) {
      if (info.has_previous_sibling) vertical(cx, 0, box_top - 1);
      if (info.expanded || info.has_next_sibling)
        vertical(cx, box_top + box_px, last_y);
    } else if (info.expanded) {
      vertical(cx, box_top + box_px, last_y);
    }
  }
}

void paint_smooth_connectors(Canvas& canvas, const Rect& row,
                             const TreeRowInfo& info, const TreeStyle& st) {
  const int depth = visual_depth(info.depth);
  const Color color = kConnector;
  const float top = row.y;
  const float bottom = row.y + row.h;
  const float cy = top + row.h * 0.5f;
  const float box_half = st.expander_size * 0.5f;
  const float cx = column_center_x(depth);
  const bool is_folder = info.is_folder;

  auto vertical = [&](float x, float y0, float y1) {
    if (y1 < y0) return;
    for (float y = top + 2.0f; y <= bottom - 2.0f + 0.01f; y += 4.0f) {
      if (y >= y0 && y <= y1) dot(canvas, x, y, color, false);
    }
  };
  auto horizontal = [&](float start_x, float end_x, float y) {
    for (float x = start_x; x <= end_x + 0.01f; x += 4.0f)
      dot(canvas, x, y, color, false);
  };

  if (depth > 0) {
    for (int col = 0; col < depth; ++col) {
      const float x = center_x_for_style(st, col);
      bool draw = false;
      bool full = false;
      if (col == depth - 1) {
        draw = true;
        full = info.has_next_sibling;
      } else if (col < 32 &&
                 ((info.connector_mask >> col) & 1u) != 0) {
        draw = true;
        full = true;
      }
      if (!draw) continue;
      vertical(x, top + 2.0f, full ? bottom - 2.0f : cy);
    }
    const float parent_x = center_x_for_style(st, depth - 1);
    const float target_x = icon_left(depth) - 1.0f;
    horizontal(parent_x + 4.0f, target_x, cy);
  } else if (is_folder) {
    const float target_x = icon_left(0) - 1.0f;
    horizontal(cx + box_half + 2.0f, target_x, cy);
  } else if (info.has_previous_sibling || info.has_next_sibling) {
    const float target_x = icon_left(0) - 1.0f;
    horizontal(cx + 4.0f, target_x, cy);
    const float y0 = info.has_previous_sibling ? top + 2.0f : cy;
    const float y1 = info.has_next_sibling ? bottom - 2.0f : cy;
    vertical(cx, y0, y1);
  }

  if (is_folder) {
    const float box_bottom = cy + box_half + 0.5f;
    if (depth == 0 && info.has_previous_sibling) {
      for (float y = top + 2.0f; y < cy - box_half; y += 4.0f)
        dot(canvas, cx, y, color, false);
    }
    if (info.expanded || (depth == 0 && info.has_next_sibling)) {
      for (float y = top + 2.0f; y <= bottom - 2.0f + 0.01f; y += 4.0f) {
        if (y > box_bottom) dot(canvas, cx, y, color, false);
      }
    }
  }
}

void circle_stroke(Canvas& canvas, Point center, float radius, Color color,
                   float width) {
  constexpr int kSegments = 12;
  constexpr float kTau = 6.28318530718f;
  Point prev{center.x + radius, center.y};
  for (int i = 1; i <= kSegments; ++i) {
    const float angle = kTau * static_cast<float>(i) /
                        static_cast<float>(kSegments);
    const Point next{center.x + radius * std::cos(angle),
                     center.y + radius * std::sin(angle)};
    canvas.stroke_line(prev, next, color, width);
    prev = next;
  }
}

void paint_chevron(Canvas& canvas, Point center, bool expanded, Color color) {
  const float cx = center.x;
  const float cy = center.y;
  if (expanded) {
    canvas.stroke_line({cx - 4, cy - 2}, {cx, cy + 3}, color, 1.4f);
    canvas.stroke_line({cx, cy + 3}, {cx + 4, cy - 2}, color, 1.4f);
  } else {
    canvas.stroke_line({cx - 2, cy - 4}, {cx + 3, cy}, color, 1.4f);
    canvas.stroke_line({cx + 3, cy}, {cx - 2, cy + 4}, color, 1.4f);
  }
}

std::string ellipsize(Canvas& canvas, std::string_view text,
                      const FontSpec& font, float max_width) {
  if (max_width <= 0.0f) return {};
  if (canvas.measure_text(text, font) <= max_width)
    return std::string(text);
  const std::string_view ellipsis = "\xE2\x80\xA6";
  const float ellipsis_w = canvas.measure_text(ellipsis, font);
  if (max_width <= ellipsis_w) return {};
  size_t low = 0, high = text.size(), best = 0;
  while (low < high) {
    size_t mid = low + (high - low + 1) / 2;
    if (mid < text.size()) {
      while (mid > low &&
             (static_cast<unsigned char>(text[mid]) & 0xC0) == 0x80)
        --mid;
    }
    if (mid == low) break;
    const float width =
        canvas.measure_text(text.substr(0, mid), font) + ellipsis_w;
    if (width <= max_width) {
      best = mid;
      low = mid;
    } else {
      high = mid - 1;
    }
  }
  std::string result(text.substr(0, best));
  result.append(ellipsis);
  return result;
}

}  // namespace

bool connections_enabled() {
  return g_connections.load(std::memory_order_relaxed);
}

void set_connections_enabled(bool enabled) {
  g_connections.store(enabled, std::memory_order_relaxed);
}

TreeStyle classic_modern_style() {
  TreeStyle st;
  st.connectors = TreeConnectorStyle::Dotted;
  st.expander = TreeExpanderStyle::PlusMinusBox;
  st.crisp = false;
  st.bold_folders = true;
  st.row_height = 28.0f;
  st.base_center_x = 26.0f;
  st.indent = 18.0f;
  st.expander_size = 14.0f;
  st.icon_offset = 14.0f;
  st.label_offset = 38.0f;
  st.icon_size = 16.0f;
  st.font_size = 12.5f;
  st.selected_text = Color::rgb(0x16, 0x3b, 0x6f);
  st.icon_provider.reset();
  return st;
}

TreeStyle sharp_classic_style() {
  TreeStyle st = classic_modern_style();
  st.crisp = true;
  st.bold_folders = false;
  st.row_height = 24.0f;
  st.expander_size = 11.0f;
  st.font_size = 12.0f;
  return st;
}

TreeStyle modern_style() {
  TreeStyle st = classic_modern_style();
  st.connectors = TreeConnectorStyle::None;
  st.expander = TreeExpanderStyle::Chevron;
  st.crisp = false;
  st.bold_folders = false;
  st.row_height = 26.0f;
  st.base_center_x = 16.0f;
  st.indent = 18.0f;
  st.expander_size = 14.0f;
  st.icon_offset = 14.0f;
  st.label_offset = 38.0f;
  st.icon_size = 16.0f;
  st.font_size = 12.0f;
  return st;
}

const TreeStyle& style() { return mutable_style(); }

void set_style(const TreeStyle& st) { mutable_style() = st; }

void reset_style() { mutable_style() = classic_modern_style(); }

float row_height() {
  return connections_enabled() ? style().row_height : kLegacyRowHeight;
}

float column_center_x(int depth) {
  return connections_enabled() ? center_x_for_style(style(), depth)
                               : legacy_center_x(depth);
}

float expander_size() {
  return connections_enabled() ? style().expander_size : 14.0f;
}

float icon_left(int depth) {
  return connections_enabled() ? icon_left_for_style(style(), depth)
                               : legacy_center_x(depth) + kLegacyIconOffset;
}

float label_left(int depth) {
  return connections_enabled() ? label_left_for_style(style(), depth)
                               : legacy_center_x(depth) + kLegacyLabelOffset;
}

void paint_row_background(Canvas& canvas, const Rect& row, bool selected,
                          bool hovered) {
  if (connections_enabled()) {
    const ThemeColors& colors = Theme::colors();
    const Rect pill{row.x + 3, row.y + 1, row.w - 6, row.h - 2};
    if (selected) {
      canvas.fill_rounded_rect(pill, 4.0f, colors.selection_border);
      canvas.fill_rounded_rect_gradient(
          {pill.x + 1, pill.y + 1, pill.w - 2, pill.h - 2}, 3.0f,
          colors.selection_face_top, colors.selection_face_bottom);
    } else if (hovered) {
      canvas.fill_rounded_rect(pill, 4.0f, kHoverFill);
    }
    return;
  }
  const ThemeColors& colors = Theme::colors();
  canvas.fill_rect(row, colors.chrome);
  if (selected) {
    canvas.fill_rect(row, colors.selection);
    canvas.fill_rect({row.x, row.y, 3, row.h}, colors.accent);
  }
}

void paint_connectors(Canvas& canvas, const Rect& row,
                      const TreeRowInfo& info) {
  if (!connections_enabled()) return;
  const TreeStyle& st = style();
  if (st.connectors == TreeConnectorStyle::None) return;
  if (st.crisp)
    paint_sharp_connectors(canvas, row, info, st);
  else
    paint_smooth_connectors(canvas, row, info, st);
}

void paint_expander(Canvas& canvas, const Rect& row, const TreeRowInfo& info,
                    bool hovered) {
  if (!info.is_folder) return;
  const float cy = row.y + row.h * 0.5f;
  if (!connections_enabled()) {
    const ThemeColors& colors = Theme::colors();
    paint_chevron(canvas, {legacy_center_x(info.depth), cy}, info.expanded,
                  colors.text_dim);
    return;
  }
  const TreeStyle& st = style();
  const float cx = column_center_x(info.depth);
  if (st.expander == TreeExpanderStyle::Chevron) {
    paint_chevron(canvas, {cx, cy}, info.expanded,
                  Theme::colors().text_dim);
    return;
  }
  const ThemeColors& colors = Theme::colors();
  if (st.crisp) {
    const int size =
        std::max(5, static_cast<int>(std::lround(st.expander_size)));
    const int ix = static_cast<int>(std::floor(cx)) - size / 2;
    const int iy = static_cast<int>(
        std::floor(row.y + (row.h - size) * 0.5f));
    const Color border = hovered ? colors.accent : colors.control_border;
    const Color fill = mix(colors.panel, colors.bevel_light, 0.65f);
    canvas.fill_rect({static_cast<float>(ix), static_cast<float>(iy),
                      static_cast<float>(size), static_cast<float>(size)},
                     border);
    canvas.fill_rect({static_cast<float>(ix + 1),
                      static_cast<float>(iy + 1),
                      static_cast<float>(size - 2),
                      static_cast<float>(size - 2)},
                     fill);
    const Color glyph = hovered ? colors.accent_strong : colors.text;
    const int center_x = ix + size / 2;
    const int center = iy + size / 2;
    const int arm = std::max(3, size / 2);
    const int arm_x = center_x - arm / 2;
    const int arm_y = center - arm / 2;
    canvas.fill_rect({static_cast<float>(arm_x),
                      static_cast<float>(center), static_cast<float>(arm),
                      1.0f},
                     glyph);
    if (!info.expanded) {
      canvas.fill_rect({static_cast<float>(center_x),
                        static_cast<float>(arm_y), 1.0f,
                        static_cast<float>(arm)},
                       glyph);
    }
    return;
  }

  const float half = st.expander_size * 0.5f;
  const Rect box{cx - half, cy - half, st.expander_size, st.expander_size};
  const Color border = hovered ? kBoxHover
                               : (info.expanded ? kBoxOpenBorder : kBoxBorder);
  const Color fill_top = info.expanded ? kBoxOpenTop : kBoxFillTop;
  const Color fill_bottom =
      info.expanded ? kBoxOpenBottom : kBoxFillBottom;
  canvas.fill_rounded_rect(box, 3.0f, border);
  const Rect inner = box.inset(1);
  canvas.fill_rounded_rect_gradient(inner, 2.0f, fill_top, fill_bottom);
  if (!hovered) {
    canvas.stroke_line({inner.x + 2.0f, inner.y + 0.5f},
                       {inner.right() - 2.0f, inner.y + 0.5f},
                       Color::rgba(255, 255, 255, 170), 1.0f);
  }

  const Color glyph = info.expanded ? kGlyphOpen : kGlyph;
  const float arm = 3.1f;
  const float thickness = 1.2f;
  canvas.fill_rounded_rect(
      {cx - arm, cy - thickness * 0.5f, arm * 2, thickness},
      thickness * 0.5f, glyph);
  if (!info.expanded) {
    canvas.fill_rounded_rect(
        {cx - thickness * 0.5f, cy - arm, thickness, arm * 2},
        thickness * 0.5f, glyph);
  }
}

void paint_folder_icon(Canvas& canvas, Point top_left, bool selected,
                       bool is_folder_key, bool expanded) {
  if (connections_enabled()) {
    const TreeStyle& st = style();
    if (st.icon_provider &&
        st.icon_provider->paint_folder(canvas, top_left, st.icon_size,
                                       selected, expanded,
                                       is_folder_key))
      return;
  }
  const float x = top_left.x;
  const float y = top_left.y;
  if (!connections_enabled()) {
    const ThemeColors& colors = Theme::colors();
    const Color icon =
        selected ? colors.accent
                 : mix(colors.text_dim, colors.accent, 0.55f);
    canvas.fill_rect({x, y + 2, 6, 3}, icon);
    canvas.fill_rounded_rect({x, y + 4, 14, 9}, 2.0f, icon);
    if (is_folder_key)
      canvas.fill_rounded_rect({x + 9, y + 9, 4, 4}, 2.0f, colors.text);
    return;
  }
  // 18 x 15 two-tone folder inside the 16 px icon box.
  canvas.fill_rounded_rect({x + 1, y + 1, 9, 5}, 1.4f, kFolderBack);
  canvas.fill_rect({x + 1, y + 3, 10, 3}, kFolderBack);
  canvas.fill_rounded_rect({x + 1, y + 4, 16, 9.6f}, 2.0f,
                           selected ? kFolderFrontSelected : kFolderFront);
  canvas.fill_rounded_rect({x + 2.2f, y + 5.2f, 13.6f, 1.0f}, 0.5f,
                           Color::rgba(255, 255, 255, 56));
  if (is_folder_key)
    canvas.fill_rounded_rect({x + 11.8f, y + 9.2f, 4.2f, 4.2f}, 2.1f,
                             kFolderKeyDot);
}

void paint_key_icon(Canvas& canvas, Point top_left, bool selected) {
  if (connections_enabled()) {
    const TreeStyle& st = style();
    if (st.icon_provider &&
        st.icon_provider->paint_key(canvas, top_left, st.icon_size,
                                    selected))
      return;
  }
  const float x = top_left.x;
  const float y = top_left.y;
  if (!connections_enabled()) {
    const ThemeColors& colors = Theme::colors();
    const Color icon = selected ? colors.accent : colors.text_dim;
    const float ix = x + 4;
    const float cy = y + 8;
    canvas.fill_rounded_rect({ix + 4, cy - 3, 6, 6}, 3.0f, icon);
    canvas.stroke_line({ix + 10, cy}, {ix + 15, cy}, icon, 1.3f);
    canvas.stroke_line({ix + 13, cy}, {ix + 13, cy + 3}, icon, 1.3f);
    return;
  }
  const Color color = selected ? kKeyIconSelected : kKeyIcon;
  const float cy = y + 8.0f;
  circle_stroke(canvas, {x + 4.4f, cy}, 2.35f, color, 1.55f);
  canvas.stroke_line({x + 6.8f, cy}, {x + 14.0f, cy}, color, 1.55f);
  canvas.stroke_line({x + 11.4f, cy}, {x + 11.4f, cy + 2.8f}, color, 1.55f);
  canvas.stroke_line({x + 13.7f, cy}, {x + 13.7f, cy + 2.2f}, color, 1.55f);
}

void paint_server_icon(Canvas& canvas, Point top_left, bool selected) {
  if (connections_enabled()) {
    const TreeStyle& st = style();
    if (st.icon_provider &&
        st.icon_provider->paint_server(canvas, top_left, st.icon_size,
                                       selected))
      return;
  }
  const ThemeColors& colors = Theme::colors();
  const int x = static_cast<int>(std::floor(top_left.x));
  const int y = static_cast<int>(std::floor(top_left.y));
  const Color border =
      selected ? colors.accent_strong : colors.control_border;
  const Color fill =
      selected ? colors.accent_soft
               : mix(colors.panel, colors.bevel_light, 0.65f);
  auto unit = [&](int uy) {
    canvas.fill_rect({static_cast<float>(x + 1), static_cast<float>(uy),
                      14.0f, 6.0f},
                     border);
    canvas.fill_rect({static_cast<float>(x + 2),
                      static_cast<float>(uy + 1), 12.0f, 4.0f},
                     fill);
    canvas.fill_rect({static_cast<float>(x + 3),
                      static_cast<float>(uy + 2), 2.0f, 2.0f},
                     selected ? colors.accent_strong : colors.accent);
    canvas.fill_rect({static_cast<float>(x + 6),
                      static_cast<float>(uy + 2), 6.0f, 1.0f},
                     colors.text_dim);
    canvas.fill_rect({static_cast<float>(x + 6),
                      static_cast<float>(uy + 4), 4.0f, 1.0f},
                     colors.text_disabled);
  };
  unit(y + 2);
  unit(y + 9);
}

void paint_label(Canvas& canvas, const Rect& row, float x, float max_right,
                 std::string_view text, bool selected, bool is_folder,
                 bool dim) {
  const bool connected = connections_enabled();
  const TreeStyle& st = style();
  const float font_size = connected ? st.font_size : 12.0f;
  const bool bold = connected && st.bold_folders && is_folder;
  const FontSpec font{font_size, bold, false};
  const ThemeColors& colors = Theme::colors();
  const Color color =
      dim ? colors.text_dim
          : (selected ? (connected ? st.selected_text : colors.accent_strong)
                      : colors.text);
  const float clip_w = std::max(0.0f, max_right - x);
  if (clip_w <= 0.0f || text.empty()) return;
  const std::string shown = ellipsize(canvas, text, font, clip_w);
  if (shown.empty()) return;
  const float baseline =
      std::floor(row.y + row.h * 0.5f) + (connected && st.crisp ? 4.0f : 4.3f);
  canvas.save();
  canvas.push_clip({x, row.y, clip_w, row.h});
  canvas.draw_text(shown, {x, baseline}, font, color);
  canvas.pop_clip();
  canvas.restore();
}

}  // namespace kumiko::tree
