#include "kumikokit/text_layout.h"

#include <algorithm>
#include <deque>

#include "kumikokit/measure.h"

namespace kumiko::text {

namespace {

// --- UTF-8 -----------------------------------------------------------------

struct Decoded {
  uint32_t cp;
  uint32_t len;  // bytes consumed; never runs past the end of the text
};

// Truncated or malformed sequences decode to U+FFFD and consume only the
// bytes that belong to them.
Decoded decode_cp(std::string_view s, size_t i) {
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

bool in(uint32_t cp, uint32_t lo, uint32_t hi) { return cp >= lo && cp <= hi; }

// Combining/extend code points that join the preceding cluster.
bool is_extend(uint32_t cp) {
  return in(cp, 0x0300, 0x036F) || in(cp, 0x1AB0, 0x1AFF) ||
         in(cp, 0x1DC0, 0x1DFF) || in(cp, 0x20D0, 0x20FF) ||
         in(cp, 0xFE00, 0xFE0F) || in(cp, 0xFE20, 0xFE2F) ||
         in(cp, 0xE0100, 0xE01EF) || in(cp, 0x1F3FB, 0x1F3FF) ||
         in(cp, 0xE0020, 0xE007F);
}

bool is_zwj(uint32_t cp) { return cp == 0x200D; }

bool is_regional(uint32_t cp) { return in(cp, 0x1F1E6, 0x1F1FF); }

// CJK and wide scripts allow a line break between any two clusters.
bool is_cjk(uint32_t cp) {
  return in(cp, 0x2E80, 0x2FDF) || in(cp, 0x3000, 0x303F) ||
         in(cp, 0x3040, 0x30FF) || in(cp, 0x3400, 0x4DBF) ||
         in(cp, 0x4E00, 0x9FFF) || in(cp, 0xF900, 0xFAFF) ||
         in(cp, 0xFF00, 0xFFEF) || in(cp, 0x20000, 0x2FA1F);
}

// Splits `s` into grapheme-ish clusters, returning their byte lengths.
std::vector<uint32_t> cluster_lengths(std::string_view s) {
  std::vector<uint32_t> out;
  size_t i = 0;
  while (i < s.size()) {
    const size_t start = i;
    const Decoded first = decode_cp(s, i);
    i += first.len;
    if (first.cp == '\r' && i < s.size() && s[i] == '\n')
      ++i;  // CRLF one cluster
    bool regional = is_regional(first.cp);
    while (i < s.size()) {
      const Decoded next = decode_cp(s, i);
      if (is_extend(next.cp)) {
        i += next.len;
      } else if (is_zwj(next.cp)) {
        i += next.len;  // ZWJ joins the following cluster as well
        if (i < s.size()) i += decode_cp(s, i).len;
      } else if (regional && is_regional(next.cp)) {
        i += next.len;
        regional = false;  // RI pairs only
      } else {
        break;
      }
    }
    out.push_back(static_cast<uint32_t>(i - start));
  }
  return out;
}

uint32_t cluster_first_cp(std::string_view all, size_t byte_offset) {
  return decode_cp(all, byte_offset).cp;
}

// --- Wrapping items ----------------------------------------------------------

// A uniform-style token between line-break opportunities.
struct Item {
  uint32_t run;
  uint32_t byte_start;
  uint32_t byte_len;
  uint32_t cluster_start;
  uint32_t cluster_count;
  float width = 0;
  bool break_after = false;   // opportunity after this item
  bool break_before = false;  // opportunity before this item (CJK)
  bool hard_newline = false;
};

}  // namespace

void Layout::set_base_style(FontSpec font, Color color) {
  base_font_ = font;
  base_color_ = color;
}

void Layout::set_runs(std::vector<Run> runs) {
  runs_ = std::move(runs);
  all_text_.clear();
  for (const Run& r : runs_) all_text_ += r.text;

  clusters_.clear();
  uint32_t offset = 0;
  for (size_t r = 0; r < runs_.size(); ++r) {
    for (uint32_t len : cluster_lengths(runs_[r].text)) {
      clusters_.push_back({offset, len, static_cast<uint32_t>(r)});
      offset += len;
    }
  }
  glyph_count_ = static_cast<uint32_t>(clusters_.size());
  lines_.clear();
  fragments_.clear();
  height_ = 0;
}

void Layout::layout(float max_width) {
  lines_.clear();
  fragments_.clear();
  height_ = 0;
  max_width = std::max(max_width, 1.0f);

  if (runs_.empty()) {
    lines_.push_back({0, ui_line_height(base_font_), 0, 0, {}});
    height_ = lines_[0].height;
    return;
  }

  auto style_of = [&](uint32_t run) -> const Style& {
    static Style fallback{base_font_, base_color_, false, {}};
    return run < runs_.size() ? runs_[run].style : fallback;
  };
  auto measure = [&](uint32_t run, uint32_t byte_start, uint32_t len) {
    return measure_ui_text({all_text_.data() + byte_start, len},
                           style_of(run).font);
  };
  auto line_height_of = [&](uint32_t run) {
    return ui_line_height(style_of(run).font);
  };

  // Split clusters into items at break opportunities. A deque keeps
  // Item addresses stable while hard-breaking appends parts mid-pass.
  // A newline cluster becomes an item of its own with no visible text: it
  // is a zero-width caret position, never a glyph.
  std::deque<Item> items;
  for (uint32_t c = 0; c < clusters_.size();) {
    const uint32_t run = clusters_[c].run;
    const uint32_t item_start = c;
    const uint32_t byte_start = clusters_[c].byte_offset;
    uint32_t byte_len = 0;
    bool ends_space = false, hard_nl = false, cjk = false;
    while (c < clusters_.size() && clusters_[c].run == run) {
      const Cluster& cl = clusters_[c];
      const uint32_t cp = cluster_first_cp(all_text_, cl.byte_offset);
      if (cp == '\n' || cp == '\r') {
        // Text before the newline is its own item, so it wraps normally.
        hard_nl = byte_len == 0;
        break;
      }
      byte_len += cl.byte_len;
      ++c;
      if (cp == ' ' || cp == '\t' || cp == '-' || is_cjk(cp)) {
        ends_space = (cp == ' ' || cp == '\t');
        cjk = is_cjk(cp);
        break;
      }
    }
    Item it;
    it.run = run;
    it.byte_start = byte_start;
    it.byte_len = byte_len;
    it.cluster_start = item_start;
    it.cluster_count = c - item_start;
    it.width = byte_len > 0 ? measure(run, byte_start, byte_len) : 0;
    it.break_after = ends_space || hard_nl || cjk;
    it.break_before = cjk;
    it.hard_newline = hard_nl;
    items.push_back(it);
    if (hard_nl) ++c;  // consume the newline cluster as a caret position
  }

  // Greedy line fill; overlong items hard-break at cluster boundaries.
  struct PendingLine {
    std::vector<const Item*> items;
    float width = 0;
    float height = 0;
    uint32_t glyph_start = 0, glyph_count = 0;
  };
  std::vector<PendingLine> pending;
  PendingLine cur;
  bool cur_has_content = false;

  auto flush_line = [&] {
    cur.glyph_count = 0;
    for (const Item* it : cur.items) cur.glyph_count += it->cluster_count;
    pending.push_back(cur);
    cur = PendingLine{};
    cur_has_content = false;
  };

  auto emit_hard_break = [&](const Item& it) {
    // Cluster-at-a-time fill for an item wider than a full line.
    uint32_t c = it.cluster_start;
    uint32_t local_byte = it.byte_start;
    while (c < it.cluster_start + it.cluster_count) {
      const Cluster& cl = clusters_[c];
      const float w = measure(it.run, local_byte, cl.byte_len);
      if (cur_has_content && cur.width + w > max_width) flush_line();
      Item part = it;
      part.byte_start = local_byte;
      part.byte_len = cl.byte_len;
      part.cluster_start = c;
      part.cluster_count = 1;
      part.width = w;
      part.break_after = false;
      part.break_before = false;
      part.hard_newline = false;
      items.push_back(part);
      cur.items.push_back(&items.back());
      cur.width += w;
      cur.height = std::max(cur.height, line_height_of(it.run));
      cur_has_content = true;
      local_byte += cl.byte_len;
      ++c;
    }
  };

  // Parts appended by emit_hard_break are placed inline already; the
  // loop only visits the original items.
  const size_t item_count = items.size();
  for (size_t i = 0; i < item_count; ++i) {
    const Item& it = items[i];
    if (it.hard_newline) {
      if (cur.items.empty()) cur.height = line_height_of(it.run);
      cur.items.push_back(&it);
      cur_has_content = true;
      flush_line();
      continue;
    }
    const bool break_ok = !cur_has_content || it.break_before ||
                          (i > 0 && items[i - 1].break_after);
    // Styled runs can split a long token (for example syntax-highlighted
    // JSON with no spaces); break at the run boundary instead of letting
    // the line overflow the content width.
    if (cur_has_content && cur.width + it.width > max_width &&
        (break_ok || it.width > 0))
      flush_line();
    if (cur_has_content && cur.width + it.width > max_width &&
        it.width > max_width && it.cluster_count > 1) {
      flush_line();
      emit_hard_break(it);
      continue;
    }
    if (!cur_has_content && it.width > max_width && it.cluster_count > 1) {
      emit_hard_break(it);
      continue;
    }
    if (cur.items.empty()) cur.glyph_start = it.cluster_start;
    cur.items.push_back(&it);
    cur.width += it.width;
    cur.height = std::max(cur.height, line_height_of(it.run));
    cur_has_content = true;
  }
  if (cur_has_content || pending.empty()) {
    if (cur.items.empty() && cur.height == 0)
      cur.height = ui_line_height(base_font_);
    flush_line();
  }

  // Position lines, merge adjacent same-run items into fragments.
  float y = 0;
  uint32_t line_glyph = 0;
  for (const PendingLine& pl : pending) {
    Line line;
    line.y = y;
    line.height = pl.height;
    line.glyph_start = line_glyph;
    float x = 0;
    for (const Item* it : pl.items) {
      if (it->byte_len > 0) {
        bool extended = false;
        if (!fragments_.empty()) {
          Fragment& prev = fragments_.back();
          const bool same_line =
              !line.fragments.empty() &&
              line.fragments.back() == fragments_.size() - 1;
          if (same_line && prev.font.size == style_of(it->run).font.size &&
              prev.font.bold == style_of(it->run).font.bold &&
              prev.font.monospace == style_of(it->run).font.monospace &&
              prev.link == style_of(it->run).link &&
              prev.href == style_of(it->run).href &&
              prev.color == style_of(it->run).color &&
              prev.glyph_start + prev.glyph_count == it->cluster_start) {
            // Extend the previous fragment in place.
            const size_t old_len = prev.text.size();
            prev.text = {prev.text.data(), old_len + it->byte_len};
            prev.bounds.w += it->width;
            prev.glyph_count += it->cluster_count;
            x += it->width;
            line_glyph += it->cluster_count;
            extended = true;
          }
        }
        if (!extended) {
          Fragment f;
          f.text = {all_text_.data() + it->byte_start, it->byte_len};
          f.font = style_of(it->run).font;
          f.color = style_of(it->run).color;
          f.link = style_of(it->run).link;
          f.href = style_of(it->run).href;
          f.bounds = {x, y, it->width, pl.height};
          f.glyph_start = line_glyph;
          f.glyph_count = it->cluster_count;
          line.fragments.push_back(fragments_.size());
          fragments_.push_back(f);
          x += it->width;
          line_glyph += it->cluster_count;
        }
      }
      if (it->hard_newline) ++line_glyph;  // newline caret position
    }
    line.glyph_count = line_glyph - line.glyph_start;
    lines_.push_back(std::move(line));
    y += pl.height;
  }
  glyph_count_ = line_glyph;
  height_ = y;
}

uint32_t Layout::caret_pos_for(Point p) const {
  if (lines_.empty() || glyph_count_ == 0) return 0;
  size_t li = 0;
  if (p.y >= height_) {
    li = lines_.size() - 1;
  } else {
    while (li + 1 < lines_.size() && lines_[li + 1].y <= p.y) ++li;
  }
  const Line& line = lines_[li];
  if (p.x <= 0) return line.glyph_start;

  for (size_t fi : line.fragments) {
    const Fragment& f = fragments_[fi];
    if (p.x >= f.bounds.x + f.bounds.w &&
        fi != line.fragments.back())
      continue;
    // Walk clusters inside the fragment to the nearest caret gap.
    float x = f.bounds.x;
    size_t i = 0;
    uint32_t local = 0;
    for (uint32_t len : cluster_lengths(f.text)) {
      const float w = measure_ui_text(f.text.substr(i, len), f.font);
      if (p.x < x + w / 2) return f.glyph_start + local;
      x += w;
      i += len;
      ++local;
    }
    return f.glyph_start + f.glyph_count;
  }
  return line.glyph_start + line.glyph_count;
}

std::vector<const Fragment*> Layout::fragments_at(Point p) const {
  std::vector<const Fragment*> out;
  for (const Fragment& f : fragments_)
    if (f.bounds.contains(p)) out.push_back(&f);
  return out;
}

std::string Layout::text_range(uint32_t begin, uint32_t end) const {
  if (begin >= end || clusters_.empty()) return {};
  end = std::min(end, glyph_count_);
  if (begin >= end) return {};
  const uint32_t first = clusters_[begin].byte_offset;
  const uint32_t last = end < clusters_.size()
                            ? clusters_[end].byte_offset
                            : static_cast<uint32_t>(all_text_.size());
  return all_text_.substr(first, last - first);
}

void Layout::draw(Canvas& canvas, Point origin) const {
  for (const Line& line : lines_) {
    const float baseline = line.y + line.height * 0.8f;
    for (size_t fi : line.fragments) {
      const Fragment& f = fragments_[fi];
      canvas.draw_text(f.text, {origin.x + f.bounds.x, origin.y + baseline},
                       f.font, f.color);
      if (f.link) {
        const float uy = origin.y + baseline + 2;
        canvas.stroke_line({origin.x + f.bounds.x, uy},
                           {origin.x + f.bounds.x + f.bounds.w, uy},
                           f.color, 1.0f);
      }
    }
  }
}

void Layout::draw_selection(Canvas& canvas, Point origin, uint32_t begin,
                            uint32_t end, Color color) const {
  if (begin > end) std::swap(begin, end);
  for (const Line& line : lines_) {
    const uint32_t ls = line.glyph_start, le = ls + line.glyph_count;
    if (end <= ls || begin >= le) continue;
    for (size_t fi : line.fragments) {
      const Fragment& f = fragments_[fi];
      const uint32_t fs = f.glyph_start, fe = fs + f.glyph_count;
      const uint32_t b = std::max(begin, fs), e = std::min(end, fe);
      if (b >= e) continue;
      // Map the cluster sub-range to pixel extents within the fragment.
      float x0 = -1, x1 = -1;
      float x = f.bounds.x;
      size_t i = 0;
      uint32_t local = 0;
      for (uint32_t len : cluster_lengths(f.text)) {
        const float w = measure_ui_text(f.text.substr(i, len), f.font);
        if (local == b - fs) x0 = x;
        if (local + 1 == e - fs) { x1 = x + w; break; }
        x += w;
        i += len;
        ++local;
      }
      if (x0 < 0) x0 = f.bounds.x;
      if (x1 < 0) x1 = f.bounds.x + f.bounds.w;
      canvas.fill_rect(
          {origin.x + x0, origin.y + line.y, x1 - x0, line.height}, color);
    }
  }
}

}  // namespace kumiko::text
