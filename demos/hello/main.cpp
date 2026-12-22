// Kumiko Kit spike M1 demo: a mini browser-chrome window.
// Demonstrates: windowing, owner-drawn chrome, mouse hit-testing, keyboard
// text input, focus, DPI-aware rendering — all through the kumikokit API.

#include <cstdio>
#include <string>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/window.h"

#ifndef KUMIKOKIT_PLATFORM_NAME
#define KUMIKOKIT_PLATFORM_NAME "unknown"
#endif

namespace {

using kumiko::Canvas;
using kumiko::Color;
using kumiko::KeyEvent;
using kumiko::KeyKind;
using kumiko::MouseEvent;
using kumiko::MouseKind;
using kumiko::Point;
using kumiko::Rect;
using kumiko::Size;

const Color kChrome{243, 243, 243, 255};
const Color kChromeEdge{214, 214, 214, 255};
const Color kText{32, 32, 32, 255};
const Color kTextDim{117, 117, 117, 255};
const Color kAccent{11, 87, 208, 255};
const Color kBtnHover{224, 224, 224, 255};
const Color kBtnDown{200, 200, 200, 255};
const Color kContent{250, 250, 252, 255};

constexpr float kToolbarH = 46;
constexpr float kStatusH = 26;

void utf8_append(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out += static_cast<char>(cp);
  } else if (cp < 0x800) {
    out += static_cast<char>(0xC0 | (cp >> 6));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out += static_cast<char>(0xE0 | (cp >> 12));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  } else {
    out += static_cast<char>(0xF0 | (cp >> 18));
    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out += static_cast<char>(0x80 | (cp & 0x3F));
  }
}

enum class Hot { None, Back, Fwd, Address };

class HelloWindow final : public kumiko::WindowDelegate {
 public:
  void on_paint(Canvas& c) override {
    Size s = window_->client_size();

    // Content area.
    c.fill_rect({0, 0, s.w, s.h}, kContent);
    const char* title = "Kumiko Kit spike M1 - " KUMIKOKIT_PLATFORM_NAME " backend";
    char info[128];
    snprintf(info, sizeof(info), "client %.0fx%.0f logical, scale %.2fx",
             s.w, s.h, window_->scale_factor());
    float tw = c.measure_text(title, 20);
    float cx = (s.w - tw) / 2;
    float cy = kToolbarH + (s.h - kToolbarH - kStatusH) / 2;
    c.draw_text(title, {cx, cy}, 20, kText);
    float iw = c.measure_text(info, 13);
    c.draw_text(info, {(s.w - iw) / 2, cy + 26}, 13, kTextDim);

    paint_toolbar(c, s);
    paint_statusbar(c, s);
  }

  void paint_toolbar(Canvas& c, Size s) {
    c.fill_rect(toolbar_rect(s), kChrome);
    c.stroke_line({0, kToolbarH - 0.5f}, {s.w, kToolbarH - 0.5f}, kChromeEdge);

    draw_nav_button(c, back_rect(), Hot::Back, "\xe2\x86\x90");  // ←
    draw_nav_button(c, fwd_rect(), Hot::Fwd, "\xe2\x86\x92");    // →

    // Address field.
    Rect addr = address_rect(s);
    c.fill_rounded_rect(addr, 16, kumiko::colors::kWhite);
    c.stroke_rect(addr, address_focused_ ? kAccent : kChromeEdge,
                  address_focused_ ? 2.0f : 1.0f);
    const float kPad = 14;
    float baseline = addr.y + (addr.h + 13 * 0.35f) / 2 + 4;
    if (address_text_.empty()) {
      c.draw_text("Search or enter address", {addr.x + kPad, baseline}, 13,
                  kTextDim);
    } else {
      c.draw_text(address_text_, {addr.x + kPad, baseline}, 13, kText);
    }
    if (address_focused_) {
      std::string up_to_caret = address_text_.substr(0, caret_bytes_);
      float caret_x = addr.x + kPad + c.measure_text(up_to_caret, 13);
      c.stroke_line({caret_x, addr.y + 8}, {caret_x, addr.bottom() - 8},
                    kText, 1.0f);
    }
  }

  void draw_nav_button(Canvas& c, Rect r, Hot id, const char* glyph) {
    Color bg = (pressed_ == id)    ? kBtnDown
               : (hovered_ == id)  ? kBtnHover
                                   : Color{0, 0, 0, 0};
    if (bg.a) c.fill_rounded_rect(r, r.h / 2, bg);
    float gw = c.measure_text(glyph, 18);
    c.draw_text(glyph, {r.x + (r.w - gw) / 2, r.y + r.h / 2 + 6.5f}, 18,
                kText);
  }

