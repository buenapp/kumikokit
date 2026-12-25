#include "kumikokit/ui/text_edit.h"

#include <algorithm>

#include "raster/text_clusters.h"

namespace kumiko {

namespace {

constexpr size_t kMaxHistoryEntries = 128;
constexpr size_t kMaxHistoryBytes = 4u * 1024u * 1024u;

using text::utf8::Decoded;
using text::utf8::decode_cp;
using text::utf8::is_extend;
using text::utf8::is_regional;
using text::utf8::is_zwj;

void step(size_t* steps) {
  if (steps) ++*steps;
}

uint32_t cp_at(const std::string& text, size_t pos, size_t* steps) {
  if (pos >= text.size()) return 0;
  step(steps);
  return decode_cp(text, pos).cp;
}

bool is_space_cp(uint32_t cp) {
  return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r';
}

bool is_word_cp(uint32_t cp) {
  if (cp == '_') return true;
  if (cp >= '0' && cp <= '9') return true;
  if (cp >= 'A' && cp <= 'Z') return true;
  if (cp >= 'a' && cp <= 'z') return true;
  return cp >= 0x80 && !is_space_cp(cp);
}

// Start byte of the UTF-8 codepoint ending at `pos` (a codepoint boundary).
size_t previous_cp_start(const std::string& text, size_t pos, size_t* steps) {
  if (pos == 0) return 0;
  const size_t lo = pos > 4 ? pos - 4 : 0;
  for (size_t start = pos - 1;; --start) {
    step(steps);
    const auto c = static_cast<unsigned char>(text[start]);
    if ((c & 0xC0) != 0x80) {
      const Decoded d = decode_cp(text, start);
      if (start + d.len == pos) return start;
    }
    if (start == lo) break;
  }
  // Malformed byte that does not belong to a valid sequence ending at pos.
  return pos - 1;
}

// Previous cluster start for a known boundary, without rebuilding the whole
// boundary index while typing. Scans back to a definite cluster start, then
// follows the shared forward walk.
size_t previous_cluster_start(const std::string& text, size_t pos,
                              size_t* steps) {
  if (pos == 0) return 0;
  size_t p = previous_cp_start(text, pos, steps);
  size_t anchor = 0;
  while (true) {
    const Decoded d = decode_cp(text, p);
    step(steps);
    if (p == 0) {
      anchor = 0;
      break;
    }
    const bool simple = !is_extend(d.cp) && !is_zwj(d.cp) &&
                        !is_regional(d.cp) && d.cp != '\r' && d.cp != '\n';
    if (simple) {
      const size_t q = previous_cp_start(text, p, steps);
      const uint32_t qcp = decode_cp(text, q).cp;
      step(steps);
      if (!is_zwj(qcp)) {
        anchor = p;
        break;
      }
    }
    p = previous_cp_start(text, p, steps);
  }
  size_t start = anchor;
  size_t i = anchor;
  while (i < pos) {
    start = i;
    i = text::utf8::cluster_end(text, i, steps);
  }
  return start;
}

}  // namespace

TextEditModel::TextEditModel() = default;

void TextEditModel::rebuild_boundaries() const {
  boundaries_.clear();
  boundaries_.push_back(0);
  size_t i = 0;
  while (i < text_.size()) {
    i = text::utf8::cluster_end(text_, i, &scan_steps_);
    boundaries_.push_back(i);
  }
  boundaries_valid_ = true;
}

void TextEditModel::ensure_boundaries() const {
  if (!boundaries_valid_) rebuild_boundaries();
}

size_t TextEditModel::boundary_index_at_or_before(size_t pos) const {
  ensure_boundaries();
  if (pos >= text_.size())
    return boundaries_.size() - 1;
  const auto it = std::upper_bound(boundaries_.begin(), boundaries_.end(), pos);
  return static_cast<size_t>(it - boundaries_.begin() - 1);
}

size_t TextEditModel::boundary_index_before(size_t pos) const {
  ensure_boundaries();
  const size_t limit = std::min(pos, text_.size());
  if (limit == 0) return 0;
  const auto it = std::lower_bound(boundaries_.begin(), boundaries_.end(), limit);
  if (it == boundaries_.begin()) return 0;
  return static_cast<size_t>(it - boundaries_.begin() - 1);
}

TextEditModel::Range TextEditModel::selection() const {
  return {std::min(anchor_, caret_), std::max(anchor_, caret_)};
}

std::string TextEditModel::selected_text() const {
  const Range r = selection();
  if (r.begin == r.end) return {};
  return text_.substr(r.begin, r.end - r.begin);
}

size_t TextEditModel::clamp_boundary(size_t pos) const {
  const size_t n = text_.size();
  if (pos >= n) return n;
  return boundaries_[boundary_index_at_or_before(pos)];
}

size_t TextEditModel::next_grapheme(size_t pos) const {
  const size_t n = text_.size();
  if (n == 0) return 0;
  const size_t c = boundary_index_at_or_before(std::min(pos, n));
  if (c + 1 >= boundaries_.size()) return n;
  return boundaries_[c + 1];
}

size_t TextEditModel::prev_grapheme(size_t pos) const {
  if (pos == 0 || text_.empty()) return 0;
  return boundaries_[boundary_index_before(pos)];
}

size_t TextEditModel::next_word(size_t pos) const {
  const size_t n = text_.size();
  if (n == 0) return 0;
  size_t c = boundary_index_at_or_before(std::min(pos, n));
  const size_t cluster_count = boundaries_.size() - 1;
  if (c >= cluster_count) return n;
  if (!is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_))) {
    while (c < cluster_count &&
           !is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_)))
      ++c;
    return boundaries_[c];
  }
  while (c < cluster_count &&
         is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_)))
    ++c;
  while (c < cluster_count &&
         !is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_)))
    ++c;
  return boundaries_[c];
}

