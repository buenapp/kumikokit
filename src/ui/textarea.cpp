#include "kumikokit/ui/textarea.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <utility>

#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/measure.h"
#include "kumikokit/text_layout.h"
#include "kumikokit/theme.h"
#include "highlight_ranges.h"
#include "kumikokit/ui/root_view.h"
#include "raster/text_clusters.h"
#include "widget_style.h"

namespace kumiko {

namespace {

constexpr float kFontSize = 13;
constexpr float kPadX = 10;
constexpr float kPadY = 6;
constexpr float kWheelLinePx = 24;
constexpr int kBlinkMs = 500;

bool font_equal(const FontSpec& a, const FontSpec& b) { return a == b; }

uint32_t glyph_for_byte(std::string_view content, size_t byte) {
  size_t offset = 0;
  uint32_t glyph = 0;
  for (uint32_t len : text::utf8::cluster_lengths(content)) {
    if (byte < offset + len) return glyph;
    offset += len;
    ++glyph;
  }
  return glyph;
}

uint32_t line_for_glyph(const text::Layout& layout, uint32_t glyph) {
  const auto& lines = layout.lines();
  if (lines.empty()) return 0;
  for (uint32_t i = 0; i < lines.size(); ++i) {
    const uint32_t end = lines[i].glyph_start + lines[i].glyph_count;
    if (glyph < end) return i;
  }
  return static_cast<uint32_t>(lines.size() - 1);
}

float x_for_glyph_on_line(const text::Layout& layout, uint32_t line_index,
                          uint32_t glyph) {
  const auto& lines = layout.lines();
  if (line_index >= lines.size()) return 0;
  const auto& fragments = layout.fragments();
  const text::Line& line = lines[line_index];
  float x = 0;
  for (size_t fi : line.fragments) {
    const text::Fragment& f = fragments[fi];
    const uint32_t start = f.glyph_start;
    const uint32_t end = start + f.glyph_count;
    if (glyph >= end) {
      x = f.bounds.x + f.bounds.w;
      continue;
    }
    if (glyph <= start) return f.bounds.x;
    if (text::is_tab_fragment(f)) return f.bounds.x + f.bounds.w;
    const uint32_t local = glyph - start;
    size_t bytes = 0;
    uint32_t cluster = 0;
    for (uint32_t len : text::utf8::cluster_lengths(f.text)) {
      if (cluster >= local) break;
      bytes += len;
      ++cluster;
    }
    return f.bounds.x + measure_ui_text(f.text.substr(0, bytes), f.font);
  }
  return x;
}

std::string normalize_newlines(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size(); ++i) {
    if (input[i] == '\r') {
      out += '\n';
      if (i + 1 < input.size() && input[i + 1] == '\n') ++i;
    } else {
      out += input[i];
    }
  }
  return out;
}

bool line_visible(const text::Line& line, float visible_top,
                  float visible_bottom) {
  return line.y + line.height > visible_top && line.y < visible_bottom;
}

void draw_layout_text(Canvas& canvas, const text::Layout& layout, Point origin,
                      Color color, float visible_top, float visible_bottom) {
  const auto& fragments = layout.fragments();
  for (const text::Line& line : layout.lines()) {
    if (!line_visible(line, visible_top, visible_bottom)) continue;
    const float baseline = origin.y + line.y + line.height * 0.8f;
    for (size_t fi : line.fragments) {
      const text::Fragment& f = fragments[fi];
      if (text::is_tab_fragment(f)) continue;
      canvas.draw_text(f.text, {origin.x + f.bounds.x, baseline}, f.font,
                       color);
    }
  }
}

void draw_layout_range(Canvas& canvas, const text::Layout& layout,
                       Point origin, uint32_t glyph_begin, uint32_t glyph_end,
                       Color color, float visible_top, float visible_bottom) {
  if (glyph_end <= glyph_begin) return;
  const auto& lines = layout.lines();
  if (lines.empty()) return;
  size_t lo = 0, hi = lines.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (lines[mid].y + lines[mid].height <= visible_top)
      lo = mid + 1;
    else
      hi = mid;
  }
  for (size_t li = lo; li < lines.size(); ++li) {
    const text::Line& line = lines[li];
    if (line.y >= visible_bottom) break;
    const uint32_t line_start = line.glyph_start;
    const uint32_t line_end = line_start + line.glyph_count;
    const uint32_t begin = std::max(glyph_begin, line_start);
    const uint32_t end = std::min(glyph_end, line_end);
    if (end <= begin) continue;
    const float x0 = x_for_glyph_on_line(layout, static_cast<uint32_t>(li),
                                         begin);
    const float x1 = x_for_glyph_on_line(layout, static_cast<uint32_t>(li),
                                         end);
    if (x1 <= x0) continue;
    canvas.fill_rect({origin.x + x0, origin.y + line.y, x1 - x0,
                      line.height},
                     color);
  }
}

void draw_layout_underline(Canvas& canvas, const text::Layout& layout,
                           Point origin, size_t byte_begin, size_t byte_end,
                           std::string_view content, Color color, float width,
                           float visible_top, float visible_bottom) {
  if (byte_end <= byte_begin || layout.lines().empty()) return;
  const uint32_t glyph_begin = glyph_for_byte(content, byte_begin);
  const uint32_t glyph_end = glyph_for_byte(content, byte_end);
  if (glyph_end <= glyph_begin) return;
  for (uint32_t li = 0; li < layout.lines().size(); ++li) {
    const text::Line& line = layout.lines()[li];
    if (!line_visible(line, visible_top, visible_bottom)) continue;
    const uint32_t line_start = line.glyph_start;
    const uint32_t line_end = line_start + line.glyph_count;
    const uint32_t begin = std::max(glyph_begin, line_start);
    const uint32_t end = std::min(glyph_end, line_end);
    if (end <= begin) continue;
    const float x0 = x_for_glyph_on_line(layout, li, begin);
    const float x1 = x_for_glyph_on_line(layout, li, end);
    if (x1 <= x0) continue;
    const float y = origin.y + line.y + line.height * 0.8f + 3.0f;
    canvas.stroke_line({origin.x + x0, y}, {origin.x + x1, y}, color, width);
  }
}

void build_plain_layout(text::Layout& layout, std::string_view content,
                        float width, const FontSpec& font, int tab_width) {
  layout.set_base_style(font, Color{0, 0, 0, 255});
  layout.set_runs({{std::string(content),
                    {font, Color{0, 0, 0, 255}, false, {}, std::nullopt,
                     false}}});
  layout.set_tab_width(tab_width);
  layout.layout(std::max(1.0f, width));
}

}  // namespace