  void paint_statusbar(Canvas& c, Size s) {
    Rect bar{0, s.h - kStatusH, s.w, kStatusH};
    c.fill_rect(bar, kChrome);
    c.stroke_line({0, bar.y + 0.5f}, {s.w, bar.y + 0.5f}, kChromeEdge);
    c.draw_text(status_, {10, bar.y + 17}, 12, kTextDim);
  }

  Rect toolbar_rect(Size s) const { return {0, 0, s.w, kToolbarH}; }
  Rect back_rect() const { return {8, 7, 32, 32}; }
  Rect fwd_rect() const { return {46, 7, 32, 32}; }
  Rect address_rect(Size s) const {
    return {86, 7, s.w - 86 - 12, 32};
  }

  Hot hit_test(Point p, Size s) {
    if (back_rect().contains(p)) return Hot::Back;
    if (fwd_rect().contains(p)) return Hot::Fwd;
    if (address_rect(s).contains(p)) return Hot::Address;
    return Hot::None;
  }

  void on_resize(Size) override { window_->invalidate(); }

  void on_mouse(const MouseEvent& e) override {
    Size s = window_->client_size();
    switch (e.kind) {
      case MouseKind::Move: {
        Hot h = hit_test(e.pos, s);
        if (h != hovered_) {
          hovered_ = h;
          window_->invalidate();
        }
        break;
      }
      case MouseKind::Leave:
        if (hovered_ != Hot::None) {
          hovered_ = Hot::None;
          window_->invalidate();
        }
        break;
      case MouseKind::Down: {
        pressed_ = hit_test(e.pos, s);
        bool focus = pressed_ == Hot::Address;
        if (focus != address_focused_) {
          address_focused_ = focus;
          if (focus) caret_bytes_ = address_text_.size();
        }
        if (pressed_ == Hot::None && focus) pressed_ = Hot::None;
        set_status(focus ? "address field focused" : "");
        window_->invalidate();
        break;
      }
      case MouseKind::Up: {
        Hot released = hit_test(e.pos, s);
        if (pressed_ == Hot::Back && released == Hot::Back)
          set_status("back pressed");
        if (pressed_ == Hot::Fwd && released == Hot::Fwd)
          set_status("forward pressed");
        pressed_ = Hot::None;
        window_->invalidate();
        break;
      }
      case MouseKind::Wheel:
        set_status("wheel " + std::to_string(e.wheel_delta));
        window_->invalidate();
        break;
    }
  }

  void on_key(const KeyEvent& e) override {
    if (!address_focused_) return;
    if (e.kind == KeyKind::Char) {
      char buf[4];
      std::string tmp;
      utf8_append(tmp, e.ch);
      address_text_.insert(caret_bytes_, tmp);
      caret_bytes_ += tmp.size();
      set_status("");
      window_->invalidate();
      return;
    }
    if (e.kind != KeyKind::Down) return;
    switch (e.vk) {
      case kumiko::kKeyBackspace:
        if (caret_bytes_ > 0) {
          size_t prev = caret_bytes_ - 1;
          while (prev > 0 && (address_text_[prev] & 0xC0) == 0x80) --prev;
          address_text_.erase(prev, caret_bytes_ - prev);
          caret_bytes_ = prev;
        }
        break;
      case kumiko::kKeyLeft:
        if (caret_bytes_ > 0) --caret_bytes_;
        break;
      case kumiko::kKeyRight:
        if (caret_bytes_ < address_text_.size()) ++caret_bytes_;
        break;
      case kumiko::kKeyHome:
        caret_bytes_ = 0;
        break;
      case kumiko::kKeyEnd:
        caret_bytes_ = address_text_.size();
        break;
      case kumiko::kKeyEnter:
        set_status("navigate: " + address_text_);
        break;
      case kumiko::kKeyEscape:
        address_text_.clear();
        caret_bytes_ = 0;
        address_focused_ = false;
        set_status("");
        break;
      default:
        return;
    }
    window_->invalidate();
  }

  bool on_close_requested() override { return true; }

  void set_status(std::string s) { status_ = std::move(s); }

  kumiko::Window* window_ = nullptr;

 private:
  std::string address_text_;
  size_t caret_bytes_ = 0;
  bool address_focused_ = false;
  Hot hovered_ = Hot::None;
  Hot pressed_ = Hot::None;
  std::string status_;
};

}  // namespace

int main() {
  HelloWindow delegate;
  kumiko::WindowDesc desc;
  desc.title = "Kumiko Kit Hello - M1 spike";
  auto window = kumiko::Window::create(desc, delegate);
  if (!window) {
    fprintf(stderr, "failed to create window\n");
    return 1;
  }
  delegate.window_ = window.get();
  window->show();
  return kumiko::run();
}
