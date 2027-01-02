#pragma once

#include <cstddef>
#include <functional>
#include <string>

#include "kumikokit/app.h"
#include "kumikokit/ime.h"
#include "kumikokit/ui/text_edit.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

class Clipboard;

// Single-line owner-drawn text field. Byte offsets are always UTF-8
// codepoint boundaries.
//
// Editing: insert, Backspace/Delete, Left/Right/Home/End.
// Selection: mouse drag, Shift+arrows/Home/End, Ctrl+A.
// Clipboard: Ctrl+X/C/V against kumiko::Clipboard.
// Enter fires on_submit; Tab/Escape propagate (focus traversal / app).
// IME: the platform backend drives an inline composition (preedit) via
// IMETarget; it renders underlined at the caret without touching the text.
class TextField : public View, public IMETarget {
 public:
  struct Range {
    size_t begin = 0;
    size_t end = 0;
  };

  TextField();
  ~TextField() override;

  // Replaces the text and places the collapsed caret at its end.
  void set_text(std::string text);
  // Replaces the byte range as one undo step, leaves the collapsed caret
  // after the inserted text and fires on_changed once. Range endpoints clamp
  // to the text length and grapheme boundaries; an inverted range is
  // normalized so the smaller clamped endpoint becomes the begin. An active
  // input method composition is cancelled before replacing. Returns false
  // only when the clamped range is empty and utf8 is empty.
  bool replace(Range range, std::string_view utf8);
  // Moves the caret, optionally extending the selection, and scrolls it into
  // view. Does not fire on_changed.
  void set_caret(size_t pos, bool selecting = false);
  const std::string& text() const { return edit_.text(); }
  void set_placeholder(std::string text);
  void set_accessible_name(std::string name);
  const std::string& accessible_name() const { return accessible_name_; }
  void set_enabled(bool enabled);
  bool enabled() const { return enabled_; }
  // Masks the rendered value with one dot per codepoint; copy/cut are
  // disabled and the accessibility value is hidden. Editing and paste
  // still work.
  void set_password(bool password);
  bool password() const { return password_; }
  // Horizontal inset for text, caret, selection and IME geometry; default 10.
  void set_padding(float horizontal);
  float padding() const { return padding_; }
  void set_on_changed(std::function<void(const std::string&)> cb);
  void set_on_submit(std::function<void(const std::string&)> cb);

  // Selection as byte offsets; empty when there is only a caret.
  Range selection() const;
  size_t caret() const { return edit_.caret(); }
  void select_all();

  // Test seam: defaults to Clipboard::instance().
  void set_clipboard(Clipboard* clipboard) { clipboard_ = clipboard; }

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
  std::string a11y_value() const override {
    return password_ ? std::string() : edit_.text();
  }
  bool a11y_enabled() const override { return enabled_; }
  a11y::Action a11y_actions() const override { return a11y::Action::SetValue; }
  bool a11y_editable() const override { return enabled_; }
  bool a11y_password() const override { return password_; }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;
  bool a11y_text_selection(size_t* start, size_t* end) const override;

  IMETarget* as_ime_target() override { return this; }

  // IMETarget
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
  bool ime_is_password() const override { return password_; }

 private:
  static constexpr float kFontSize = 13;
  static constexpr float kPadX = 10;

  void insert_text(std::string_view utf8, bool coalesce_typing = true);
  void copy_selection() const;
  void cut_selection();
  void paste();
  void move_caret(size_t pos, bool selecting);
  size_t index_at(float local_x) const;
  void scroll_to_caret();
  void changed();
  void reset_blink();
  std::string displayed_text() const;
  // Password mask geometry: one dot per codepoint on a fixed pitch, so the
  // mask never inherits the backend's per-glyph advances.
  float mask_pitch() const;
  float snap_to_device(float v) const;
  size_t codepoint_count() const;
  size_t codepoints_before(size_t byte_index) const;
  size_t byte_of_codepoint(size_t index) const;
  // X offset of a caret or selection edge from the text origin.
  float offset_for(size_t byte_index) const;

  TextEditModel edit_;
  std::string placeholder_;
  std::string accessible_name_;
  std::function<void(const std::string&)> on_changed_;
  std::function<void(const std::string&)> on_submit_;
  Clipboard* clipboard_ = nullptr;
  float padding_ = kPadX;
  float scroll_x_ = 0;
  bool password_ = false;
  bool enabled_ = true;
  bool focused_ = false;
  bool dragging_ = false;
  // Caret blink: repeating timer toggles caret_visible_ while focused;
  // user activity (keys, clicks) resets the phase to visible.
  TimerId blink_timer_ = 0;
  bool caret_visible_ = true;
  // Active IME composition; rendered inline at the caret when composing_.
  IMEComposition composition_;
  bool composing_ = false;
};

}  // namespace kumiko
