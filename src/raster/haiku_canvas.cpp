#include "haiku_canvas.h"

#include <GradientLinear.h>

#include <algorithm>
#include <cmath>

#include "image_impl.h"

namespace kumiko {

namespace {

// Synthetic oblique angle in degrees (90 is upright, smaller leans right).
constexpr float kSyntheticShear = 78.0f;

// Fills and clips take an inclusive BRect: device pixels [x0, x1) are
// covered by BRect(x0, y0, x1 - 1, y1 - 1).
BRect to_haiku(const raster::PixelRect& p) {
  return BRect(p.x0, p.y0, p.x1 - 1, p.y1 - 1);
}

rgb_color to_haiku(Color c) { return rgb_color{c.r, c.g, c.b, c.a}; }

// Haiku composites bitmaps as straight alpha while Blend2D decodes to
// premultiplied, so the channels are expanded before blitting.
uint32_t unpremultiply(uint32_t px) {
  const uint32_t a = (px >> 24) & 0xFF;
  if (a == 0 || a == 255) return px;
  auto expand = [a](uint32_t c) {
    return std::min<uint32_t>(255, (c * 255 + a / 2) / a);
  };
  return (a << 24) | (expand((px >> 16) & 0xFF) << 16) |
         (expand((px >> 8) & 0xFF) << 8) | expand(px & 0xFF);
}

}  // namespace

HaikuCanvas::HaikuCanvas() = default;

HaikuCanvas::~HaikuCanvas() {
  set_ui_text_measurer(nullptr);
  release();
}

void HaikuCanvas::release() {
  if (locked_) {
    pop_states();
    view_->Sync();
    bitmap_->Unlock();
    locked_ = false;
  }
  if (view_) {
    bitmap_->RemoveChild(view_);
    delete view_;
    view_ = nullptr;
  }
  delete bitmap_;
  bitmap_ = nullptr;
  state_depth_ = 0;
}

bool HaikuCanvas::attach(int width_px, int height_px, float scale) {
  scale_ = scale > 0 ? scale : 1.0f;
  set_ui_scale(scale_);
  set_ui_text_measurer(this);
  if (width_px <= 0 || height_px <= 0) return false;
  if (bitmap_ && width_px == width_px_ && height_px == height_px_) return true;

  release();
  // The surface stays opaque: translucent draws blend onto it, and an
  // alpha channel here would only be composited against the desktop.
  bitmap_ = new BBitmap(BRect(0, 0, width_px - 1, height_px - 1), B_RGB32,
                        true);
  if (!bitmap_->IsValid()) {
    delete bitmap_;
    bitmap_ = nullptr;
    width_px_ = height_px_ = 0;
    return false;
  }
  view_ = new BView(bitmap_->Bounds(), "kumikokit_offscreen",
                    B_FOLLOW_ALL_SIDES, B_WILL_DRAW);
  bitmap_->AddChild(view_);
  // Damage-tracked painting keeps this surface across frames, so a new one
  // must not expose whatever the allocator handed back.
  bitmap_->Lock();
  view_->SetDrawingMode(B_OP_COPY);
  view_->SetHighColor(0, 0, 0, 255);
  view_->FillRect(bitmap_->Bounds());
  view_->Sync();
  bitmap_->Unlock();
  width_px_ = width_px;
  height_px_ = height_px;
  return true;
}

void HaikuCanvas::pop_states() {
  while (state_depth_ > 0) {
    view_->PopState();
    --state_depth_;
  }
}

void HaikuCanvas::begin_frame() {
  if (!bitmap_ || !view_) return;
  if (!bitmap_->Lock()) return;
  locked_ = true;
  // An unbalanced push_clip in a previous frame must not leak its clip.
  pop_states();
  saved_.clear();
  space_ = raster::DeviceSpace{scale_, scale_, 0.0, 0.0};
  // B_OP_COPY writes the color's alpha instead of blending it; this pair is
  // the only combination that composites solid colors exactly.
  view_->SetDrawingMode(B_OP_ALPHA);
  view_->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_COMPOSITE_SOURCE_OVER);
  view_->SetPenSize(1.0f);
  view_->SetHighColor(0, 0, 0, 255);
  view_->SetLowColor(255, 255, 255, 255);
}

void HaikuCanvas::end_frame() {
  if (!ready()) return;
  pop_states();
  // Drawing is deferred to the app server, so the bits are only current
  // after a sync.
  view_->Sync();
  bitmap_->Unlock();
  locked_ = false;
}