struct TextArea::Impl {
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);

  ~Impl() { *alive = false; }

  struct Paragraph {
    size_t byte_start = 0;
    size_t byte_len = 0;
    size_t break_len = 0;
    std::string content;
    std::string display_content;
    bool uses_composition = false;
    text::Layout layout;
    std::vector<uint32_t> cluster_offsets;
    bool layout_valid = false;
    float layout_top = 0;
    size_t first_visual_line = 0;
  };

  struct CaretPosition {
    size_t byte = 0;
    int side = 0;  // -1 keeps the caret at the end of the previous line
  };

  struct VisualLine {
    size_t paragraph = 0;
    uint32_t local_line = 0;
    float y = 0;
    float height = 0;
    uint32_t glyph_start = 0;
    uint32_t glyph_count = 0;
    size_t byte_start = 0;
    size_t byte_end = 0;
  };

  struct CaretGeometry {
    size_t visual_line = 0;
    size_t paragraph = 0;
    uint32_t local_line = 0;
    float x = 0;
    float content_y = 0;
    float height = 0;
  };

  struct ViewState {
    size_t caret = 0;
    size_t anchor = 0;
    int caret_side = 0;
    float scroll = 0;
  };

  FontSpec base_font{kFontSize};
  std::optional<Color> base_color;
  int tab_width = 4;
  float layout_width = -1;
  float view_height = 0;
  float content_height = 0;
  float scroll_offset = 0;
  std::vector<Paragraph> paragraphs;
  std::vector<VisualLine> lines;
  size_t line_layouts = 0;
  size_t layout_bytes = 0;
  bool lines_dirty = true;
  bool all_layouts_valid = false;
  uint64_t text_revision = 0;
  mutable uint64_t line_layout_value = 0;
  mutable bool line_layout_valid = false;

  bool has_last_view = false;
  ViewState last_view;
  bool has_last_line = false;
  uint64_t last_line_value = 0;
  bool dispatching = false;
  bool dispatch_requested = false;
  int operation_depth = 0;
  int frame_depth = 0;
  bool notification_posted = false;
  uint64_t notification_serial = 0;

  std::vector<std::pair<size_t, size_t>> highlight_ranges;
  bool has_current_highlight = false;
  size_t current_highlight_begin = 0;
  size_t current_highlight_end = 0;
  size_t highlight_range_visits = 0;
  size_t highlight_cluster_measures = 0;

  bool clear_highlights_state() {
    if (highlight_ranges.empty() && !has_current_highlight) return false;
    highlight_ranges.clear();
    has_current_highlight = false;
    current_highlight_begin = 0;
    current_highlight_end = 0;
    return true;
  }

  bool dragging = false;
  bool has_desired_x = false;
  float desired_x = 0;
  int caret_side = 0;
  bool follow_caret_pending = true;
  float last_view_width = -1;
  float last_view_height = -1;

  bool composition_active = false;
  size_t composition_paragraph = 0;
  size_t composition_local_caret = 0;
  std::string composition_text;

  static const std::string& paragraph_text(const Paragraph& p) {
    return p.uses_composition ? p.display_content : p.content;
  }

  size_t layout_paragraph(Paragraph& p, bool count = true) {
    const std::string& content = paragraph_text(p);
    p.cluster_offsets.clear();
    p.cluster_offsets.push_back(0);
    uint32_t offset = 0;
    for (uint32_t len : text::utf8::cluster_lengths(content)) {
      offset += len;
      p.cluster_offsets.push_back(offset);
    }
    build_plain_layout(p.layout, content, layout_width, base_font, tab_width);
    if (count) {
      ++line_layouts;
      layout_bytes += content.size() + p.break_len;
    }
    p.layout_valid = true;
    return p.layout.lines().size();
  }

  void invalidate_all_layouts() {
    for (Paragraph& p : paragraphs) {
      p.layout = text::Layout{};
      p.layout_valid = false;
    }
    lines_dirty = true;
    all_layouts_valid = false;
    line_layout_valid = false;
  }

  void parse_region(std::string_view region, size_t global_start,
                    bool at_document_end, std::vector<Paragraph>& out) {
    size_t start = 0;
    size_t i = 0;
    while (i < region.size()) {
      if (region[i] == '\n') {
        Paragraph p;
        p.byte_start = global_start + start;
        p.byte_len = i - start;
        p.break_len = 1;
        p.content.assign(region.substr(start, p.byte_len));
        out.push_back(std::move(p));
        ++i;
        start = i;
      } else {
        ++i;
      }
    }
    if (start < region.size() || at_document_end) {
      Paragraph p;
      p.byte_start = global_start + start;
      p.byte_len = region.size() - start;
      p.break_len = 0;
      p.content.assign(region.substr(start, p.byte_len));
      out.push_back(std::move(p));
    }
  }

  void reset_from_text(const std::string& text) {
    composition_active = false;
    composition_paragraph = 0;
    composition_local_caret = 0;
    composition_text.clear();
    paragraphs.clear();
    parse_region(text, 0, true, paragraphs);
    for (Paragraph& p : paragraphs) layout_paragraph(p);
    all_layouts_valid = true;
    rebuild_lines();
  }

  void ensure_width(const std::string& text, float width) {
    width = std::max(1.0f, width);
    if (layout_width == width && all_layouts_valid) {
      if (lines_dirty) rebuild_lines();
      return;
    }
    if (layout_width != width || paragraphs.empty()) {
      const bool had_paragraphs = !paragraphs.empty();
      layout_width = width;
      if (!had_paragraphs) {
        reset_from_text(text);
        return;
      }
      for (Paragraph& p : paragraphs) p.layout_valid = false;
      all_layouts_valid = false;
    }
    bool relaid = false;
    for (Paragraph& p : paragraphs) {
      if (!p.layout_valid) {
        layout_paragraph(p);
        relaid = true;
      }
    }
    all_layouts_valid = true;
    if (relaid || lines_dirty) rebuild_lines();
  }

  void apply_change(const std::string& new_text, float width,
                    const TextEditModel::Change& change) {
    width = std::max(1.0f, width);
    composition_active = false;
    composition_paragraph = 0;
    composition_local_caret = 0;
    composition_text.clear();
    if (paragraphs.empty() || !change.valid || change.full ||
        layout_width != width) {
      layout_width = width;
      reset_from_text(new_text);
      return;
    }
    const Paragraph& last_paragraph = paragraphs.back();
    const size_t old_size =
        last_paragraph.byte_start + last_paragraph.byte_len +
        last_paragraph.break_len;
    const ptrdiff_t delta =
        static_cast<ptrdiff_t>(new_text.size()) -
        static_cast<ptrdiff_t>(old_size);
    size_t first = paragraph_for_position(change.old_begin);
    size_t last = first;
    if (change.old_end > change.old_begin) {
      last = paragraph_for_position(change.old_end - 1);
      if (last + 1 < paragraphs.size() &&
          change.old_end == paragraphs[last + 1].byte_start)
        ++last;
    }
    const size_t old_region_start = paragraphs[first].byte_start;
    const Paragraph& last_p = paragraphs[last];
    const size_t old_region_end =
        last_p.byte_start + last_p.byte_len + last_p.break_len;
    const size_t new_region_end = static_cast<size_t>(
        static_cast<ptrdiff_t>(old_region_end) + delta);
    const size_t new_region_start = old_region_start;
    const std::string_view region(
        new_text.data() + new_region_start,
        new_region_end - new_region_start);
    std::vector<Paragraph> replacements;
    const bool at_document_end = last + 1 == paragraphs.size();
    parse_region(region, new_region_start, at_document_end, replacements);
    for (Paragraph& p : replacements) layout_paragraph(p);
    const size_t replacement_count = replacements.size();
    paragraphs.erase(paragraphs.begin() + static_cast<ptrdiff_t>(first),
                     paragraphs.begin() + static_cast<ptrdiff_t>(last + 1));
    paragraphs.insert(paragraphs.begin() + static_cast<ptrdiff_t>(first),
                      std::make_move_iterator(replacements.begin()),
                      std::make_move_iterator(replacements.end()));
    const size_t after = first + replacement_count;
    if (delta != 0) {
      for (size_t i = after; i < paragraphs.size(); ++i) {
        paragraphs[i].byte_start = static_cast<size_t>(
            static_cast<ptrdiff_t>(paragraphs[i].byte_start) + delta);
      }
    }
    all_layouts_valid = true;
    rebuild_lines();
  }

  size_t paragraph_for_position(size_t pos) const {
    if (paragraphs.empty()) return 0;
    for (size_t i = 0; i < paragraphs.size(); ++i) {
      const Paragraph& p = paragraphs[i];
      const size_t end = p.byte_start + p.byte_len + p.break_len;
      if (pos >= p.byte_start && pos < end) return i;
      if (pos == p.byte_start && p.byte_len == 0 && p.break_len == 0)
        return i;
    }
    return paragraphs.size() - 1;
  }

  size_t cluster_byte(const Paragraph& p, uint32_t glyph) const {
    if (p.cluster_offsets.empty()) return 0;
    const size_t index =
        std::min<size_t>(glyph, p.cluster_offsets.size() - 1);
    return p.cluster_offsets[index];
  }

  uint32_t glyph_for_local_byte(const Paragraph& p, size_t local_byte) const {
    if (p.cluster_offsets.empty()) return 0;
    const std::string& content = paragraph_text(p);
    const uint32_t key = static_cast<uint32_t>(
        std::min(local_byte, content.size()));
    const auto it =
        std::upper_bound(p.cluster_offsets.begin(), p.cluster_offsets.end(),
                         key);
    size_t glyph = 0;
    if (it != p.cluster_offsets.begin())
      glyph = static_cast<size_t>(it - p.cluster_offsets.begin() - 1);
    return static_cast<uint32_t>(
        std::min<size_t>(glyph, p.layout.glyph_count()));
  }

  void rebuild_lines() {
    lines.clear();
    float y = 0;
    for (size_t pi = 0; pi < paragraphs.size(); ++pi) {
      Paragraph& p = paragraphs[pi];
      p.layout_top = y;
      p.first_visual_line = lines.size();
      const auto& layout_lines = p.layout.lines();
      for (uint32_t li = 0; li < layout_lines.size(); ++li) {
        const text::Line& line = layout_lines[li];
        VisualLine vl;
        vl.paragraph = pi;
        vl.local_line = li;
        vl.y = y;
        vl.height = line.height;
        vl.glyph_start = line.glyph_start;
        vl.glyph_count = line.glyph_count;
        vl.byte_start =
            p.byte_start + cluster_byte(p, line.glyph_start);
        vl.byte_end = p.byte_start +
                      cluster_byte(p, line.glyph_start + line.glyph_count);
        lines.push_back(vl);
        y += line.height;
      }
    }
    content_height = y;
    lines_dirty = false;
    line_layout_valid = false;
  }

  size_t line_at_y(float content_y) const {
    if (lines.empty()) return 0;
    size_t lo = 0;
    size_t hi = lines.size();
    while (lo < hi) {
      const size_t mid = (lo + hi) / 2;
      if (lines[mid].y <= content_y)
        lo = mid + 1;
      else
        hi = mid;
    }
    if (lo == 0) return 0;
    return std::min(lo - 1, lines.size() - 1);
  }

  CaretPosition byte_at(float local_x, float local_y) const {
    if (lines.empty() || paragraphs.empty()) return {};
    const float content_y = local_y - kPadY + scroll_offset;
    const size_t li = line_at_y(content_y);
    const VisualLine& vl = lines[li];
    const Paragraph& p = paragraphs[vl.paragraph];
    const text::Line& line = p.layout.lines()[vl.local_line];
    const float x = local_x - kPadX;
    const uint32_t glyph =
        p.layout.caret_pos_for({x, line.y + line.height * 0.5f});
    const size_t byte = p.byte_start + cluster_byte(p, glyph);
    const int side =
        (glyph == line.glyph_start + line.glyph_count &&
         vl.local_line + 1 < p.layout.lines().size())
            ? -1
            : 0;
    return {byte, side};
  }

  CaretPosition byte_at_line_x(size_t line_index, float x) const {
    if (lines.empty() || paragraphs.empty()) return {};
    const VisualLine& vl = lines[std::min(line_index, lines.size() - 1)];
    const Paragraph& p = paragraphs[vl.paragraph];
    const text::Line& line = p.layout.lines()[vl.local_line];
    const uint32_t glyph =
        p.layout.caret_pos_for({x, line.y + line.height * 0.5f});
    const size_t byte = p.byte_start + cluster_byte(p, glyph);
    const int side =
        (glyph == line.glyph_start + line.glyph_count &&
         vl.local_line + 1 < p.layout.lines().size())
            ? -1
            : 0;
    return {byte, side};
  }

  bool soft_wrap_after_visual(size_t visual_line) const {
    if (visual_line >= lines.size()) return false;
    const VisualLine& vl = lines[visual_line];
    if (vl.paragraph >= paragraphs.size()) return false;
    return vl.local_line + 1 <
           paragraphs[vl.paragraph].layout.lines().size();
  }

  CaretGeometry caret_geometry(size_t pos, int side = 0) const {
    CaretGeometry out;
    if (paragraphs.empty() || lines.empty()) {
      out.height = ui_line_height(base_font);
      return out;
    }
    const size_t pi = paragraph_for_position(pos);
    const Paragraph& p = paragraphs[pi];
    const size_t local =
        pos > p.byte_start ? std::min(pos - p.byte_start, p.byte_len) : 0;
    const uint32_t glyph = glyph_for_local_byte(p, local);
    uint32_t li = line_for_glyph(p.layout, glyph);
    if (side < 0 && li > 0) {
      const auto& layout_lines = p.layout.lines();
      const uint32_t prev_end = layout_lines[li - 1].glyph_start +
                                layout_lines[li - 1].glyph_count;
      if (prev_end == glyph && layout_lines[li].glyph_start == glyph) --li;
    }
    const auto& layout_lines = p.layout.lines();
    const float line_y = li < layout_lines.size() ? layout_lines[li].y : 0;
    const float line_h =
        li < layout_lines.size() ? layout_lines[li].height
                                 : ui_line_height(base_font);
    out.paragraph = pi;
    out.local_line = li;
    out.x = x_for_glyph_on_line(p.layout, li, glyph);
    out.content_y = p.layout_top + line_y;
    out.height = line_h;
    out.visual_line = p.first_visual_line + li;
    return out;
  }

  CaretGeometry composition_caret_geometry(size_t insert_bytes) const {
    CaretGeometry out;
    if (!composition_active || composition_paragraph >= paragraphs.size() ||
        lines.empty()) {
      out.height = ui_line_height(base_font);
      return out;
    }
    const Paragraph& p = paragraphs[composition_paragraph];
    const size_t local = std::min(
        composition_local_caret +
            std::min(insert_bytes, composition_text.size()),
        p.display_content.size());
    const uint32_t glyph = glyph_for_local_byte(p, local);
    const uint32_t li = line_for_glyph(p.layout, glyph);
    const auto& layout_lines = p.layout.lines();
    const float line_y = li < layout_lines.size() ? layout_lines[li].y : 0;
    const float line_h =
        li < layout_lines.size() ? layout_lines[li].height
                                 : ui_line_height(base_font);
    out.paragraph = composition_paragraph;
    out.local_line = li;
    out.x = x_for_glyph_on_line(p.layout, li, glyph);
    out.content_y = p.layout_top + line_y;
    out.height = line_h;
    out.visual_line = p.first_visual_line + li;
    return out;
  }

  void clear_composition() {
    if (!composition_active) return;
    composition_active = false;
    if (composition_paragraph < paragraphs.size()) {
      Paragraph& p = paragraphs[composition_paragraph];
      if (p.uses_composition) {
        p.uses_composition = false;
        p.display_content.clear();
        layout_paragraph(p, false);
      }
    }
    composition_paragraph = 0;
    composition_local_caret = 0;
    composition_text.clear();
    rebuild_lines();
  }

  void set_composition(size_t caret_pos, bool active,
                       const std::string& text) {
    if (composition_active && composition_paragraph < paragraphs.size()) {
      Paragraph& old = paragraphs[composition_paragraph];
      if (old.uses_composition) {
        old.uses_composition = false;
        old.display_content.clear();
        layout_paragraph(old, false);
      }
    }
    composition_active = false;
    composition_paragraph = 0;
    composition_local_caret = 0;
    composition_text.clear();
    if (active && !paragraphs.empty()) {
      const size_t pi = paragraph_for_position(caret_pos);
      Paragraph& p = paragraphs[pi];
      const size_t local =
          caret_pos > p.byte_start
              ? std::min(caret_pos - p.byte_start, p.byte_len)
              : 0;
      p.uses_composition = true;
      p.display_content =
          p.content.substr(0, local) + text + p.content.substr(local);
      layout_paragraph(p, false);
      composition_active = true;
      composition_paragraph = pi;
      composition_local_caret = local;
      composition_text = text;
    }
    rebuild_lines();
  }

  float line_height() const { return ui_line_height(base_font); }

  float max_scroll() const {
    const float viewport = std::max(0.0f, view_height - 2.0f * kPadY);
    return std::max(0.0f, content_height - viewport);
  }

  bool set_scroll(float offset) {
    const float clamped = std::clamp(offset, 0.0f, max_scroll());
    if (clamped == scroll_offset) return false;
    scroll_offset = clamped;
    return true;
  }

  ViewState view_state(const TextEditModel& edit) const {
    return {edit.caret(), edit.anchor(), caret_side, scroll_offset};
  }

  bool view_state_equal(const ViewState& a, const ViewState& b) const {
    return a.caret == b.caret && a.anchor == b.anchor &&
           a.caret_side == b.caret_side && a.scroll == b.scroll;
  }

  static void mix_hash(uint64_t& h, uint64_t value) {
    h ^= value;
    h *= 1099511628211ull;
  }

  static void mix_float(uint64_t& h, float value) {
    mix_hash(h, std::bit_cast<uint32_t>(value));
  }

  uint64_t compute_line_layout_value(float width) const {
    uint64_t h = 1469598103934665603ull;
    mix_float(h, width);
    mix_hash(h, static_cast<uint64_t>(tab_width));
    mix_float(h, base_font.size);
    mix_hash(h, base_font.bold ? 1u : 0u);
    mix_hash(h, base_font.monospace ? 1u : 0u);
    mix_hash(h, base_font.italic ? 1u : 0u);
    mix_hash(h, base_font.family.id());
    mix_hash(h, text_revision);
    if (paragraphs.empty()) {
      const float lh = ui_line_height(base_font);
      mix_hash(h, 1);
      mix_hash(h, 1);
      mix_float(h, lh);
      mix_hash(h, 0);
      mix_hash(h, 0);
      mix_hash(h, 0);
      mix_float(h, 0.0f);
      mix_float(h, lh);
      mix_float(h, lh);
      mix_hash(h, 1);
      mix_float(h, 0.0f);
      mix_float(h, lh);
      return h;
    }
    mix_hash(h, static_cast<uint64_t>(paragraphs.size()));
    mix_hash(h, static_cast<uint64_t>(lines.size()));
    mix_float(h, content_height);
    for (const Paragraph& p : paragraphs) {
      mix_hash(h, static_cast<uint64_t>(p.byte_start));
      mix_hash(h, static_cast<uint64_t>(p.byte_len));
      mix_hash(h, static_cast<uint64_t>(p.break_len));
      const auto& layout_lines = p.layout.lines();
      const float full = p.layout.height();
      const float first =
          layout_lines.empty() ? ui_line_height(base_font)
                               : layout_lines[0].height;
      mix_float(h, p.layout_top);
      mix_float(h, full);
      mix_float(h, first);
      mix_hash(h, static_cast<uint64_t>(layout_lines.size()));
    }
    for (const VisualLine& line : lines) {
      mix_float(h, line.y);
      mix_float(h, line.height);
    }
    return h;
  }

  uint64_t current_line_layout_value(float fallback_width) const {
    if (line_layout_valid) return line_layout_value;
    const float width =
        layout_width > 0.0f ? layout_width : std::max(1.0f, fallback_width);
    line_layout_value = compute_line_layout_value(width);
    line_layout_valid = true;
    return line_layout_value;
  }
};

