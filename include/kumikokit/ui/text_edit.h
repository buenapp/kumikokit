#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace kumiko {

// Shared editing state for TextField and TextArea: UTF-8 text, caret and
// anchor byte offsets snapped to grapheme clusters, selection, navigation
// helpers and a bounded undo/redo history. No drawing or layout.
class TextEditModel {
 public:
  struct Range {
    size_t begin = 0;
    size_t end = 0;
  };
  struct Change {
    bool valid = false;
    bool full = true;
    size_t old_begin = 0;
    size_t old_end = 0;
    size_t new_begin = 0;
    size_t new_end = 0;
  };

  TextEditModel();

  const std::string& text() const { return text_; }
  size_t caret() const { return caret_; }
  size_t anchor() const { return anchor_; }
  Range selection() const;
  std::string selected_text() const;
  const Change& last_change() const { return last_change_; }

  // Sets the text and places the collapsed caret at the end of it.
  void set_text(std::string text);
  void set_caret(size_t pos, bool selecting = false);
  void set_selection(size_t anchor, size_t caret);
  void select_all();

  // Replaces the selection (or inserts at the caret). Consecutive typing
  // with coalesce_typing merges into one undo step.
  bool insert_text(std::string_view utf8, bool coalesce_typing = true);
  // Replaces the byte range [begin, end) as one undo step and leaves the
  // collapsed caret after the inserted text. Both endpoints clamp to the text
  // length and grapheme boundaries; an inverted range is normalized so the
  // smaller clamped endpoint is begin. Returns false only when the clamped
  // range is empty and utf8 is empty.
  bool replace_range(size_t begin, size_t end, std::string_view utf8);
  bool erase_selection(bool coalesce_typing = false);
  bool backspace();
  bool delete_forward();
  bool undo();
  bool redo();
  bool can_undo() const { return !undo_.empty(); }
  bool can_redo() const { return !redo_.empty(); }
  void clear_history();
  void break_undo_group() { group_ = Group::None; }

  size_t next_grapheme(size_t pos) const;
  size_t prev_grapheme(size_t pos) const;
  size_t next_word(size_t pos) const;
  size_t prev_word(size_t pos) const;
  Range word_range(size_t pos) const;
  size_t line_start(size_t pos) const;
  size_t line_end(size_t pos) const;
  size_t clamp_boundary(size_t pos) const;
  // UTF-8/cluster scan counter for navigation cost tests.
  size_t scan_steps() const { return scan_steps_; }
  void reset_scan_steps() { scan_steps_ = 0; }

 private:
  enum class Group { None, Typing, Backspace, Delete, Other };
  struct Snapshot {
    std::string text;
    size_t caret = 0;
    size_t anchor = 0;
  };

  void push_undo(Group group, bool coalesce);
  void trim_history();
  void record_change(bool full, size_t old_begin, size_t old_end,
                     size_t new_begin, size_t new_end);
  bool erase_range(size_t begin, size_t end, Group group, bool coalesce);
  void rebuild_boundaries() const;
  void ensure_boundaries() const;
  size_t boundary_index_at_or_before(size_t pos) const;
  size_t boundary_index_before(size_t pos) const;
  void invalidate_boundaries() const { boundaries_valid_ = false; }

  std::string text_;
  size_t caret_ = 0;
  size_t anchor_ = 0;
  std::vector<Snapshot> undo_;
  std::vector<Snapshot> redo_;
  Group group_ = Group::None;
  Change last_change_;
  mutable std::vector<size_t> boundaries_;
  mutable bool boundaries_valid_ = false;
  mutable size_t scan_steps_ = 0;
};

}  // namespace kumiko