void HaikuCanvas::set_color(Color c) {
  view_->SetHighColor(to_haiku(c));
  view_->SetLowColor(to_haiku(c));
}

void HaikuCanvas::set_pen(Color c, double width) {
  view_->SetHighColor(to_haiku(c));
  view_->SetPenSize(width);
}

const HaikuCanvas::TextFont* HaikuCanvas::font_for(const FontSpec& font) {
  // Metrics use the same whole-pixel font size painting uses, so layout,
  // hit-testing and carets agree with the glyphs that get drawn.
  const float px = raster::device_font_size(font.size, scale_);
  const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                   font.monospace, font.italic);
  auto it = fonts_.find(key);
  if (it != fonts_.end()) return &it->second;

  TextFont tf;
  const BFont* base = font.monospace
                          ? be_fixed_font
                          : (font.bold ? be_bold_font : be_plain_font);
  tf.font = *base;
  if (font.monospace && font.bold) tf.font.SetFace(B_BOLD_FACE);
  if (font.italic) {
    const uint16 bold = (tf.font.Face() & B_BOLD_FACE);
    const uint16 desired = bold | B_ITALIC_FACE;
    tf.font.SetFace(desired);
    if ((tf.font.Face() & B_ITALIC_FACE) == 0) {
      // No italic face installed: keep the upright face and slant it.
      if (font.bold) tf.font.SetFace(B_BOLD_FACE);
      tf.font.SetShear(kSyntheticShear);
    }
  }
  tf.font.SetSize(px);
  font_height height;
  tf.font.GetHeight(&height);
  tf.line_height_px = static_cast<float>(
      std::round(height.ascent + height.descent + height.leading));
  return &fonts_.emplace(key, std::move(tf)).first->second;
}

void HaikuCanvas::fill_rect(const Rect& r, Color c) {
  if (!ready() || r.is_empty()) return;
  raster::PixelRect p = space_.snap(r);
  // Hairlines (separators, bevel edges) must survive snapping.
  if (p.w() <= 0) p.x1 = p.x0 + 1;
  if (p.h() <= 0) p.y1 = p.y0 + 1;
  set_color(c);
  view_->FillRect(to_haiku(p));
}