// Coalesces nested public/event calls so callbacks run once at the end of the
// outermost operation; callbacks that remove the field stop the operation.
struct TextArea::Operation {
  explicit Operation(TextArea& a) : area(a), alive(a.impl_->alive) {
    ++a.impl_->operation_depth;
  }

  ~Operation() {
    if (!*alive) return;
    Impl& impl = *area.impl_;
    --impl.operation_depth;
    if (impl.operation_depth == 0) area.finish_operation();
  }

  Operation(const Operation&) = delete;
  Operation& operator=(const Operation&) = delete;

  TextArea& area;
  std::shared_ptr<bool> alive;
};

bool TextArea::has_pending_notifications() const {
  const Impl& impl = *impl_;
  const float actual_w = std::max(1.0f, size().w - 2.0f * kPadX);
  if (on_line_layout_changed_) {
    if (!impl.has_last_line) return true;
    const float layout_w =
        impl.layout_width > 0.0f ? impl.layout_width : actual_w;
    if (layout_w == actual_w &&
        impl.current_line_layout_value(actual_w) != impl.last_line_value) {
      return true;
    }
  }
  if (on_caret_scroll_changed_) {
    if (!impl.has_last_view ||
        !impl.view_state_equal(impl.view_state(edit_), impl.last_view)) {
      return true;
    }
  }
  return false;
}

void TextArea::schedule_pending_dispatch() {
  Impl& impl = *impl_;
  if (!has_pending_notifications()) return;
  ++impl.notification_serial;
  if (impl.notification_posted) return;
  impl.notification_posted = true;
  const auto alive = impl.alive;
  TextArea* self = this;
  post_to_ui([self, alive] {
    if (!*alive) return;
    Impl& impl = *self->impl_;
    impl.notification_posted = false;
    if (impl.frame_depth > 0) {
      self->schedule_pending_dispatch();
      return;
    }
    self->dispatch_notifications();
  });
}