size_t TextEditModel::prev_word(size_t pos) const {
  const size_t n = text_.size();
  if (n == 0 || pos == 0) return 0;
  size_t c = boundary_index_before(pos);
  if (is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_))) {
    while (c > 0 &&
           is_word_cp(cp_at(text_, boundaries_[c - 1], &scan_steps_)))
      --c;
    return boundaries_[c];
  }
  while (c > 0 &&
         !is_word_cp(cp_at(text_, boundaries_[c - 1], &scan_steps_)))
    --c;
  while (c > 0 &&
         is_word_cp(cp_at(text_, boundaries_[c - 1], &scan_steps_)))
    --c;
  return boundaries_[c];
}

TextEditModel::Range TextEditModel::word_range(size_t pos) const {
  const size_t n = text_.size();
  if (n == 0) return {0, 0};
  ensure_boundaries();
  const size_t cluster_count = boundaries_.size() - 1;
  size_t c = boundary_index_at_or_before(std::min(pos, n));
  if (c >= cluster_count) c = cluster_count - 1;
  if (!is_word_cp(cp_at(text_, boundaries_[c], &scan_steps_)) && c > 0) {
    const size_t prev = c - 1;
    if (is_word_cp(cp_at(text_, boundaries_[prev], &scan_steps_))) c = prev;
  }
  const uint32_t cp = cp_at(text_, boundaries_[c], &scan_steps_);
  if (!is_word_cp(cp)) {
    if (is_space_cp(cp)) return {boundaries_[c], boundaries_[c]};
    return {boundaries_[c], boundaries_[c + 1]};
  }
  size_t begin = c;
  while (begin > 0 &&
         is_word_cp(cp_at(text_, boundaries_[begin - 1], &scan_steps_)))
    --begin;
  size_t end = c + 1;
  while (end < cluster_count &&
         is_word_cp(cp_at(text_, boundaries_[end], &scan_steps_)))
    ++end;
  return {boundaries_[begin], boundaries_[end]};
}

size_t TextEditModel::line_start(size_t pos) const {
  pos = clamp_boundary(std::min(pos, text_.size()));
  size_t i = pos;
  while (i > 0) {
    const char c = text_[i - 1];
    if (c == '\n') return i;
    --i;
    step(&scan_steps_);
  }
  return 0;
}

size_t TextEditModel::line_end(size_t pos) const {
  pos = clamp_boundary(std::min(pos, text_.size()));
  for (size_t i = pos; i < text_.size(); ++i) {
    step(&scan_steps_);
    if (text_[i] == '\n') return i;
  }
  return text_.size();
}

void TextEditModel::record_change(bool full, size_t old_begin, size_t old_end,
                                  size_t new_begin, size_t new_end) {
  last_change_.valid = true;
  last_change_.full = full;
  last_change_.old_begin = old_begin;
  last_change_.old_end = old_end;
  last_change_.new_begin = new_begin;
  last_change_.new_end = new_end;
}

void TextEditModel::trim_history() {
  if (undo_.size() > kMaxHistoryEntries) {
    undo_.erase(undo_.begin(),
                undo_.begin() +
                    static_cast<ptrdiff_t>(undo_.size() - kMaxHistoryEntries));
  }
  size_t total = 0;
  for (const Snapshot& s : undo_) total += s.text.size();
  while (undo_.size() > 1 && total > kMaxHistoryBytes) {
    total -= undo_.front().text.size();
    undo_.erase(undo_.begin());
  }
}

void TextEditModel::push_undo(Group group, bool coalesce) {
  redo_.clear();
  if (coalesce && group_ == group && !undo_.empty()) return;
  undo_.push_back({text_, caret_, anchor_});
  group_ = group;
  trim_history();
}

void TextEditModel::clear_history() {
  undo_.clear();
  redo_.clear();
  group_ = Group::None;
  last_change_ = Change{};
}