void HaikuCanvas::stroke_rect(const Rect& r, Color c, float width) {
  if (!ready() || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  set_pen(c, w);
  // The pen is centered on the path, so insetting by half the width keeps
  // the border inside the snapped edges and on whole pixels.
  view_->StrokeRect(BRect(outer.x0 + w / 2, outer.y0 + w / 2,
                          outer.x1 - w / 2, outer.y1 - w / 2));
}

void HaikuCanvas::fill_rounded_rect(const Rect& r, float radius, Color c) {
  if (!ready() || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  set_color(c);
  view_->FillRoundRect(to_haiku(p), rad, rad);
}

void HaikuCanvas::stroke_rounded_rect(const Rect& r, float radius, Color c,
                                      float width) {
  if (!ready() || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  set_pen(c, w);
  // Unlike StrokeRect, the pen is drawn outside the rect it is given, so
  // the path is the snapped rect inset by one stroke width and the radius
  // shrinks by the same amount to keep the outer corner.
  const double inner = std::max(0.0, rad - w);
  view_->StrokeRoundRect(
      BRect(outer.x0 + w, outer.y0 + w, outer.x1 - w, outer.y1 - w), inner,
      inner);
}

void HaikuCanvas::fill_rounded_rect_gradient(const Rect& r, float radius,
                                             Color top, Color bottom) {
  if (!ready() || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  // The stops sit on the first and last row centers, so both ends of the
  // rect show their color exactly. Stop offsets are on [0..255] in this
  // Haiku version, not fractions.
  BGradientLinear gradient(BPoint(p.x0, p.y0), BPoint(p.x0, p.y1 - 1));
  gradient.AddColor(to_haiku(top), 0.0f);
  gradient.AddColor(to_haiku(bottom), 255.0f);
  view_->FillRoundRect(to_haiku(p), rad, rad, gradient);
}

void HaikuCanvas::stroke_line(Point a, Point b, Color c, float width) {
  if (!ready()) return;
  const double w = raster::device_stroke_width(width, space_.scale());
  const double ax = space_.x(a.x, a.y), ay = space_.y(a.x, a.y);
  const double bx = space_.x(b.x, b.y), by = space_.y(b.x, b.y);
  if (std::fabs(ay - by) < 0.01) {
    // Axis-aligned lines are the common chrome case (separators, bevel
    // edges): fill a whole-pixel band instead of stroking a path that
    // would straddle two rows.
    const double y0 = std::round(ay - w / 2);
    const double x0 = std::round(std::min(ax, bx));
    const double x1 = std::round(std::max(ax, bx));
    if (x1 <= x0) return;
    set_color(c);
    view_->FillRect(BRect(x0, y0, x1 - 1, y0 + w - 1));
  } else if (std::fabs(ax - bx) < 0.01) {
    const double x0 = std::round(ax - w / 2);
    const double y0 = std::round(std::min(ay, by));
    const double y1 = std::round(std::max(ay, by));
    if (y1 <= y0) return;
    set_color(c);
    view_->FillRect(BRect(x0, y0, x0 + w - 1, y1 - 1));
  } else {
    set_pen(c, w);
    view_->StrokeLine(BPoint(std::round(ax), std::round(ay)),
                      BPoint(std::round(bx), std::round(by)));
  }
}

void HaikuCanvas::draw_text(std::string_view utf8, Point origin,
                            const FontSpec& font, Color c) {
  if (!ready() || utf8.empty()) return;
  const TextFont* tf = font_for(font);
  if (!tf) return;
  // A whole-pixel baseline keeps glyph stems from smearing.
  const double x = std::round(space_.x(origin.x, origin.y));
  const double y = std::round(space_.y(origin.x, origin.y));
  set_color(c);
  view_->SetFont(&tf->font);
  view_->DrawString(utf8.data(), static_cast<int32>(utf8.size()), BPoint(x, y));
}

float HaikuCanvas::measure(std::string_view utf8, const FontSpec& font) {
  const TextFont* tf = font_for(font);
  if (!tf || utf8.empty()) return 0;
  const float width =
      tf->font.StringWidth(utf8.data(), static_cast<int32>(utf8.size()));
  return width / scale_;
}

float HaikuCanvas::measure_text(std::string_view utf8, const FontSpec& font) {
  return measure(utf8, font);
}

float HaikuCanvas::line_height(const FontSpec& font) {
  const TextFont* tf = font_for(font);
  if (!tf) return font.size * 1.2f;
  return tf->line_height_px / scale_;
}

void HaikuCanvas::draw_image(const Image& img, const Rect& dest) {
  if (!ready() || img.empty() || dest.is_empty()) return;
  const raster::PixelRect p = space_.snap(dest);
  if (p.empty()) return;
  const BLImage& bl = img.impl_->image;
  BLImageData data;
  if (bl_image_get_data(&bl, &data) != BL_SUCCESS) return;
  BBitmap src(BRect(0, 0, bl.width() - 1, bl.height() - 1), B_RGBA32);
  if (!src.IsValid()) return;
  uint8_t* dst = static_cast<uint8_t*>(src.Bits());
  const int32 dst_stride = src.BytesPerRow();
  const uint8_t* src_px = static_cast<const uint8_t*>(data.pixel_data);
  const int width = static_cast<int>(bl.width());
  const int height = static_cast<int>(bl.height());
  for (int y = 0; y < height; ++y) {
    const uint32_t* in =
        reinterpret_cast<const uint32_t*>(src_px + y * data.stride);
    uint32_t* out = reinterpret_cast<uint32_t*>(dst + y * dst_stride);
    for (int x = 0; x < width; ++x) out[x] = unpremultiply(in[x]);
  }
  view_->DrawBitmap(&src, to_haiku(p));
}

void HaikuCanvas::push_clip(const Rect& r) {
  if (!ready()) return;
  view_->PushState();
  ++state_depth_;
  view_->ClipToRect(to_haiku(space_.snap_out(r)));
}

void HaikuCanvas::pop_clip() {
  if (!ready() || state_depth_ == 0) return;
  view_->PopState();
  --state_depth_;
}

void HaikuCanvas::save() { saved_.push_back(space_); }

void HaikuCanvas::restore() {
  if (saved_.empty()) return;
  space_ = saved_.back();
  saved_.pop_back();
}

void HaikuCanvas::translate(Point d) {
  // Whole-pixel offsets keep the whole subtree crisp; a fractional view
  // origin blurs every child drawn below it.
  space_.tx += std::round(space_.sx * d.x);
  space_.ty += std::round(space_.sy * d.y);
}

}  // namespace kumiko
