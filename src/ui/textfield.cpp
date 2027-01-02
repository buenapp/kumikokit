#include "kumikokit/ui/textfield.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/clipboard.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"
#include "raster/text_clusters.h"
#include "widget_style.h"

namespace kumiko {

namespace {

constexpr float kMaskDiameter = 4.0f;

}  // namespace

TextField::TextField() : clipboard_(&Clipboard::instance()) {}

TextField::~TextField() {
  if (blink_timer_) cancel_timer(blink_timer_);
}

void TextField::reset_blink() {
  if (!caret_visible_) {
    caret_visible_ = true;
    invalidate();
  }
}

void TextField::set_text(std::string text) {
  const bool changed = edit_.text() != text;
  edit_.set_text(std::move(text));
  scroll_to_caret();
  if (changed) a11y::notify(*this, a11y::Change::Value | a11y::Change::Text);
  invalidate();
}

void TextField::set_placeholder(std::string text) {
  const std::string old_name = a11y_name();
  placeholder_ = std::move(text);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
  if (edit_.text().empty()) invalidate();
}

void TextField::set_accessible_name(std::string name) {
  if (accessible_name_ == name) return;
  const std::string old_name = a11y_name();
  accessible_name_ = std::move(name);
  if (a11y_name() != old_name) a11y::notify(*this, a11y::Change::Name);
}

void TextField::set_enabled(bool enabled) {
  if (enabled_ == enabled) return;
  enabled_ = enabled;
  if (!enabled_) {
    dragging_ = false;
    if (focused_) ime_composition_cancel();
  }
  a11y::notify(*this, a11y::Change::Enabled);
  invalidate();
}

void TextField::set_password(bool password) {
  if (password_ == password) return;
  if (password && composing_) ime_composition_cancel();
  password_ = password;
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Password | a11y::Change::Value |
                         a11y::Change::Text);
  invalidate();
}

void TextField::set_padding(float horizontal) {
  horizontal = std::max(0.0f, horizontal);
  if (padding_ == horizontal) return;
  padding_ = horizontal;
  scroll_to_caret();
  invalidate();
}

// Display string for plain-text painting and measuring. Password mode
// paints its mask from a fixed pitch, so the mask never measures this.
std::string TextField::displayed_text() const {
  if (!password_) return edit_.text();
  return std::string(edit_.text().size(), '*');
}

size_t TextField::codepoint_count() const {
  size_t n = 0;
  const std::string& s = edit_.text();
  for (size_t i = 0; i < s.size();) {
    i = text::utf8::decode_cp(s, i).len + i;
    ++n;
  }
  return n;
}

size_t TextField::codepoints_before(size_t byte_index) const {
  size_t n = 0;
  const std::string& s = edit_.text();
  for (size_t i = 0; i < byte_index && i < s.size();) {
    i += text::utf8::decode_cp(s, i).len;
    ++n;
  }
  return n;
}

size_t TextField::byte_of_codepoint(size_t index) const {
  size_t i = 0;
  const std::string& s = edit_.text();
  for (; index > 0 && i < s.size(); --index)
    i += text::utf8::decode_cp(s, i).len;
  return i;
}

float TextField::snap_to_device(float v) const {
  const float scale = ui_scale();
  return scale > 0.0f ? std::round(v * scale) / scale : v;
}

float TextField::mask_pitch() const {
  // A whole number of device pixels keeps every dot on the same subpixel
  // phase; the minimum leaves a gap between neighbouring dots.
  const float advance = measure_ui_text("*", kFontSize);
  return std::max(snap_to_device(advance),
                  snap_to_device(kMaskDiameter + 1.0f));
}

float TextField::offset_for(size_t byte_index) const {
  if (password_)
    return static_cast<float>(codepoints_before(byte_index)) * mask_pitch();
  const std::string& s = edit_.text();
  return measure_ui_text({s.data(), std::min(byte_index, s.size())},
                         kFontSize);
}

void TextField::set_on_changed(std::function<void(const std::string&)> cb) {
  on_changed_ = std::move(cb);
}

void TextField::set_on_submit(std::function<void(const std::string&)> cb) {
  on_submit_ = std::move(cb);
}

TextField::Range TextField::selection() const {
  const TextEditModel::Range r = edit_.selection();
  return {r.begin, r.end};
}