void TextArea::after_frame() {
  Impl& impl = *impl_;
  if (impl.operation_depth > 0) return;
  if (!on_line_layout_changed_ && !on_caret_scroll_changed_) return;
  const float actual_w = std::max(1.0f, size().w - 2.0f * kPadX);
  const float layout_w =
      impl.layout_width > 0.0f ? impl.layout_width : actual_w;
  if (layout_w != actual_w) return;
  if (has_pending_notifications()) schedule_pending_dispatch();
}

void TextArea::finish_operation() {
  Impl& impl = *impl_;
  if (impl.frame_depth > 0) {
    if (has_pending_notifications()) schedule_pending_dispatch();
    return;
  }
  dispatch_notifications();
}

void TextArea::dispatch_notifications() {
  Impl& impl = *impl_;
  if (impl.frame_depth > 0) {
    schedule_pending_dispatch();
    return;
  }
  if (impl.dispatching) {
    impl.dispatch_requested = true;
    return;
  }
  if (!on_line_layout_changed_ && !on_caret_scroll_changed_) return;
  const auto alive = impl.alive;
  impl.dispatching = true;
  for (;;) {
    if (!*alive) return;
    Impl& cur = *impl_;
    cur.dispatch_requested = false;
    const float actual_w = std::max(1.0f, size().w - 2.0f * kPadX);
    bool restart = false;
    bool defer = false;

    if (on_line_layout_changed_) {
      const float layout_w =
          cur.layout_width > 0.0f ? cur.layout_width : actual_w;
      // Height probes at another width are not settled layout changes.
      if (layout_w == actual_w) {
        const uint64_t now = cur.current_line_layout_value(actual_w);
        if (!cur.has_last_line) {
          cur.last_line_value = now;
          cur.has_last_line = true;
        } else if (now != cur.last_line_value) {
          cur.last_line_value = now;
          const uint64_t serial = cur.notification_serial;
          const auto cb = on_line_layout_changed_;
          cb();
          if (!*alive) return;
          if (cur.notification_serial != serial)
            defer = true;
          else if (cur.dispatch_requested)
            restart = true;
        }
      }
    } else {
      cur.has_last_line = false;
    }
    if (defer) break;
    if (restart) continue;
    if (!*alive) return;

    if (on_caret_scroll_changed_) {
      const Impl::ViewState now = cur.view_state(edit_);
      if (!cur.has_last_view) {
        cur.last_view = now;
        cur.has_last_view = true;
      } else if (!cur.view_state_equal(now, cur.last_view)) {
        cur.last_view = now;
        const uint64_t serial = cur.notification_serial;
        const auto cb = on_caret_scroll_changed_;
        cb();
        if (!*alive) return;
        if (cur.notification_serial != serial)
          defer = true;
        else if (cur.dispatch_requested)
          restart = true;
      }
    } else {
      cur.has_last_view = false;
    }
    if (defer) break;
    if (restart) continue;
    if (cur.dispatch_requested) continue;
    break;
  }
  if (!*alive) return;
  Impl& cur = *impl_;
  if (!on_line_layout_changed_) cur.has_last_line = false;
  if (!on_caret_scroll_changed_) cur.has_last_view = false;
  cur.dispatching = false;
}

TextArea::TextArea() : clipboard_(&Clipboard::instance()), impl_(new Impl) {}

TextArea::~TextArea() {
  if (blink_timer_) cancel_timer(blink_timer_);
}

FontSpec TextArea::base_font() const { return impl_->base_font; }

std::optional<Color> TextArea::base_color() const {
  return impl_->base_color;
}

void TextArea::set_base_style(FontSpec font, std::optional<Color> color) {
  if (!std::isfinite(font.size) || font.size <= 0.0f) return;
  Impl& impl = *impl_;
  const bool font_changed = !font_equal(font, impl.base_font);
  if (!font_changed && color == impl.base_color) return;
  if (!font_changed) {
    impl.base_color = color;
    invalidate();
    return;
  }
  relayout_keeping_view([&] {
    impl.base_font = font;
    impl.base_color = color;
  });
}

void TextArea::set_tab_width(int width) {
  if (width < 1) return;
  Impl& impl = *impl_;
  if (width == impl.tab_width) return;
  relayout_keeping_view([&] { impl.tab_width = width; });
}

int TextArea::tab_width() const { return impl_->tab_width; }

void TextArea::relayout_keeping_view(
    const std::function<void()>& mutate) {
  Operation op(*this);
  Impl& impl = *impl_;

  const Size s = size();
  const float content_w = std::max(1.0f, s.w - 2.0f * kPadX);
  impl.view_height = s.h;
  impl.last_view_width = s.w;
  impl.last_view_height = s.h;
  impl.ensure_width(edit_.text(), content_w);
  if (impl.lines_dirty) impl.rebuild_lines();

  const float viewport = std::max(0.0f, s.h - 2.0f * kPadY);
  bool caret_was_visible = false;
  if (!impl.paragraphs.empty() && !impl.lines.empty()) {
    const Impl::CaretGeometry caret =
        impl.composition_active
            ? impl.composition_caret_geometry(composition_.caret)
            : impl.caret_geometry(edit_.caret(), impl.caret_side);
    caret_was_visible = caret.content_y >= impl.scroll_offset &&
                        caret.content_y + caret.height <=
                            impl.scroll_offset + viewport;
  }

  struct ScrollAnchor {
    bool valid = false;
    size_t paragraph = 0;
    size_t byte = 0;
    float offset = 0;
  };
  ScrollAnchor anchor;
  if (!caret_was_visible && !impl.lines.empty()) {
    const float visible_top = impl.scroll_offset - kPadY;
    size_t line_index = 0;
    if (visible_top > 0.0f) {
      size_t lo = 0;
      size_t hi = impl.lines.size();
      while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (impl.lines[mid].y + impl.lines[mid].height <= visible_top)
          lo = mid + 1;
        else
          hi = mid;
      }
      line_index = std::min(lo, impl.lines.size() - 1);
    }
    const Impl::VisualLine& line = impl.lines[line_index];
    anchor.valid = true;
    anchor.paragraph = line.paragraph;
    anchor.byte = line.byte_start;
    anchor.offset = visible_top - line.y;
  }

  const auto height_now = [&] {
    const size_t visual = std::max<size_t>(1, impl.lines.size());
    const int lines = static_cast<int>(std::clamp<size_t>(
        visual, static_cast<size_t>(min_lines_),
        static_cast<size_t>(max_lines_)));
    return static_cast<float>(lines) * impl.line_height() + 2.0f * kPadY;
  };
  View* pv = parent();
  const float old_height = pv ? height_now() : 0.0f;

  mutate();
  impl.invalidate_all_layouts();
  impl.ensure_width(edit_.text(), content_w);
  impl.has_desired_x = false;
  impl.caret_side = 0;
  impl.follow_caret_pending = false;
  const float new_height = pv ? height_now() : 0.0f;

  const auto anchor_scroll = [&]() -> float {
    if (!anchor.valid || anchor.paragraph >= impl.paragraphs.size())
      return impl.scroll_offset;
    const Impl::Paragraph& p = impl.paragraphs[anchor.paragraph];
    const size_t local_byte =
        anchor.byte > p.byte_start
            ? std::min(anchor.byte - p.byte_start, p.byte_len)
            : 0;
    const uint32_t glyph = impl.glyph_for_local_byte(p, local_byte);
    const size_t local_line = line_for_glyph(p.layout, glyph);
    const float line_y = p.layout_top + p.layout.lines()[local_line].y;
    const float line_h = p.layout.lines()[local_line].height;
    float offset = anchor.offset;
    if (offset > line_h) offset = std::max(0.0f, line_h - 1.0f);
    return line_y + offset + kPadY;
  };

  if (caret_was_visible)
    scroll_to_caret();
  else if (anchor.valid)
    impl.set_scroll(anchor_scroll());
  else
    impl.set_scroll(impl.scroll_offset);

  if (pv && std::fabs(new_height - old_height) > 0.01f) pv->layout();
  invalidate();
}

void TextArea::set_text(std::string text) {
  Operation op(*this);
  const std::string normalized = normalize_newlines(text);
  const bool changed = edit_.text() != normalized;
  edit_.set_text(normalized);
  if (changed) ++impl_->text_revision;
  impl_->scroll_offset = 0;
  if (RootView* r = root()) r->reset_click_count(this);
  impl_->has_desired_x = false;
  impl_->caret_side = 0;
  layout_changed();
  scroll_to_caret();
  if (changed) a11y::notify(*this, a11y::Change::Value | a11y::Change::Text);
  invalidate();
}

const std::string& TextArea::text() const { return edit_.text(); }

void TextArea::set_placeholder(std::string text) {
  const std::string old_name = a11y_name();
  placeholder_ = std::move(text);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
  if (edit_.text().empty()) invalidate();
}

void TextArea::set_accessible_name(std::string name) {
  if (accessible_name_ == name) return;
  const std::string old_name = a11y_name();
  accessible_name_ = std::move(name);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
}

