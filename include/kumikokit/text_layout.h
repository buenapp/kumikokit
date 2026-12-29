#pragma once

#include <cstdint>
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
};

struct Run {
  std::string text;
  Style style;
};

// A maximal same-style cluster run within one line.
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
};

struct Line {
  float y = 0, height = 0;
  uint32_t glyph_start = 0, glyph_count = 0;
  std::vector<size_t> fragments;  // indices into Layout::fragments()
};

// Multi-style, wrapping text layout with grapheme-cluster caret positions
// (grapheme handling covers combining marks, ZWJ emoji, regional
// indicators — enough for CJK + emoji chat text). Measuring uses the
// raster layer's UI font faces, so layout() runs outside paint frames.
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
  // Fragments whose bounds contain p (e.g. link hit-testing).
  std::vector<const Fragment*> fragments_at(Point p) const;
  // UTF-8 for the caret range [begin, end).
  std::string text_range(uint32_t begin, uint32_t end) const;

  void draw(Canvas& canvas, Point origin) const;
  // Highlights the caret range [begin, end); call before draw.
  void draw_selection(Canvas& canvas, Point origin, uint32_t begin,
                      uint32_t end, Color) const;

 private:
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
};

}  // namespace kumiko::text
