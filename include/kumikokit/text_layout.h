#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kumikokit/canvas.h"
#include "kumikokit/geometry.h"

namespace kumiko::text {

// Styled input run. Layout keeps the caller's strings alive internally
// (it copies them), so fragments' string_views stay valid until the next
// set_runs and across copying or moving the Layout.
struct Style {
  FontSpec font{13};
  Color color{0, 0, 0, 255};
  bool link = false;
  std::string href;
  // Optional fill behind the run. With background_full_line, every visual
  // line the run is on is filled from the layout's left edge to its width;
  // the flag has no effect without background.
  std::optional<Color> background;
  bool background_full_line = false;
};

struct Run {
  std::string text;
  Style style;
};

// A maximal same-style cluster run within one line. A tab is always its
// own Fragment whose text starts with "\t" (normally exactly "\t"):
// bounds.w is the laid-out tab advance, draw() draws no glyph for it, and a
// link tab keeps link/href so its underline stays continuous. background is
// the run background carried onto the fragment; apps drawing from
// fragments() themselves, and apps calling Layout::draw, need
// Layout::draw_backgrounds first.
struct Fragment {
  std::string_view text;
  FontSpec font;
  Color color;
  bool link = false;
  std::string_view href;
  Rect bounds;  // layout-local, y at line top
  uint32_t glyph_start = 0;
  uint32_t glyph_count = 0;
  uint32_t text_offset = 0;  // offset into Layout::text()
  uint32_t run = 0;          // source run index for href
  std::optional<Color> background;
  bool background_full_line = false;
};

// True for a tab fragment. A tab is always its own fragment and never
// merges with neighboring text.
inline bool is_tab_fragment(const Fragment& fragment) {
  return !fragment.text.empty() && fragment.text[0] == '\t';
}

// Width of one cluster inside a positioned fragment. Tab fragments use
// bounds.w and never call measure_ui_text; other clusters use the
// fragment's font.
float fragment_cluster_width(const Fragment& fragment,
                             std::string_view cluster);

struct Line {
  float y = 0, height = 0;
  uint32_t glyph_start = 0, glyph_count = 0;
  std::vector<size_t> fragments;  // indices into Layout::fragments()
};

// Multi-style, wrapping text layout with grapheme-cluster caret positions
// (grapheme handling covers combining marks, ZWJ emoji, regional
// indicators, enough for CJK + emoji chat text). Measuring uses the
// raster layer's UI font faces, so layout() runs outside paint frames.
//
// Tabs advance to the next tab stop and draw nothing; no string with a tab
// reaches measure_ui_text or Canvas::draw_text. Stops count from the start
// of each visual line. In a monospace run the stop spacing is tab_width
// times the advance of "0" in that run's font; in any other font it is
// tab_width times the font size. A tab at a stop advances to the next stop.
// If the next stop is past max_width the tab takes the rest of the line and
// following text starts on the next line.
//
// A run background fills the full visual line height behind its fragments;
// neighboring fragments with the same background, tabs included, join into
// one rectangle and different backgrounds meet without gaps or overlap.
// Fragments with different backgrounds never merge. With
// background_full_line, each visual line the run is on is filled from the
// left edge to the layout width, including empty lines inside the run but
// not the line after a trailing newline; the first such run on a line picks
// the line color. Backgrounds draw before highlights, selection and text;
// a translucent background is painted once per area.
class Layout {
 public:
  Layout() = default;
  Layout(const Layout& other);
  Layout& operator=(const Layout& other);
  Layout(Layout&& other) noexcept;
  Layout& operator=(Layout&& other) noexcept;
  ~Layout() = default;

  void set_base_style(FontSpec font, Color color);
  const FontSpec& base_font() const { return base_font_; }
  Color base_color() const { return base_color_; }
  void set_runs(std::vector<Run> runs);

  // Sets the tab stop width in font units (default 4). Values below 1 are
  // ignored; setting the same value does nothing. A new value re-lays out
  // an already laid out Layout with its last width.
  void set_tab_width(int width);
  int tab_width() const { return tab_width_; }

  // Word-wraps to max_width and positions all fragments. Cheap enough
  // for per-row list models; callers should cache when possible.
  void layout(float max_width);

  const std::vector<Line>& lines() const { return lines_; }
  const std::vector<Fragment>& fragments() const { return fragments_; }
  float height() const { return height_; }
  uint32_t glyph_count() const { return glyph_count_; }
  const std::string& text() const { return all_text_; }

  // Caret index in [0, glyph_count] for a layout-local point.
  uint32_t caret_pos_for(Point p) const;
  // UTF-8 byte offset in text() for a caret index in [0, glyph_count].
  uint32_t byte_offset_for_glyph(uint32_t glyph) const;
  // Caret index in [0, glyph_count] for a UTF-8 byte offset in text().
  // Offsets past the end clamp to glyph_count; an offset inside a grapheme
  // cluster maps to the start of that cluster.
  uint32_t glyph_for_byte_offset(size_t byte_offset) const;
  // Fragments whose bounds contain p (e.g. link hit-testing).
  std::vector<const Fragment*> fragments_at(Point p) const;
  // UTF-8 for the caret range [begin, end).
  std::string text_range(uint32_t begin, uint32_t end) const;

  // Draws full-line and run backgrounds. Call before draw_highlights,
  // draw_selection and draw; does nothing when no run has a background.
  void draw_backgrounds(Canvas& canvas, Point origin) const;
  // Draws text and link underlines. Call draw_backgrounds first for run
  // backgrounds.
  void draw(Canvas& canvas, Point origin) const;
  // Highlights the caret range [begin, end); call after draw_backgrounds and
  // before draw.
  void draw_selection(Canvas& canvas, Point origin, uint32_t begin,
                      uint32_t end, Color) const;
  // Test seam: work done by one draw_highlights call.
  struct HighlightWork {
    size_t range_visits = 0;
    size_t cluster_measures = 0;
  };
  // Fills sorted, disjoint caret ranges [begin, end) in ranges, plus an
  // optional current caret range, on lines overlapping the local vertical
  // window [visible_top, visible_bottom). Uses normal_color or current_color,
  // measures each cluster at most once per visible line, and keeps the same
  // edges as draw_selection. If work is non-null, adds the range visits and
  // cluster measurements done by this call.
  void draw_highlights(Canvas& canvas, Point origin,
                       const std::vector<std::pair<uint32_t, uint32_t>>& ranges,
                       bool has_current, uint32_t current_begin,
                       uint32_t current_end, Color normal_color,
                       Color current_color, float visible_top,
                       float visible_bottom,
                       HighlightWork* work = nullptr) const;

 private:
  void draw_range_on_line(Canvas& canvas, Point origin, const Line& line,
                          uint32_t begin, uint32_t end, Color color) const;
  struct Cluster {
    uint32_t byte_offset;
    uint32_t byte_len;
    uint32_t run;
  };

  void rebind_views();

  FontSpec base_font_{13};
  Color base_color_{0, 0, 0, 255};
  std::vector<Run> runs_;
  std::string all_text_;
  std::vector<Cluster> clusters_;
  uint32_t glyph_count_ = 0;
  std::vector<Line> lines_;
  std::vector<Fragment> fragments_;
  float height_ = 0;
  int tab_width_ = 4;
  float last_layout_width_ = 0;
  bool laid_out_ = false;
  std::vector<std::optional<Color>> full_line_colors_;
  bool has_backgrounds_ = false;
  bool has_full_line_ = false;
};

}  // namespace kumiko::text