void TextArea::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  Operation op(*this);
  enabled_ = enabled;
  if (!enabled_) {
    impl_->dragging = false;
    if (focused_) ime_composition_cancel();
  }
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void TextArea::set_min_lines(int lines) {
  Operation op(*this);
  const float before = preferred_height_for_width(size().w);
  min_lines_ = std::max(1, lines);
  if (max_lines_ < min_lines_) max_lines_ = min_lines_;
  const float after = preferred_height_for_width(size().w);
  if (parent() && std::fabs(after - before) > 0.01f) parent()->layout();
  invalidate();
}

void TextArea::set_max_lines(int lines) {
  Operation op(*this);
  const float before = preferred_height_for_width(size().w);
  max_lines_ = std::max(1, lines);
  if (min_lines_ > max_lines_) min_lines_ = max_lines_;
  const float after = preferred_height_for_width(size().w);
  if (parent() && std::fabs(after - before) > 0.01f) parent()->layout();
  invalidate();
}

void TextArea::set_on_changed(std::function<void(const std::string&)> cb) {
  on_changed_ = std::move(cb);
}

void TextArea::set_on_caret_scroll_changed(std::function<void()> cb) {
  const bool had = static_cast<bool>(on_caret_scroll_changed_);
  on_caret_scroll_changed_ = std::move(cb);
  if (on_caret_scroll_changed_ && !had) {
    impl_->last_view = impl_->view_state(edit_);
    impl_->has_last_view = true;
  } else if (!on_caret_scroll_changed_) {
    impl_->has_last_view = false;
  }
}

void TextArea::set_on_line_layout_changed(std::function<void()> cb) {
  const bool had = static_cast<bool>(on_line_layout_changed_);
  on_line_layout_changed_ = std::move(cb);
  if (on_line_layout_changed_ && !had) {
    const float actual_w = std::max(1.0f, size().w - 2.0f * kPadX);
    impl_->last_line_value = impl_->current_line_layout_value(actual_w);
    impl_->has_last_line = true;
  } else if (!on_line_layout_changed_) {
    impl_->has_last_line = false;
  }
}

void TextArea::set_on_submit(std::function<void(const std::string&)> cb) {
  on_submit_ = std::move(cb);
}

TextArea::Range TextArea::selection() const {
  const TextEditModel::Range r = edit_.selection();
  return {r.begin, r.end};
}

size_t TextArea::caret() const { return edit_.caret(); }

void TextArea::select_all() {
  Operation op(*this);
  edit_.select_all();
  impl_->caret_side = 0;
  impl_->follow_caret_pending = true;
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextArea::set_highlights(std::vector<Range> ranges, int current) {
  bool has_current = false;
  size_t current_begin = 0, current_end = 0;
  auto normal = ui_detail::normalize_highlights<size_t>(
      ranges, current, edit_.text().size(), &has_current, &current_begin,
      &current_end);
  const bool same_current =
      has_current == impl_->has_current_highlight &&
      (!has_current || (current_begin == impl_->current_highlight_begin &&
                        current_end == impl_->current_highlight_end));
  if (normal == impl_->highlight_ranges && same_current) return;
  impl_->highlight_ranges = std::move(normal);
  impl_->has_current_highlight = has_current;
  impl_->current_highlight_begin = current_begin;
  impl_->current_highlight_end = current_end;
  invalidate();
}

void TextArea::clear_highlights() {
  if (impl_->clear_highlights_state()) invalidate();
}

size_t TextArea::highlight_range_visits() const {
  return impl_->highlight_range_visits;
}

size_t TextArea::highlight_cluster_measures() const {
  return impl_->highlight_cluster_measures;
}

void TextArea::reset_highlight_counters() {
  impl_->highlight_range_visits = 0;
  impl_->highlight_cluster_measures = 0;
}

bool TextArea::can_undo() const { return edit_.can_undo(); }
bool TextArea::can_redo() const { return edit_.can_redo(); }

void TextArea::undo() {
  Operation op(*this);
  if (!edit_.undo()) return;
  ++impl_->text_revision;
  impl_->has_desired_x = false;
  impl_->caret_side = 0;
  layout_changed();
  scroll_to_caret();
  changed();
}

void TextArea::redo() {
  Operation op(*this);
  if (!edit_.redo()) return;
  ++impl_->text_revision;
  impl_->has_desired_x = false;
  impl_->caret_side = 0;
  layout_changed();
  scroll_to_caret();
  changed();
}

float TextArea::scroll_offset() const { return impl_->scroll_offset; }

std::vector<TextArea::LogicalLine> TextArea::visible_lines() const {
  auto* self = const_cast<TextArea*>(this);
  const Impl& impl = *self->impl_;
  if (impl.paragraphs.empty() && self->edit_.text().empty()) {
    const float field_h = size().h;
    if (field_h <= 0.0f) return {};
    const float lh = ui_line_height(impl.base_font);
    const float top = kPadY - impl.scroll_offset;
    if (top + lh <= 0.0f || top >= field_h) return {};
    return {{0, 0, top, lh, lh}};
  }
  const float actual_w = std::max(1.0f, size().w - 2.0f * kPadX);
  self->impl_->ensure_width(self->edit_.text(), actual_w);
  const Impl& current = *self->impl_;
  if (current.paragraphs.empty()) return {};
  const float field_h = size().h;
  if (field_h <= 0.0f) return {};
  const float visible_top = current.scroll_offset - kPadY;
  const float visible_bottom = visible_top + field_h;
  // Binary search the first logical line ending below the viewport top.
  size_t lo = 0;
  size_t hi = current.paragraphs.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    const Impl::Paragraph& p = current.paragraphs[mid];
    if (p.layout_top + p.layout.height() <= visible_top)
      lo = mid + 1;
    else
      hi = mid;
  }
  std::vector<LogicalLine> out;
  for (size_t i = lo; i < current.paragraphs.size(); ++i) {
    const Impl::Paragraph& p = current.paragraphs[i];
    if (p.layout_top >= visible_bottom) break;
    const auto& rows = p.layout.lines();
    LogicalLine line;
    line.index = i;
    line.byte_offset = p.byte_start;
    line.top = kPadY + p.layout_top - current.scroll_offset;
    line.height = p.layout.height();
    line.first_row_height =
        rows.empty() ? ui_line_height(current.base_font) : rows[0].height;
    out.push_back(line);
  }
  return out;
}

size_t TextArea::logical_line_count() const {
  const Impl& impl = *impl_;
  if (impl.paragraphs.empty()) return 1;
  return impl.paragraphs.size();
}

size_t TextArea::logical_line_at(size_t byte_offset) const {
  const Impl& impl = *impl_;
  if (impl.paragraphs.empty()) return 0;
  size_t lo = 0;
  size_t hi = impl.paragraphs.size();
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (impl.paragraphs[mid].byte_start <= byte_offset)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == 0) return 0;
  return std::min(lo - 1, impl.paragraphs.size() - 1);
}

void TextArea::scroll_to_line(size_t index) {
  Operation op(*this);
  Impl& impl = *impl_;
  impl.view_height = size().h;
  const float content_w = std::max(1.0f, size().w - 2.0f * kPadX);
  impl.ensure_width(edit_.text(), content_w);
  if (impl.paragraphs.empty()) return;
  const size_t target =
      std::min(index, impl.paragraphs.size() - 1);
  const float offset = impl.paragraphs[target].layout_top;
  impl.follow_caret_pending = false;
  if (impl.set_scroll(offset)) invalidate();
}

size_t TextArea::line_layouts() const { return impl_->line_layouts; }
size_t TextArea::layout_bytes() const { return impl_->layout_bytes; }
void TextArea::reset_layout_counters() {
  impl_->line_layouts = 0;
  impl_->layout_bytes = 0;
}
size_t TextArea::scan_steps() const { return edit_.scan_steps(); }
void TextArea::reset_scan_steps() { edit_.reset_scan_steps(); }

float TextArea::preferred_height_for_width(float width) const {
  auto* self = const_cast<TextArea*>(this);
  ++self->impl_->frame_depth;
  const float content_w = std::max(1.0f, width - 2.0f * kPadX);
  self->impl_->ensure_width(self->edit_.text(), content_w);
  const size_t visual_lines = std::max<size_t>(1, self->impl_->lines.size());
  const int lines = static_cast<int>(
      std::clamp<size_t>(visual_lines, static_cast<size_t>(self->min_lines_),
                         static_cast<size_t>(self->max_lines_)));
  const float result = static_cast<float>(lines) * self->impl_->line_height() +
                       2.0f * kPadY;
  if (--self->impl_->frame_depth == 0) self->after_frame();
  return result;
}

void TextArea::layout() {
  ++impl_->frame_depth;
  const Size s = size();
  const bool size_changed =
      s.w != impl_->last_view_width || s.h != impl_->last_view_height;
  impl_->last_view_width = s.w;
  impl_->last_view_height = s.h;
  impl_->view_height = s.h;
  const float content_w = std::max(1.0f, s.w - 2.0f * kPadX);
  impl_->ensure_width(edit_.text(), content_w);
  impl_->set_scroll(impl_->scroll_offset);
  if (size_changed || impl_->follow_caret_pending) scroll_to_caret();
  View::layout();
  if (--impl_->frame_depth == 0) after_frame();
}

void TextArea::on_focus() {
  focused_ = true;
  caret_visible_ = true;
  if (edit_.text().empty()) edit_.set_selection(0, 0);
  if (blink_timer_) cancel_timer(blink_timer_);
  blink_timer_ = set_timer(
      std::chrono::milliseconds(kBlinkMs),
      [this] {
        caret_visible_ = !caret_visible_;
        invalidate();
      },
      true);
}