void TextEditModel::set_text(std::string text) {
  text_ = std::move(text);
  rebuild_boundaries();
  caret_ = text_.size();
  anchor_ = caret_;
  clear_history();
  record_change(true, 0, 0, 0, 0);
}

void TextEditModel::set_caret(size_t pos, bool selecting) {
  caret_ = clamp_boundary(pos);
  if (!selecting) anchor_ = caret_;
  break_undo_group();
}

void TextEditModel::set_selection(size_t anchor, size_t caret) {
  anchor_ = clamp_boundary(anchor);
  caret_ = clamp_boundary(caret);
  break_undo_group();
}

void TextEditModel::select_all() {
  anchor_ = 0;
  caret_ = text_.size();
  break_undo_group();
}

bool TextEditModel::insert_text(std::string_view utf8,
                                bool coalesce_typing) {
  if (utf8.empty()) return false;
  const Range sel = selection();
  const size_t old_begin = sel.begin;
  const size_t old_end = sel.end;
  bool coalesce = coalesce_typing;
  if (coalesce && group_ == Group::Typing && sel.begin == sel.end &&
      old_begin > 0) {
    const size_t prev = previous_cluster_start(text_, old_begin, &scan_steps_);
    const uint32_t prev_cp = cp_at(text_, prev, &scan_steps_);
    const uint32_t first_cp = decode_cp(utf8, 0).cp;
    if (is_space_cp(prev_cp) && !is_space_cp(first_cp))
      coalesce = false;  // a new word starts a new undo group
  }
  push_undo(coalesce_typing ? Group::Typing : Group::Other, coalesce);
  text_.replace(old_begin, old_end - old_begin, utf8.data(), utf8.size());
  invalidate_boundaries();
  const size_t new_end = old_begin + utf8.size();
  caret_ = anchor_ = new_end;
  record_change(false, old_begin, old_end, old_begin, new_end);
  return true;
}

bool TextEditModel::replace_range(size_t begin, size_t end,
                                  std::string_view utf8) {
  const size_t n = text_.size();
  size_t a = clamp_boundary(std::min(begin, n));
  size_t b = clamp_boundary(std::min(end, n));
  if (a > b) std::swap(a, b);
  if (a == b && utf8.empty()) return false;
  push_undo(Group::Other, false);
  if (utf8.empty())
    text_.erase(a, b - a);
  else
    text_.replace(a, b - a, utf8.data(), utf8.size());
  invalidate_boundaries();
  const size_t new_end = a + utf8.size();
  caret_ = anchor_ = new_end;
  record_change(false, a, b, a, new_end);
  return true;
}

bool TextEditModel::erase_range(size_t begin, size_t end, Group group,
                                bool coalesce) {
  if (end <= begin) return false;
  push_undo(group, coalesce);
  text_.erase(begin, end - begin);
  invalidate_boundaries();
  caret_ = anchor_ = begin;
  record_change(false, begin, end, begin, begin);
  return true;
}

bool TextEditModel::erase_selection(bool coalesce_typing) {
  const Range sel = selection();
  if (sel.begin == sel.end) return false;
  return erase_range(sel.begin, sel.end,
                     coalesce_typing ? Group::Backspace : Group::Other,
                     coalesce_typing);
}

bool TextEditModel::backspace() {
  const Range sel = selection();
  if (sel.begin != sel.end)
    return erase_range(sel.begin, sel.end, Group::Backspace, false);
  if (caret_ == 0) return false;
  const size_t begin = prev_grapheme(caret_);
  return erase_range(begin, caret_, Group::Backspace, true);
}

bool TextEditModel::delete_forward() {
  const Range sel = selection();
  if (sel.begin != sel.end)
    return erase_range(sel.begin, sel.end, Group::Delete, false);
  if (caret_ >= text_.size()) return false;
  const size_t end = next_grapheme(caret_);
  return erase_range(caret_, end, Group::Delete, true);
}

bool TextEditModel::undo() {
  if (undo_.empty()) return false;
  redo_.push_back({text_, caret_, anchor_});
  Snapshot s = std::move(undo_.back());
  undo_.pop_back();
  text_ = std::move(s.text);
  invalidate_boundaries();
  caret_ = std::min(s.caret, text_.size());
  anchor_ = std::min(s.anchor, text_.size());
  group_ = Group::None;
  record_change(true, 0, 0, 0, 0);
  return true;
}

bool TextEditModel::redo() {
  if (redo_.empty()) return false;
  undo_.push_back({text_, caret_, anchor_});
  Snapshot s = std::move(redo_.back());
  redo_.pop_back();
  text_ = std::move(s.text);
  invalidate_boundaries();
  caret_ = std::min(s.caret, text_.size());
  anchor_ = std::min(s.anchor, text_.size());
  group_ = Group::None;
  record_change(true, 0, 0, 0, 0);
  trim_history();
  return true;
}

}  // namespace kumiko
