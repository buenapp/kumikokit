#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "kumikokit/app.h"
#include "kumikokit/events.h"
#include "kumikokit/ime.h"
#include "kumikokit/ui/text_edit.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

class Clipboard;

// Multi-line owner-drawn text input. Stores UTF-8 with LF hard line breaks
// (CRLF and CR from set_text, paste or committed input are normalized to LF),
// soft-wraps to the available width, scrolls vertically to keep the caret
// visible, and grows through preferred_height_for_width between min_lines
// and max_lines before scrolling internally.
//
// Enter behavior is selectable: submit_on_enter true means Enter submits
// and Shift+Enter inserts a line break; false means Enter breaks the line
// and Shift+Enter submits. on_submit does not clear text.
//
// Input methods drive an inline preedit through IMETarget. A key hook runs
// before editing so apps can drive completion lists; returning true consumes
// the key. Undo history groups consecutive typing and is bounded.
class TextArea : public View, public IMETarget {
 public:
  struct Range {
    size_t begin = 0;
    size_t end = 0;
  };

  TextArea();
  ~TextArea() override;

  // Replaces the text and places the collapsed caret at its end.
  void set_text(std::string text);
  // Replaces the byte range as one undo step, normalizes CRLF/CR to LF,
  // leaves the collapsed caret after the inserted text, fires on_changed once
  // and scrolls the caret into view. Range endpoints clamp to the text length
  // and grapheme boundaries; an inverted range is normalized so the smaller
  // clamped endpoint becomes the begin. An active input method composition is
  // cancelled before replacing. Returns false only when the clamped range is
  // empty and utf8 is empty.
  bool replace(Range range, std::string_view utf8);
  // Moves the caret, optionally extending the selection, and scrolls it into
  // view. Does not fire on_changed.
  void set_caret(size_t pos, bool selecting = false);
  const std::string& text() const;
  void set_placeholder(std::string text);
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }

  void set_min_lines(int lines);
  void set_max_lines(int lines);
  int min_lines() const { return min_lines_; }
  int max_lines() const { return max_lines_; }

  void set_on_changed(std::function<void(const std::string&)> cb);
  void set_on_submit(std::function<void(const std::string&)> cb);
  void set_submit_on_enter(bool submit) { submit_on_enter_ = submit; }
  bool submit_on_enter() const { return submit_on_enter_; }
  void set_key_hook(std::function<bool(const KeyEvent&)> hook) {
    key_hook_ = std::move(hook);
  }

  // Selection as byte offsets; empty when there is only a caret.
  Range selection() const;
  size_t caret() const;
  void select_all();
  bool can_undo() const;
  bool can_redo() const;
  void undo();
  void redo();

  // Test seam: defaults to Clipboard::instance().
  void set_clipboard(Clipboard* clipboard) { clipboard_ = clipboard; }

  float scroll_offset() const;
  // Layout counters for tests.
  size_t line_layouts() const;
  size_t layout_bytes() const;
  void reset_layout_counters();
  size_t scan_steps() const;
  void reset_scan_steps();

  float preferred_height_for_width(float width) const override;
  void layout() override;
  bool can_focus() const override { return enabled_; }
  void on_focus() override;
  void on_blur() override;
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;
  void on_paint(Canvas& canvas) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::TextField; }
  std::string a11y_name() const override { return placeholder_; }
  std::string a11y_value() const override { return text(); }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override { return a11y::Action::SetValue; }
  bool a11y_editable() const override { return enabled_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;
  bool a11y_text_selection(size_t* start, size_t* end) const override;

  IMETarget* as_ime_target() override { return this; }
  void ime_composition_begin() override;
  void ime_composition_update(const IMEComposition& comp) override;
  void ime_composition_commit(std::string_view utf8) override;
  void ime_composition_cancel() override;
  bool ime_composing() const override { return composing_; }
  const IMEComposition& ime_composition() const override {
    return composition_;
  }
  Rect ime_caret_rect() const override;
  Rect ime_rect_at(size_t offset) const override;

 private:
  struct Impl;
  void changed();
  void reset_blink();
  void scroll_to_caret();
  void layout_changed();
  bool handle_vertical(int direction, bool selecting);
  bool handle_page(int direction, bool selecting);
  void move_to(size_t pos, bool selecting, int side = 0);
  void copy_selection() const;
  void cut_selection();
  void paste();
  void insert_typed(std::string_view utf8, bool coalesce);
  size_t index_at(const Point& pos);
  Rect caret_rect_at(size_t byte_offset, bool composing_offset) const;

  TextEditModel edit_;
  std::string placeholder_;
  std::function<void(const std::string&)> on_changed_;
  std::function<void(const std::string&)> on_submit_;
  std::function<bool(const KeyEvent&)> key_hook_;
  Clipboard* clipboard_ = nullptr;
  std::unique_ptr<Impl> impl_;
  int min_lines_ = 1;
  int max_lines_ = 6;
  bool submit_on_enter_ = false;
  bool enabled_ = true;
  bool focused_ = false;
  TimerId blink_timer_ = 0;
  bool caret_visible_ = true;
  IMEComposition composition_;
  bool composing_ = false;
};

}  // namespace kumiko