void TextArea::on_blur() {
  focused_ = false;
  impl_->dragging = false;
  if (RootView* r = root()) r->reset_click_count(this);
  impl_->has_desired_x = false;
  if (blink_timer_) {
    cancel_timer(blink_timer_);
    blink_timer_ = 0;
  }
  caret_visible_ = true;
  ime_composition_cancel();
}

void TextArea::reset_blink() {
  if (!caret_visible_) {
    caret_visible_ = true;
    invalidate();
  }
}

void TextArea::ime_composition_begin() {
  Operation op(*this);
  composing_ = true;
  composition_ = {};
  const float content_w = std::max(1.0f, size().w - 2.0f * kPadX);
  impl_->view_height = size().h;
  impl_->ensure_width(edit_.text(), content_w);
  impl_->set_composition(edit_.caret(), true, "");
  impl_->set_scroll(impl_->scroll_offset);
  impl_->follow_caret_pending = true;
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextArea::ime_composition_update(const IMEComposition& comp) {
  Operation op(*this);
  const auto height_now = [&] {
    const size_t visual_lines = std::max<size_t>(1, impl_->lines.size());
    const int lines = static_cast<int>(std::clamp<size_t>(
        visual_lines, static_cast<size_t>(min_lines_),
        static_cast<size_t>(max_lines_)));
    return static_cast<float>(lines) * impl_->line_height() + 2.0f * kPadY;
  };
  const bool has_parent = parent() != nullptr;
  const float old_height = has_parent ? height_now() : 0.0f;
  composition_ = comp;
  composing_ = true;
  const float content_w = std::max(1.0f, size().w - 2.0f * kPadX);
  impl_->view_height = size().h;
  impl_->ensure_width(edit_.text(), content_w);
  impl_->set_composition(edit_.caret(), true, comp.text);
  impl_->set_scroll(impl_->scroll_offset);
  impl_->follow_caret_pending = true;
  scroll_to_caret();
  if (has_parent && std::fabs(height_now() - old_height) > 0.01f)
    parent()->layout();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextArea::ime_composition_commit(std::string_view utf8) {
  Operation op(*this);
  composing_ = false;
  composition_ = {};
  impl_->clear_composition();
  impl_->set_scroll(impl_->scroll_offset);
  invalidate();
  insert_typed(utf8, false);
}

void TextArea::ime_composition_cancel() {
  if (!composing_ && !impl_->composition_active) return;
  Operation op(*this);
  composing_ = false;
  composition_ = {};
  impl_->clear_composition();
  impl_->set_scroll(impl_->scroll_offset);
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

Rect TextArea::caret_rect_at(size_t byte_offset,
                             bool composing_offset) const {
  auto* self = const_cast<TextArea*>(this);
  const std::string& text = self->edit_.text();
  const float content_w = std::max(1.0f, size().w - 2.0f * kPadX);
  self->impl_->view_height = size().h;
  self->impl_->ensure_width(text, content_w);
  Impl::CaretGeometry geom;
  if (self->composing_ && self->impl_->composition_active) {
    const size_t insert_bytes =
        composing_offset
            ? std::min(byte_offset, self->composition_.text.size())
            : std::min(self->composition_.caret,
                       self->composition_.text.size());
    geom = self->impl_->composition_caret_geometry(insert_bytes);
  } else {
    geom = self->impl_->caret_geometry(self->edit_.caret(),
                                       self->impl_->caret_side);
  }
  const Point p = point_to_root(
      {kPadX + geom.x, kPadY + geom.content_y - self->impl_->scroll_offset});
  return Rect{p.x, p.y, 1, geom.height};
}

Rect TextArea::ime_caret_rect() const {
  return caret_rect_at(composition_.caret, false);
}

Rect TextArea::ime_rect_at(size_t offset) const {
  if (!composing_) return ime_caret_rect();
  return caret_rect_at(offset, true);
}

void TextArea::move_to(size_t pos, bool selecting, int side) {
  edit_.set_caret(pos, selecting);
  impl_->caret_side = side;
  impl_->follow_caret_pending = true;
  scroll_to_caret();
  invalidate();
}

bool TextArea::handle_vertical(int direction, bool selecting) {
  const std::string& text = edit_.text();
  impl_->view_height = size().h;
  impl_->ensure_width(text, std::max(1.0f, size().w - 2.0f * kPadX));
  if (impl_->lines.empty()) return true;
  const Impl::CaretGeometry geom =
      impl_->caret_geometry(edit_.caret(), impl_->caret_side);
  if (!impl_->has_desired_x) {
    impl_->desired_x = geom.x;
    impl_->has_desired_x = true;
  }
  const size_t line_count = impl_->lines.size();
  const size_t current = std::min(geom.visual_line, line_count - 1);
  size_t target = current;
  if (direction < 0) {
    if (current == 0) {
      move_to(0, selecting, 0);
      return true;
    }
    target = current - 1;
  } else {
    if (current + 1 >= line_count) {
      move_to(text.size(), selecting, 0);
      return true;
    }
    target = current + 1;
  }
  const Impl::CaretPosition hit =
      impl_->byte_at_line_x(target, impl_->desired_x);
  move_to(hit.byte, selecting, hit.side);
  return true;
}

bool TextArea::handle_page(int direction, bool selecting) {
  const std::string& text = edit_.text();
  impl_->view_height = size().h;
  impl_->ensure_width(text, std::max(1.0f, size().w - 2.0f * kPadX));
  if (impl_->lines.empty()) return true;
  const Impl::CaretGeometry geom =
      impl_->caret_geometry(edit_.caret(), impl_->caret_side);
  if (!impl_->has_desired_x) {
    impl_->desired_x = geom.x;
    impl_->has_desired_x = true;
  }
  const float line_h = std::max(1.0f, impl_->line_height());
  const float viewport = std::max(1.0f, size().h - 2.0f * kPadY);
  const int page_lines =
      std::max(1, static_cast<int>(std::floor(viewport / line_h)));
  const ptrdiff_t current = static_cast<ptrdiff_t>(geom.visual_line);
  ptrdiff_t target = current + static_cast<ptrdiff_t>(direction) * page_lines;
  if (target < 0) {
    move_to(0, selecting, 0);
    return true;
  }
  if (target >= static_cast<ptrdiff_t>(impl_->lines.size())) {
    move_to(text.size(), selecting, 0);
    return true;
  }
  const Impl::CaretPosition hit =
      impl_->byte_at_line_x(static_cast<size_t>(target), impl_->desired_x);
  move_to(hit.byte, selecting, hit.side);
  return true;
}

size_t TextArea::index_at(const Point& pos) {
  impl_->view_height = size().h;
  impl_->ensure_width(edit_.text(), std::max(1.0f, size().w - 2.0f * kPadX));
  return impl_->byte_at(pos.x, pos.y).byte;
}

bool TextArea::on_mouse(const MouseEvent& e) {
  if (!enabled_) return false;
  Operation op(*this);
  impl_->view_height = size().h;
  if (e.kind == MouseKind::Wheel) {
    const float before = impl_->scroll_offset;
    impl_->set_scroll(impl_->scroll_offset - e.wheel_delta * kWheelLinePx);
    if (impl_->scroll_offset != before) {
      impl_->has_desired_x = false;
      invalidate();
      return true;
    }
    return e.wheel_delta > 0 ? before > 0
                             : before < impl_->max_scroll();
  }
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    if (impl_->composition_active) ime_composition_cancel();
    reset_blink();
    const int click_count = std::max(1, e.click_count);
    impl_->has_desired_x = false;
    impl_->ensure_width(edit_.text(),
                        std::max(1.0f, size().w - 2.0f * kPadX));
    const Impl::CaretPosition hit = impl_->byte_at(e.pos.x, e.pos.y);
    if (click_count == 2) {
      const TextEditModel::Range word = edit_.word_range(hit.byte);
      edit_.set_selection(word.begin, word.end);
      impl_->caret_side = 0;
      impl_->dragging = false;
      impl_->follow_caret_pending = true;
      scroll_to_caret();
      invalidate();
      return true;
    }
    if (click_count >= 3) {
      const size_t li = impl_->line_at_y(e.pos.y - kPadY + impl_->scroll_offset);
      if (!impl_->lines.empty()) {
        const Impl::VisualLine& vl = impl_->lines[li];
        edit_.set_selection(vl.byte_start, vl.byte_end);
      } else {
        edit_.set_selection(0, 0);
      }
      impl_->caret_side = 0;
      impl_->dragging = false;
      impl_->follow_caret_pending = true;
      scroll_to_caret();
      invalidate();
      return true;
    }
    edit_.set_selection(hit.byte, hit.byte);
    impl_->caret_side = hit.side;
    impl_->dragging = true;
    impl_->follow_caret_pending = true;
    scroll_to_caret();
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Move) {
    if (!impl_->dragging) return true;
    impl_->has_desired_x = false;
    const float top_edge = kPadY;
    const float bottom_edge = size().h - kPadY;
    float overshoot = 0;
    if (e.pos.y < top_edge)
      overshoot = e.pos.y - top_edge;
    else if (e.pos.y > bottom_edge)
      overshoot = e.pos.y - bottom_edge;
    const float max_step = impl_->line_height() * 5.0f;
    if (overshoot != 0) {
      overshoot = std::clamp(overshoot, -max_step, max_step);
      impl_->set_scroll(impl_->scroll_offset + overshoot);
      const float clamped_y = std::clamp(e.pos.y, top_edge, bottom_edge);
      const Impl::CaretPosition pos =
          impl_->byte_at(e.pos.x, clamped_y);
      edit_.set_caret(pos.byte, true);
      impl_->caret_side = pos.side;
    } else {
      impl_->ensure_width(edit_.text(),
                          std::max(1.0f, size().w - 2.0f * kPadX));
      const Impl::CaretPosition pos =
          impl_->byte_at(e.pos.x, e.pos.y);
      edit_.set_caret(pos.byte, true);
      impl_->caret_side = pos.side;
      impl_->follow_caret_pending = true;
      scroll_to_caret();
    }
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up) {
    impl_->dragging = false;
    return true;
  }
  return false;
}

bool TextArea::on_key(const KeyEvent& e) {
  if (!enabled_) return false;
  if (key_hook_) {
    const auto alive = impl_->alive;
    const auto hook = key_hook_;
    if (hook(e)) return true;
    if (!*alive) return true;
  }
  reset_blink();
  if (e.kind == KeyKind::Down && e.vk == kKeyEnter) {
    const bool submit = submit_on_enter_ ? !e.shift : e.shift;
    if (submit) {
      if (on_submit_) {
        const auto cb = on_submit_;
        const std::string submitted = edit_.text();
        cb(submitted);
      }
      return true;
    }
  }
  Operation op(*this);
  if (e.kind == KeyKind::Char) {
    if (e.ch >= 0x20 && e.ch != 0x7F && !e.ctrl && !e.accel) {
      std::string tmp;
      text::utf8::append_cp(tmp, e.ch);
      insert_typed(tmp, true);
    }
    return true;
  }
  if (e.kind != KeyKind::Down) return true;

  if (e.accel && !e.alt) {
    switch (e.vk) {
      case 'A': select_all(); return true;
      case 'C': copy_selection(); return true;
      case 'X': cut_selection(); return true;
      case 'V': paste(); return true;
      case 'Z':
        if (e.shift)
          redo();
        else
          undo();
        return true;
      case 'Y': redo(); return true;
      default: break;
    }
  }

  switch (e.vk) {
    case kKeyBackspace:
      if (edit_.backspace()) {
        ++impl_->text_revision;
        impl_->has_desired_x = false;
        layout_changed();
        scroll_to_caret();
        changed();
      }
      return true;
    case kKeyDelete:
      if (edit_.delete_forward()) {
        ++impl_->text_revision;
        impl_->has_desired_x = false;
        layout_changed();
        scroll_to_caret();
        changed();
      }
      return true;
    case kKeyLeft: {
      const Range sel = selection();
      if (sel.begin != sel.end && !e.shift) {
        move_to(sel.begin, false);
      } else if (e.ctrl || e.alt) {
        move_to(edit_.prev_word(edit_.caret()), e.shift);
      } else if (e.accel) {
        move_to(edit_.line_start(edit_.caret()), e.shift);
      } else {
        move_to(edit_.prev_grapheme(edit_.caret()), e.shift);
      }
      impl_->has_desired_x = false;
      return true;
    }
    case kKeyRight: {
      const Range sel = selection();
      if (sel.begin != sel.end && !e.shift) {
        move_to(sel.end, false);
      } else if (e.ctrl || e.alt) {
        move_to(edit_.next_word(edit_.caret()), e.shift);
      } else if (e.accel) {
        move_to(edit_.line_end(edit_.caret()), e.shift);
      } else {
        move_to(edit_.next_grapheme(edit_.caret()), e.shift);
      }
      impl_->has_desired_x = false;
      return true;
    }
    case kKeyUp:
      if (e.accel && !e.ctrl) {
        move_to(0, e.shift, 0);
        impl_->has_desired_x = false;
        return true;
      }
      return handle_vertical(-1, e.shift);
    case kKeyDown:
      if (e.accel && !e.ctrl) {
        move_to(edit_.text().size(), e.shift, 0);
        impl_->has_desired_x = false;
        return true;
      }
      return handle_vertical(1, e.shift);
    case kKeyHome: {
      impl_->has_desired_x = false;
      size_t pos;
      if (e.accel || e.ctrl) {
        pos = 0;
      } else {
        impl_->ensure_width(edit_.text(),
                            std::max(1.0f, size().w - 2.0f * kPadX));
        const Impl::CaretGeometry geom =
            impl_->caret_geometry(edit_.caret(), impl_->caret_side);
        pos = geom.visual_line < impl_->lines.size()
                  ? impl_->lines[geom.visual_line].byte_start
                  : 0;
      }
      move_to(pos, e.shift, 0);
      return true;
    }
    case kKeyEnd: {
      impl_->has_desired_x = false;
      size_t pos;
      int side = 0;
      if (e.accel || e.ctrl) {
        pos = edit_.text().size();
      } else {
        impl_->ensure_width(edit_.text(),
                            std::max(1.0f, size().w - 2.0f * kPadX));
        const Impl::CaretGeometry geom =
            impl_->caret_geometry(edit_.caret(), impl_->caret_side);
        if (geom.visual_line < impl_->lines.size()) {
          pos = impl_->lines[geom.visual_line].byte_end;
          if (impl_->soft_wrap_after_visual(geom.visual_line)) side = -1;
        } else {
          pos = edit_.text().size();
        }
      }
      move_to(pos, e.shift, side);
      return true;
    }
    case kKeyPageUp:
      return handle_page(-1, e.shift);
    case kKeyPageDown:
      return handle_page(1, e.shift);
    case kKeyEnter: {
      impl_->has_desired_x = false;
      if (edit_.insert_text("\n", false)) {
        ++impl_->text_revision;
        layout_changed();
        scroll_to_caret();
        changed();
      }
      return true;
    }
    case kKeyEscape:
    case kKeyTab:
      return false;
    default:
      return false;
  }
}

void TextArea::on_paint(Canvas& canvas) {
  ++impl_->frame_depth;
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  impl_->view_height = s.h;
  widget_style::paint_sunken_field(canvas, {0, 0, s.w, s.h}, focused_,
                                   enabled_);
  const Color text_color =
      enabled_ ? (impl_->base_color ? *impl_->base_color : theme.text)
               : theme.text_disabled;
  const Color placeholder_color =
      enabled_ ? theme.text_dim : theme.text_disabled;
  const float content_w = std::max(1.0f, s.w - 2.0f * kPadX);
  impl_->ensure_width(edit_.text(), content_w);

  Rect content{1, 1, std::max(0.0f, s.w - 2), std::max(0.0f, s.h - 2)};
  canvas.push_clip(content);

  if (edit_.text().empty() && !composing_) {
    if (!placeholder_.empty()) {
      const float baseline = kPadY + impl_->line_height() * 0.8f;
      if (placeholder_.find('\t') == std::string::npos) {
        canvas.draw_text(placeholder_, {kPadX, baseline}, impl_->base_font,
                         placeholder_color);
      } else {
        text::Layout placeholder_layout;
        placeholder_layout.set_base_style(impl_->base_font, placeholder_color);
        placeholder_layout.set_runs(
            {{placeholder_,
              {impl_->base_font, placeholder_color, false, {}, std::nullopt,
               false}}});
        placeholder_layout.set_tab_width(impl_->tab_width);
        placeholder_layout.layout(1.0e9f);
        placeholder_layout.draw(
            canvas, {kPadX, baseline - placeholder_layout.height() * 0.8f});
      }
    }
  } else {
    const Range sel = selection();
    const bool show_selection = enabled_ && focused_ &&
                                sel.begin != sel.end &&
                                !impl_->composition_active;
    const float visible_top = impl_->scroll_offset - kPadY;
    const float visible_bottom = visible_top + s.h;
    if (enabled_ && !impl_->composition_active &&
        (!impl_->highlight_ranges.empty() ||
         impl_->has_current_highlight)) {
      const Rect local_visible = visible_rect();
      const float local_top = std::max(0.0f, local_visible.y);
      const float local_bottom = std::min(s.h, local_visible.bottom());
      const float hl_top = impl_->scroll_offset - kPadY + local_top;
      const float hl_bottom = impl_->scroll_offset - kPadY + local_bottom;
      const auto& visual_lines = impl_->lines;
      const auto& paras = impl_->paragraphs;
      if (hl_bottom > hl_top && !visual_lines.empty()) {
        size_t lo = 0, hi = visual_lines.size();
        while (lo < hi) {
          const size_t mid = (lo + hi) / 2;
          if (visual_lines[mid].y + visual_lines[mid].height <= hl_top)
            lo = mid + 1;
          else
            hi = mid;
        }
        const size_t vfirst = lo;
        if (vfirst < visual_lines.size() &&
            visual_lines[vfirst].y < hl_bottom) {
          lo = vfirst;
          hi = visual_lines.size();
          while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (visual_lines[mid].y < hl_bottom)
              lo = mid + 1;
            else
              hi = mid;
          }
          const size_t vlast = lo;
          size_t vi = vfirst;
          while (vi < vlast) {
            const size_t pi = visual_lines[vi].paragraph;
            size_t group_end = vi + 1;
            while (group_end < vlast &&
                   visual_lines[group_end].paragraph == pi)
              ++group_end;
            const size_t vis_byte_begin = visual_lines[vi].byte_start;
            const size_t vis_byte_end = visual_lines[group_end - 1].byte_end;
            vi = group_end;
            if (vis_byte_end <= vis_byte_begin || pi >= paras.size()) continue;
            const Impl::Paragraph& p = paras[pi];
            std::vector<std::pair<uint32_t, uint32_t>> local_ranges;
            size_t si = ui_detail::first_highlight_ending_after(
                impl_->highlight_ranges, vis_byte_begin);
            for (; si < impl_->highlight_ranges.size(); ++si) {
              const auto& range = impl_->highlight_ranges[si];
              if (range.first >= vis_byte_end) break;
              ++impl_->highlight_range_visits;
              const size_t b = std::max(range.first, vis_byte_begin) -
                               p.byte_start;
              const size_t e = std::min(range.second, vis_byte_end) -
                               p.byte_start;
              if (e <= b) continue;
              const uint32_t gb = impl_->glyph_for_local_byte(p, b);
              const uint32_t ge = impl_->glyph_for_local_byte(p, e);
              if (gb < ge) local_ranges.emplace_back(gb, ge);
            }
            bool has_current = false;
            uint32_t current_begin = 0, current_end = 0;
            if (impl_->has_current_highlight &&
                impl_->current_highlight_begin < vis_byte_end &&
                impl_->current_highlight_end > vis_byte_begin) {
              ++impl_->highlight_range_visits;
              const size_t b = std::max(impl_->current_highlight_begin,
                                        vis_byte_begin) -
                               p.byte_start;
              const size_t e = std::min(impl_->current_highlight_end,
                                        vis_byte_end) -
                               p.byte_start;
              if (e > b) {
                const uint32_t gb = impl_->glyph_for_local_byte(p, b);
                const uint32_t ge = impl_->glyph_for_local_byte(p, e);
                if (gb < ge) {
                  has_current = true;
                  current_begin = gb;
                  current_end = ge;
                }
              }
            }
            if (local_ranges.empty() && !has_current) continue;
            const float p_top = p.layout_top;
            const float py = kPadY + p_top - impl_->scroll_offset;
            const float line_top = hl_top - p_top;
            const float line_bottom = hl_bottom - p_top;
            text::Layout::HighlightWork work;
            p.layout.draw_highlights(
                canvas, {kPadX, py}, local_ranges, has_current, current_begin,
                current_end, theme.text_highlight,
                theme.text_highlight_current, line_top, line_bottom, &work);
            impl_->highlight_cluster_measures += work.cluster_measures;
          }
        }
      }
    }
    if (show_selection) {
      for (const Impl::Paragraph& p : impl_->paragraphs) {
        const float p_top = p.layout_top;
        const float p_bottom = p_top + p.layout.height();
        if (p_bottom <= visible_top || p_top >= visible_bottom) continue;
        const size_t p_begin = p.byte_start;
        const size_t p_end = p.byte_start + p.byte_len;
        const size_t b = std::max(sel.begin, p_begin);
        const size_t e = std::min(sel.end, p_end);
        if (e <= b) continue;
        const uint32_t gb =
            impl_->glyph_for_local_byte(p, b - p_begin);
        const uint32_t ge =
            impl_->glyph_for_local_byte(p, e - p_begin);
        const float py = kPadY + p_top - impl_->scroll_offset;
        draw_layout_range(canvas, p.layout, {kPadX, py}, gb, ge,
                          theme.selection, visible_top - p_top,
                          visible_bottom - p_top);
      }
    }
    for (const Impl::Paragraph& p : impl_->paragraphs) {
      const float p_top = p.layout_top;
      const float p_bottom = p_top + p.layout.height();
      if (p_bottom <= visible_top || p_top >= visible_bottom) continue;
      const float py = kPadY + p_top - impl_->scroll_offset;
      const float local_top = visible_top - p_top;
      const float local_bottom = visible_bottom - p_top;
      draw_layout_text(canvas, p.layout, {kPadX, py}, text_color, local_top,
                       local_bottom);
      if (p.uses_composition && impl_->composition_active) {
        const std::string& shown = p.display_content;
        const size_t comp_begin = impl_->composition_local_caret;
        const size_t comp_end =
            comp_begin + impl_->composition_text.size();
        if (composition_.spans.empty()) {
          draw_layout_underline(canvas, p.layout, {kPadX, py}, comp_begin,
                                comp_end, shown, text_color, 1.0f, local_top,
                                local_bottom);
        } else {
          for (const IMESpan& span : composition_.spans) {
            const size_t b =
                comp_begin +
                std::min(span.begin, impl_->composition_text.size());
            const size_t e =
                comp_begin +
                std::min(span.end, impl_->composition_text.size());
            draw_layout_underline(canvas, p.layout, {kPadX, py}, b, e, shown,
                                  text_color,
                                  span.thick_underline ? 2.0f : 1.0f,
                                  local_top, local_bottom);
          }
        }
      }
    }
  }

  if (enabled_ && focused_ && caret_visible_) {
    const Rect root_caret = caret_rect_at(composition_.caret, false);
    const Point local = point_from_root({root_caret.x, root_caret.y});
    canvas.stroke_line({local.x, local.y + 2},
                       {local.x, local.y + root_caret.h - 2}, text_color,
                       1.0f);
  }
  canvas.pop_clip();
  if (--impl_->frame_depth == 0) after_frame();
}

bool TextArea::a11y_perform(a11y::Action action, std::string_view value,
                            double number) {
  if (action == a11y::Action::SetValue) {
    if (!enabled_) return false;
    Operation op(*this);
    set_text(std::string(value));
    changed();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool TextArea::a11y_text_selection(size_t* start, size_t* end) const {
  if (!start || !end) return false;
  const Range r = selection();
  *start = r.begin;
  *end = r.end;
  return true;
}

void TextArea::layout_changed() {
  impl_->clear_highlights_state();
  const auto height_now = [&] {
    const size_t visual_lines = std::max<size_t>(1, impl_->lines.size());
    const int lines = static_cast<int>(std::clamp<size_t>(
        visual_lines, static_cast<size_t>(min_lines_),
        static_cast<size_t>(max_lines_)));
    return static_cast<float>(lines) * impl_->line_height() + 2.0f * kPadY;
  };
  View* pv = parent();
  const float old_height = pv ? height_now() : 0.0f;
  impl_->view_height = size().h;
  if (composing_) {
    composing_ = false;
    composition_ = {};
  }
  if (impl_->composition_active) impl_->clear_composition();
  impl_->caret_side = 0;
  impl_->follow_caret_pending = true;
  const float content_w = std::max(1.0f, size().w - 2.0f * kPadX);
  impl_->apply_change(edit_.text(), content_w, edit_.last_change());
  impl_->set_scroll(impl_->scroll_offset);
  if (pv && std::fabs(height_now() - old_height) > 0.01f) pv->layout();
}

void TextArea::scroll_to_caret() {
  impl_->view_height = size().h;
  impl_->ensure_width(edit_.text(),
                      std::max(1.0f, size().w - 2.0f * kPadX));
  if (impl_->lines.empty()) {
    impl_->follow_caret_pending = false;
    return;
  }
  const Impl::CaretGeometry geom =
      impl_->composition_active
          ? impl_->composition_caret_geometry(composition_.caret)
          : impl_->caret_geometry(edit_.caret(), impl_->caret_side);
  const float viewport = std::max(0.0f, size().h - 2.0f * kPadY);
  float offset = impl_->scroll_offset;
  if (geom.content_y < offset) offset = geom.content_y;
  if (geom.content_y + geom.height > offset + viewport)
    offset = geom.content_y + geom.height - viewport;
  if (impl_->set_scroll(offset)) invalidate();
  impl_->follow_caret_pending = false;
}

void TextArea::changed() {
  a11y::notify(*this, a11y::Change::Value | a11y::Change::Text);
  invalidate();
  if (on_changed_) {
    const auto cb = on_changed_;
    const std::string text = edit_.text();
    cb(text);
  }
}

void TextArea::copy_selection() const {
  if (!clipboard_) return;
  const Range sel = selection();
  if (sel.begin == sel.end) return;
  const std::string& s = edit_.text();
  clipboard_->set_text({s.data() + sel.begin, sel.end - sel.begin});
}

void TextArea::cut_selection() {
  if (selection().begin == selection().end) return;
  copy_selection();
  if (impl_->composition_active) impl_->clear_composition();
  if (edit_.erase_selection()) {
    ++impl_->text_revision;
    impl_->has_desired_x = false;
    layout_changed();
    scroll_to_caret();
    changed();
  }
}

void TextArea::paste() {
  if (!clipboard_) return;
  const std::string clip = clipboard_->get_text();
  if (clip.empty()) return;
  insert_typed(clip, false);
}

void TextArea::insert_typed(std::string_view utf8, bool coalesce) {
  if (utf8.empty()) return;
  std::string normalized;
  std::string_view inserted = utf8;
  if (utf8.find('\r') != std::string_view::npos) {
    normalized = normalize_newlines(utf8);
    inserted = normalized;
  }
  if (impl_->composition_active) impl_->clear_composition();
  if (!edit_.insert_text(inserted, coalesce)) return;
  ++impl_->text_revision;
  impl_->has_desired_x = false;
  layout_changed();
  scroll_to_caret();
  changed();
}

bool TextArea::replace(Range range, std::string_view utf8) {
  Operation op(*this);
  std::string normalized;
  std::string_view inserted = utf8;
  if (utf8.find('\r') != std::string_view::npos) {
    normalized = normalize_newlines(utf8);
    inserted = normalized;
  }
  if (composing_ || impl_->composition_active) ime_composition_cancel();
  if (!edit_.replace_range(range.begin, range.end, inserted)) return false;
  ++impl_->text_revision;
  impl_->has_desired_x = false;
  layout_changed();
  scroll_to_caret();
  changed();
  return true;
}

void TextArea::set_caret(size_t pos, bool selecting) {
  Operation op(*this);
  edit_.set_caret(pos, selecting);
  impl_->has_desired_x = false;
  impl_->caret_side = 0;
  impl_->follow_caret_pending = true;
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

}  // namespace kumiko
