#include "haiku_canvas.h"

#include <Application.h>
#include <GradientLinear.h>
#include <Shape.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "font_family_backend.h"
#include "font_style_choice.h"
#include "image_impl.h"
#include "platform_text.h"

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

bool build_haiku_shape(BShape& shape, const Path& path,
                       const raster::DeviceSpace& space) {
  auto map = [&](Point p) {
    return BPoint(space.x(p.x, p.y), space.y(p.x, p.y));
  };
  for (const Path::Step& step : path.steps()) {
    switch (step.kind) {
      case Path::Kind::Move:
        if (shape.MoveTo(map(step.p0)) != B_OK) return false;
        break;
      case Path::Kind::Line:
        if (shape.LineTo(map(step.p0)) != B_OK) return false;
        break;
      case Path::Kind::Cubic:
        if (shape.BezierTo(map(step.p0), map(step.p1), map(step.p2)) != B_OK)
          return false;
        break;
      case Path::Kind::Close:
        if (shape.Close() != B_OK) return false;
        break;
    }
  }
  return true;
}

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

bool ascii_iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

std::string_view c_string_view(const char* text, size_t max_length) {
  size_t length = 0;
  while (length < max_length && text[length] != '\0') ++length;
  return {text, length};
}

std::string_view haiku_family_view(const font_family& family) {
  return c_string_view(family, B_FONT_FAMILY_LENGTH);
}

std::string_view haiku_style_view(const font_style& style) {
  return c_string_view(style, B_FONT_STYLE_LENGTH);
}

bool find_haiku_family(std::string_view requested, std::string* canonical) {
  if (!be_app || requested.empty()) return false;
  const int32 count = count_font_families();
  if (count <= 0) return false;
  for (int32 i = 0; i < count; ++i) {
    font_family family{};
    if (get_font_family(i, &family, nullptr) != B_OK) continue;
    const std::string_view name = haiku_family_view(family);
    if (!ascii_iequals(name, requested)) continue;
    if (canonical) canonical->assign(name);
    return true;
  }
  return false;
}

struct HaikuStyle {
  std::string name;
  uint16 flags = 0;
};

bool build_named_haiku_font(const FontSpec& font, float px, BFont* out,
                            float* line_height_px) {
  std::string canonical;
  bool found_family = false;
  for (const std::string& name : font.family.names()) {
    if (find_haiku_family(name, &canonical)) {
      found_family = true;
      break;
    }
  }
  if (!found_family) return false;

  font_family family{};
  const size_t copy_length =
      std::min(canonical.size(), static_cast<size_t>(B_FONT_FAMILY_LENGTH));
  std::memcpy(family, canonical.data(), copy_length);
  family[copy_length] = '\0';
  const int32 style_count = count_font_styles(family);
  if (style_count <= 0) return false;

  std::vector<HaikuStyle> styles;
  for (int32 i = 0; i < style_count; ++i) {
    font_style style_name{};
    uint16 face = 0;
    if (get_font_style(family, i, &style_name, &face, nullptr) != B_OK)
      continue;
    HaikuStyle style;
    style.name.assign(haiku_style_view(style_name));
    style.flags = face;
    styles.push_back(std::move(style));
  }
  if (styles.empty()) return false;

  std::vector<raster::FontStyleOption> options;
  options.reserve(styles.size());
  for (const HaikuStyle& style : styles)
    options.push_back({style.name, style.flags});
  const raster::FontStyleChoice choice =
      raster::choose_font_style(options, font.bold, font.italic);
  if (choice.index >= styles.size()) return false;
  const HaikuStyle& style = styles[choice.index];

  BFont built;
  if (be_plain_font) built = *be_plain_font;
  if (built.SetFamilyAndStyle(canonical.c_str(), style.name.c_str()) != B_OK)
    return false;
  font_family actual_family{};
  font_style actual_style{};
  built.GetFamilyAndStyle(&actual_family, &actual_style);
  if (!ascii_iequals(haiku_family_view(actual_family), canonical) ||
      !ascii_iequals(haiku_style_view(actual_style), style.name))
    return false;
  if (font.italic && !choice.italic) built.SetShear(kSyntheticShear);
  built.SetSize(px);
  font_height height{};
  built.GetHeight(&height);
  const float line = static_cast<float>(
      std::round(height.ascent + height.descent + height.leading));
  if (!std::isfinite(line) || line <= 0.0f) return false;
  *out = built;
  *line_height_px = line;
  return true;
}

// System font globals are only initialized while a BApplication exists.
bool build_haiku_font(const FontSpec& font, float px, BFont* out,
                      float* line_height_px) {
  if (!be_app) return false;
  if (!font.family.is_default() &&
      build_named_haiku_font(font, px, out, line_height_px))
    return true;
  const BFont* base = font.monospace
                          ? be_fixed_font
                          : (font.bold ? be_bold_font : be_plain_font);
  if (!base) return false;
  BFont built = *base;
  if (font.monospace && font.bold) built.SetFace(B_BOLD_FACE);
  if (font.italic) {
    const uint16 bold = (built.Face() & B_BOLD_FACE);
    const uint16 desired = bold | B_ITALIC_FACE;
    built.SetFace(desired);
    if ((built.Face() & B_ITALIC_FACE) == 0) {
      // No italic face installed: keep the upright face and slant it.
      if (font.bold) built.SetFace(B_BOLD_FACE);
      built.SetShear(kSyntheticShear);
    }
  }
  built.SetSize(px);
  font_height height{};
  built.GetHeight(&height);
  const float line = static_cast<float>(
      std::round(height.ascent + height.descent + height.leading));
  if (!std::isfinite(line) || line <= 0.0f) return false;
  *out = built;
  *line_height_px = line;
  return true;
}

}  // namespace