bool TextField::a11y_perform(a11y::Action action, std::string_view value,
                             double number) {
  if (action == a11y::Action::SetValue) {
    if (!enabled_) return false;
    set_text(std::string(value));
    changed();
    return true;
  }
  return View::a11y_perform(action, value, number);
}

bool TextField::a11y_text_selection(size_t* start, size_t* end) const {
  if (!start || !end || password_) return false;
  const Range r = selection();
  *start = r.begin;
  *end = r.end;
  return true;
}

void TextField::select_all() {
  edit_.select_all();
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextField::on_focus() {
  focused_ = true;
  caret_visible_ = true;
  if (edit_.text().empty()) edit_.set_selection(0, 0);
  if (blink_timer_) cancel_timer(blink_timer_);
  blink_timer_ = set_timer(
      std::chrono::milliseconds(500),
      [this] {
        caret_visible_ = !caret_visible_;
        invalidate();
      },
      true);
}

void TextField::on_blur() {
  focused_ = false;
  dragging_ = false;
  if (blink_timer_) {
    cancel_timer(blink_timer_);
    blink_timer_ = 0;
  }
  caret_visible_ = true;
  ime_composition_cancel();
}

void TextField::ime_composition_begin() {
  composing_ = true;
  composition_ = {};
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextField::ime_composition_update(const IMEComposition& comp) {
  composition_ = comp;
  composing_ = true;
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

void TextField::ime_composition_commit(std::string_view utf8) {
  composing_ = false;
  composition_ = {};
  insert_text(utf8, false);
}

void TextField::ime_composition_cancel() {
  if (!composing_) return;
  composing_ = false;
  composition_ = {};
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

Rect TextField::ime_caret_rect() const {
  return ime_rect_at(composition_.caret);
}

Rect TextField::ime_rect_at(size_t offset) const {
  float cx = padding_ - scroll_x_ + offset_for(edit_.caret());
  if (composing_) {
    const size_t end = std::min(offset, composition_.text.size());
    cx += measure_ui_text({composition_.text.data(), end}, kFontSize);
  }
  const Point p = point_to_root({cx, 0});
  return Rect{p.x, p.y, 1, size().h};
}

bool TextField::on_mouse(const MouseEvent& e) {
  if (!enabled_) return false;
  switch (e.kind) {
    case MouseKind::Down:
      if (e.button != MouseButton::Left) return false;
      reset_blink();
      {
        const size_t pos = index_at(e.pos.x);
        edit_.set_selection(pos, pos);
      }
      dragging_ = true;
      scroll_to_caret();
      invalidate();
      return true;
    case MouseKind::Move:
      if (dragging_) {
        edit_.set_caret(index_at(e.pos.x), true);
        scroll_to_caret();
        invalidate();
      }
      return true;
    case MouseKind::Up:
      dragging_ = false;
      return true;
    default:
      return false;
  }
}

bool TextField::on_key(const KeyEvent& e) {
  if (!enabled_) return false;
  reset_blink();
  if (e.kind == KeyKind::Char) {
    if (e.ch >= 0x20 && e.ch != 0x7F && !e.ctrl && !e.accel) {
      std::string tmp;
      text::utf8::append_cp(tmp, e.ch);
      insert_text(tmp);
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
        if (e.shift ? edit_.redo() : edit_.undo()) {
          scroll_to_caret();
          changed();
        }
        return true;
      case 'Y':
        if (edit_.redo()) {
          scroll_to_caret();
          changed();
        }
        return true;
      default: return false;
    }
  }

  switch (e.vk) {
    case kKeyBackspace:
      if (edit_.backspace()) {
        scroll_to_caret();
        changed();
      }
      return true;
    case kKeyDelete:
      if (edit_.delete_forward()) {
        scroll_to_caret();
        changed();
      }
      return true;
    case kKeyLeft: {
      const Range sel = selection();
      if (sel.begin != sel.end && !e.shift) {
        move_caret(sel.begin, false);
      } else {
        const size_t caret = edit_.caret();
        move_caret(caret > 0 ? edit_.prev_grapheme(caret) : 0, e.shift);
      }
      return true;
    }
    case kKeyRight: {
      const Range sel = selection();
      if (sel.begin != sel.end && !e.shift) {
        move_caret(sel.end, false);
      } else {
        move_caret(edit_.next_grapheme(edit_.caret()), e.shift);
      }
      return true;
    }
    case kKeyHome: move_caret(0, e.shift); return true;
    case kKeyEnd: move_caret(edit_.text().size(), e.shift); return true;
    case kKeyEnter:
      if (on_submit_) {
        // The handler may delete this field or change its text.
        const auto cb = on_submit_;
        const std::string submitted = edit_.text();
        cb(submitted);
      }
      return true;
    default:
      return false;  // Tab, Escape, ... bubble to the root/app
  }
}

void TextField::on_paint(Canvas& canvas) {
  const ThemeColors& theme = Theme::colors();
  const Size s = size();
  widget_style::paint_sunken_field(canvas, {0, 0, s.w, s.h}, focused_,
                                   enabled_);
  const Color text_color = enabled_ ? theme.text : theme.text_disabled;

  Rect content{padding_, 2, s.w - 2 * padding_, s.h - 4};
  canvas.push_clip(content);

  const std::string shown = displayed_text();
  float baseline = s.h / 2 + kFontSize * 0.35f;
  Range sel = selection();
  const bool show_selection = enabled_ && focused_ && sel.begin != sel.end;

  const size_t caret = edit_.caret();
  const float text_x = padding_ - scroll_x_;
  if (edit_.text().empty() && !composing_) {
    canvas.draw_text(placeholder_, {padding_, baseline}, kFontSize,
                     enabled_ ? theme.text_dim : theme.text_disabled);
  } else if (composing_ && !composition_.text.empty()) {
    // Inline composition: text before the caret, the underlined preedit,
    // then the rest of the text.
    canvas.draw_text({shown.data(), caret}, {text_x, baseline}, kFontSize,
                     text_color);
    const float comp_x =
        text_x + measure_ui_text({shown.data(), caret}, kFontSize);
    canvas.draw_text(composition_.text, {comp_x, baseline}, kFontSize,
                     text_color);
    const float comp_w = measure_ui_text(composition_.text, kFontSize);
    canvas.draw_text({shown.data() + caret, shown.size() - caret},
                     {comp_x + comp_w, baseline}, kFontSize, text_color);
    if (composition_.spans.empty()) {
      canvas.stroke_line({comp_x, baseline + 3}, {comp_x + comp_w, baseline + 3},
                         text_color, 1.0f);
    }
    for (const IMESpan& span : composition_.spans) {
      const size_t b = std::min(span.begin, composition_.text.size());
      const size_t e = std::min(span.end, composition_.text.size());
      const float x0 =
          comp_x + measure_ui_text({composition_.text.data(), b}, kFontSize);
      const float x1 =
          comp_x + measure_ui_text({composition_.text.data(), e}, kFontSize);
      canvas.stroke_line({x0, baseline + 3}, {x1, baseline + 3}, text_color,
                         span.thick_underline ? 2.0f : 1.0f);
    }
  } else {
    auto draw_mask = [&](size_t begin, size_t end, Color dot_color) {
      const float pitch = mask_pitch();
      const float origin = snap_to_device(text_x);
      const size_t first = codepoints_before(begin);
      const size_t last = codepoints_before(end);
      const float top = snap_to_device(s.h * 0.5f - kMaskDiameter * 0.5f);
      for (size_t i = first; i < last; ++i) {
        const float left = snap_to_device(
            origin + static_cast<float>(i) * pitch +
            (pitch - kMaskDiameter) * 0.5f);
        canvas.fill_rounded_rect({left, top, kMaskDiameter, kMaskDiameter},
                                 kMaskDiameter * 0.5f, dot_color);
      }
    };
    if (show_selection) {
      const size_t b = std::min(sel.begin, shown.size());
      const size_t e = std::min(sel.end, shown.size());
      const float x0 = text_x + offset_for(b);
      const float x1 = text_x + offset_for(e);
      canvas.fill_rect({x0, 5.0f, x1 - x0, s.h - 10.0f}, theme.accent_strong);
      if (password_) {
        draw_mask(0, b, text_color);
        draw_mask(b, e, theme.titlebar_text);
        draw_mask(e, shown.size(), text_color);
      } else {
        canvas.draw_text({shown.data(), b}, {text_x, baseline}, kFontSize,
                         text_color);
        canvas.draw_text({shown.data() + b, e - b}, {x0, baseline}, kFontSize,
                         theme.titlebar_text);
        canvas.draw_text({shown.data() + e, shown.size() - e}, {x1, baseline},
                         kFontSize, text_color);
      }
    } else if (password_) {
      draw_mask(0, shown.size(), text_color);
    } else {
      canvas.draw_text(shown, {text_x, baseline}, kFontSize, text_color);
    }
  }

  if (enabled_ && focused_ && caret_visible_) {
    float cx = text_x + offset_for(caret);
    if (composing_) {
      const size_t cc =
          std::min(composition_.caret, composition_.text.size());
      cx += measure_ui_text({composition_.text.data(), cc}, kFontSize);
    }
    canvas.stroke_line({cx, 5}, {cx, s.h - 5}, theme.text, 1.0f);
  }
  canvas.pop_clip();
}

void TextField::insert_text(std::string_view utf8, bool coalesce_typing) {
  if (!edit_.insert_text(utf8, coalesce_typing)) return;
  scroll_to_caret();
  changed();
}

void TextField::copy_selection() const {
  if (password_) return;  // never expose a password via the clipboard
  const Range sel = selection();
  if (sel.begin != sel.end && clipboard_) {
    const std::string& s = edit_.text();
    clipboard_->set_text({s.data() + sel.begin, sel.end - sel.begin});
  }
}

void TextField::cut_selection() {
  if (password_) return;  // never expose a password via the clipboard
  if (selection().begin == selection().end) return;
  copy_selection();
  if (edit_.erase_selection()) {
    scroll_to_caret();
    changed();
  }
}

void TextField::paste() {
  if (!clipboard_) return;
  std::string clip = clipboard_->get_text();
  if (clip.empty()) return;
  // Single-line field: flatten line breaks.
  std::string flat;
  flat.reserve(clip.size());
  for (char ch : clip) {
    if (ch == '\r' || ch == '\n') break;
    flat += ch;
  }
  insert_text(flat, false);
}

void TextField::move_caret(size_t pos, bool selecting) {
  edit_.set_caret(pos, selecting);
  scroll_to_caret();
  a11y::notify(*this, a11y::Change::Text);
  invalidate();
}

bool TextField::replace(Range range, std::string_view utf8) {
  if (composing_) ime_composition_cancel();
  if (!edit_.replace_range(range.begin, range.end, utf8)) return false;
  scroll_to_caret();
  changed();
  return true;
}

void TextField::set_caret(size_t pos, bool selecting) {
  move_caret(pos, selecting);
}

size_t TextField::index_at(float local_x) const {
  const float x = local_x - padding_ + scroll_x_;
  if (password_) {
    const float pitch = mask_pitch();
    const size_t count = codepoint_count();
    for (size_t i = 0; i < count; ++i) {
      if (x < (static_cast<float>(i) + 0.5f) * pitch)
        return byte_of_codepoint(i);
    }
    return edit_.text().size();
  }
  const std::string shown = displayed_text();
  size_t i = 0;
  float prev_w = 0;
  while (i < shown.size()) {
    const size_t next = i + text::utf8::decode_cp(shown, i).len;
    float w = measure_ui_text({shown.data(), next}, kFontSize);
    if (x < (prev_w + w) / 2) return i;
    prev_w = w;
    i = next;
  }
  return edit_.text().size();
}

void TextField::scroll_to_caret() {
  float content_w = size().w - 2 * padding_;
  if (content_w <= 0) return;
  float total = offset_for(edit_.text().size());
  if (total <= content_w) {
    scroll_x_ = 0;
    return;
  }
  float cx = offset_for(edit_.caret());
  if (cx - scroll_x_ > content_w) scroll_x_ = cx - content_w;
  if (cx - scroll_x_ < 0) scroll_x_ = cx;
  // Deleting text must not leave blank space after its end.
  scroll_x_ = std::min(scroll_x_, total - content_w);
}

void TextField::changed() {
  a11y::notify(*this, a11y::Change::Value | a11y::Change::Text);
  invalidate();
  if (on_changed_) {
    const auto cb = on_changed_;
    const std::string text = edit_.text();
    cb(text);
  }
}

}  // namespace kumiko
