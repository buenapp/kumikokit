#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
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
// the key. Undo history groups consecutive typing and is bounded. Apps can
// query logical line geometry, scroll to a line, and subscribe to caret/scroll
// and line layout changes.
class TextArea : public View, public IMETarget {
 public:
  struct Range {
    size_t begin = 0;
    size_t end = 0;
  };

  // Geometry of one logical line (text between hard line breaks). The byte
  // offset is the start of its text in the field's UTF-8 string. top is the
  // first visual row's top in field-local coordinates after scrolling, using
  // the same padding as painted text, so it can be negative for a line
  // partly above the top edge. height includes all wrapped rows;
  // first_row_height is the height of the first row only.
  struct LogicalLine {
    size_t index = 0;
    size_t byte_offset = 0;
    float top = 0.0f;
    float height = 0.0f;
    float first_row_height = 0.0f;
  };

  TextArea();
  ~TextArea() override;

  // Sets the base font and optional text color. Without a color the text
  // follows Theme::colors().text and keeps following theme changes. The
  // placeholder always uses Theme::colors().text_dim when enabled, even
  // when a text color is set. A disabled field always uses
  // Theme::colors().text_disabled. A size that is zero, negative, NaN or
  // infinite is ignored. Setting the same style again does nothing. A font
  // change keeps editing state and composition, preserves the view position
  // and relayouts every paragraph; a color-only change just repaints.
  void set_base_style(FontSpec font, std::optional<Color> color = std::nullopt);
  FontSpec base_font() const;
  std::optional<Color> base_color() const;
  // Sets the tab stop width for laid out text (default 4). Values below 1
  // are ignored; setting the same value does nothing. A new value relayouts
  // paragraphs like a font change and keeps text, selection, caret, undo
  // history, composition and the view position.
  void set_tab_width(int width);
  int tab_width() const;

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
  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return accessible_name_; }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }

  void set_min_lines(int lines);
  void set_max_lines(int lines);
  int min_lines() const { return min_lines_; }
  int max_lines() const { return max_lines_; }

  // For an edit, on_changed fires directly from the edit when the layout and
  // scroll position are already updated, then on_line_layout_changed, then
  // on_caret_scroll_changed. Each new change callback runs at most once per
  // operation after the operation completes, so every getter and query already
  // returns the new state; edits made from key_hook or on_submit deliver when
  // the edit call returns. Callbacks may edit text, scroll, replace or clear
  // themselves, or remove the field.
  void set_on_changed(std::function<void(const std::string&)> cb);
  void set_on_submit(std::function<void(const std::string&)> cb);
  void set_submit_on_enter(bool submit) { submit_on_enter_ = submit; }
  bool submit_on_enter() const { return submit_on_enter_; }
  void set_key_hook(std::function<bool(const KeyEvent&)> hook) {
    key_hook_ = std::move(hook);
  }
  // Fires when the caret, selection or scroll offset changes, and not when
  // an operation leaves all three unchanged. Scroll changes made by a resize
  // are posted to the UI event loop like line layout changes.
  void set_on_caret_scroll_changed(std::function<void()> cb);
  // Fires when the line layout changes: text, field width, base font, or an
  // IME composition that changes the rows. A text edit, replace or undo/redo
  // counts as a change even when it puts in the same text; set_text with
  // unchanged text and a composition commit that inserts no text do not.
  // Paint, height measurement and TextArea::layout (resizes) never call it
  // directly; a layout change first seen there is posted to the UI event loop
  // and delivered once afterwards.
  void set_on_line_layout_changed(std::function<void()> cb);

  // Selection as byte offsets; empty when there is only a caret.
  Range selection() const;
  size_t caret() const;
  void select_all();
  // Sets highlight ranges as UTF-8 byte offsets [begin, end) into text().
  // Endpoints clamp to the text, inverted ranges normalize, and empty ranges
  // are ignored; an endpoint inside a grapheme cluster maps to the start of
  // that cluster. current is an index into ranges as passed (or -1) and uses
  // the current-match theme color. Highlights draw behind the selection and
  // text without needing focus; they are hidden while disabled or during an
  // IME composition. Any text change clears them before on_changed, and
  // set_text clears even when the text matches; font, width and theme changes
  // keep them. Setting the same normalized list and current again does not
  // repaint.
  void set_highlights(std::vector<Range> ranges, int current = -1);
  // Removes all highlights.
  void clear_highlights();
  bool can_undo() const;
  bool can_redo() const;
  void undo();
  void redo();

  // Test seam: defaults to Clipboard::instance().
  void set_clipboard(Clipboard* clipboard) { clipboard_ = clipboard; }

  // Test seam: highlight byte-range visits and cluster measurements since
  // the last reset.
  size_t highlight_range_visits() const;
  size_t highlight_cluster_measures() const;
  void reset_highlight_counters();

  float scroll_offset() const;
  // Each logical line at least partly visible in the field, in order. An
  // empty field has one line and a trailing hard break produces an empty last
  // line. Finds the first visible line by binary search and does not lay out
  // text when the layout is current.
  std::vector<LogicalLine> visible_lines() const;
  // Number of logical lines (hard-break separated); always at least one.
  size_t logical_line_count() const;
  // Logical line index containing byte_offset. Offsets at or past the end
  // return the last line; an offset on a hard break belongs to the line
  // before the break.
  size_t logical_line_at(size_t byte_offset) const;
  // Scrolls so logical line index is at the top of the content area as far
  // as the scroll limits allow. Does not move the caret or selection. An
  // index past the last line scrolls to the last line.
  void scroll_to_line(size_t index);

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
  std::string a11y_name() const override {
    return accessible_name_.empty() ? placeholder_ : accessible_name_;
  }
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
  struct Operation;
  void changed();
  void relayout_keeping_view(const std::function<void()>& mutate);
  void finish_operation();
  void dispatch_notifications();
  void schedule_pending_dispatch();
  void after_frame();
  bool has_pending_notifications() const;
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
  std::string accessible_name_;
  std::function<void(const std::string&)> on_changed_;
  std::function<void(const std::string&)> on_submit_;
  std::function<void()> on_caret_scroll_changed_;
  std::function<void()> on_line_layout_changed_;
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