namespace raster {

bool haiku_font_family_installed(std::string_view name) {
  if (!be_app || name.empty()) return false;
  return find_haiku_family(name, nullptr);
}

}  // namespace raster

HaikuCanvas::HaikuCanvas() = default;

HaikuCanvas::~HaikuCanvas() { release(); }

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
                                   font.monospace, font.italic,
                                   font.family.id());
  auto it = fonts_.find(key);
  if (it != fonts_.end()) return &it->second;

  TextFont tf;
  if (!build_haiku_font(font, px, &tf.font, &tf.line_height_px)) return nullptr;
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

void HaikuCanvas::fill_path(const Path& path, Color c) {
  if (!ready() || path.empty()) return;
  BShape shape;
  if (!build_haiku_shape(shape, path, space_)) return;
  view_->PushState();
  view_->MovePenTo(BPoint(0, 0));
  view_->SetFillRule(B_NONZERO);
  set_color(c);
  view_->FillShape(&shape);
  view_->PopState();
}

void HaikuCanvas::stroke_path(const Path& path, Color c, float width) {
  if (!ready() || path.empty() || !(width > 0.0f)) return;
  double w = static_cast<double>(width) * space_.scale();
  if (w < 1.0) w = 1.0;
  BShape shape;
  if (!build_haiku_shape(shape, path, space_)) return;
  view_->PushState();
  view_->MovePenTo(BPoint(0, 0));
  view_->SetFillRule(B_NONZERO);
  view_->SetLineMode(B_BUTT_CAP, B_ROUND_JOIN);
  set_pen(c, w);
  view_->StrokeShape(&shape);
  view_->PopState();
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

float HaikuCanvas::measure_text(std::string_view utf8, const FontSpec& font) {
  const TextFont* tf = font_for(font);
  if (!tf || utf8.empty()) return 0;
  const float width =
      tf->font.StringWidth(utf8.data(), static_cast<int32>(utf8.size()));
  return width / scale_;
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

#if KUMIKOKIT_HAIKU_NATIVE_CANVAS
namespace {

// Process-lifetime BFont metrics, independent of paint canvases. All calls
// are serialized because BFont caches height on first query and the cache
// maps are shared; local AppServerLinks make the app_server calls themselves
// safe from any thread once be_app exists.
class HaikuMetrics {
 public:
  bool measure(std::string_view utf8, const FontSpec& font, float scale,
               float* width) {
    if (!(scale > 0.0f)) scale = 1.0f;
    std::lock_guard<std::mutex> lock(mu_);
    if (!sync_application()) return false;
    if (utf8.empty()) {
      *width = 0.0f;
      return true;
    }
    const HaikuFontData* tf = font_for(font, scale);
    if (!tf) return false;
    const float measured =
        tf->font.StringWidth(utf8.data(), static_cast<int32>(utf8.size()));
    if (!std::isfinite(measured)) return false;
    *width = measured / scale;
    return true;
  }

  bool line_height(const FontSpec& font, float scale, float* height) {
    if (!(scale > 0.0f)) scale = 1.0f;
    std::lock_guard<std::mutex> lock(mu_);
    if (!sync_application()) return false;
    const HaikuFontData* tf = font_for(font, scale);
    if (!tf) return false;
    *height = tf->line_height_px / scale;
    return true;
  }

 private:
  struct HaikuFontData {
    BFont font;
    float line_height_px = 0.0f;
  };

  bool sync_application() {
    if (!be_app) {
      app_ = nullptr;
      fonts_.clear();
      return false;
    }
    if (app_ != be_app) {
      app_ = be_app;
      fonts_.clear();
    }
    return true;
  }

  const HaikuFontData* font_for(const FontSpec& font, float scale) {
    const float px = raster::device_font_size(font.size, scale);
    const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                     font.monospace, font.italic,
                                     font.family.id());
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return &it->second;
    HaikuFontData built;
    if (!build_haiku_font(font, px, &built.font, &built.line_height_px))
      return nullptr;
    return &fonts_.emplace(key, std::move(built)).first->second;
  }

  std::mutex mu_;
  const BApplication* app_ = nullptr;
  std::map<std::tuple<int, bool, bool, bool, uint32_t>, HaikuFontData>
      fonts_;
};

HaikuMetrics& haiku_metrics() {
  static HaikuMetrics* metrics = new HaikuMetrics();
  return *metrics;
}

}  // namespace

namespace raster {

bool native_measure_text(std::string_view utf8, const FontSpec& font,
                         float scale, float* width) {
  return haiku_metrics().measure(utf8, font, scale, width);
}

bool native_line_height(const FontSpec& font, float scale, float* height) {
  return haiku_metrics().line_height(font, scale, height);
}

}  // namespace raster
#else
namespace raster {

bool native_measure_text(std::string_view, const FontSpec&, float, float*) {
  return false;
}

bool native_line_height(const FontSpec&, float, float*) { return false; }

}  // namespace raster
#endif

}  // namespace kumiko
