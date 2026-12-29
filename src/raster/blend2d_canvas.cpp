#include "blend2d_canvas.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

#include "device_space.h"
#include "image_impl.h"
#include "kumikokit/app.h"
#include "kumikokit/measure.h"
#include "platform_text.h"

namespace kumiko {

namespace {

BLRgba32 to_bl(Color c) { return BLRgba32(c.r, c.g, c.b, c.a); }

BLRect to_bl(const raster::PixelRect& p) {
  return BLRect(p.x0, p.y0, p.w(), p.h());
}

// The view tree only applies uniform scale and translation, so the
// transform reduces to per-axis scale plus offset.
raster::DeviceSpace device_space(const BLContext& ctx) {
  const BLMatrix2D m = ctx.final_transform();
  return raster::DeviceSpace{m.m00, m.m11, m.m20, m.m21};
}

// Draws with the user transform dropped so geometry and glyphs are
// rasterized in device pixels. Clips are stored in device space by
// Blend2D, so the active clip survives the transform reset.
template <typename Fn>
void in_device_space(BLContext& ctx, Fn&& fn) {
  ctx.save();
  ctx.reset_transform();
  fn();
  ctx.restore();
}

// 0 means not published yet; ui_scale() then reads the main display scale.
std::atomic<float> g_ui_scale{0.0f};
std::mutex g_ui_scale_mutex;
std::atomic<TextMeasurer*> g_ui_measurer{nullptr};
std::mutex g_measure_fallback_mutex;

// Synthetic oblique shear applied to the upright face when no italic face
// is installed. Device y grows downward, so a negative x-per-y shear leans
// ascenders to the right.
constexpr float kSyntheticSlant = -0.2f;

int role_for(bool bold, bool monospace, bool italic) {
  if (monospace) {
    if (bold && italic)
      return static_cast<int>(platform::FontRole::kMonospaceBoldItalic);
    if (bold) return static_cast<int>(platform::FontRole::kMonospaceBold);
    if (italic) return static_cast<int>(platform::FontRole::kMonospaceItalic);
    return static_cast<int>(platform::FontRole::kMonospace);
  }
  if (bold && italic) return static_cast<int>(platform::FontRole::kBoldItalic);
  if (bold) return static_cast<int>(platform::FontRole::kBold);
  if (italic) return static_cast<int>(platform::FontRole::kItalic);
  return static_cast<int>(platform::FontRole::kRegular);
}

struct FaceCandidate {
  int role = 0;
  bool synthetic_italic = false;
};

// Ordered face choices: the real requested face, then the corresponding
// upright face with synthetic slant, then progressively simpler faces.
// The last entry always resolves to the regular face.
int face_candidates(const FontSpec& font, FaceCandidate* out) {
  int count = 0;
  auto add = [&](bool bold, bool mono, bool italic, bool slant) {
    const int role = role_for(bold, mono, italic);
    for (int i = 0; i < count; ++i)
      if (out[i].role == role && out[i].synthetic_italic == slant) return;
    out[count++] = FaceCandidate{role, slant};
  };
  add(font.bold, font.monospace, font.italic, false);
  if (font.italic) add(font.bold, font.monospace, false, true);
  if (font.bold) add(false, font.monospace, font.italic, false);
  if (font.bold && font.italic)
    add(false, font.monospace, false, true);
  if (font.monospace) {
    add(font.bold, false, font.italic, false);
    if (font.italic) add(font.bold, false, false, true);
    if (font.bold) add(false, false, font.italic, false);
    if (font.bold && font.italic) add(false, false, false, true);
  }
  if (font.italic)
    add(false, false, false, true);
  else
    add(false, false, false, false);
  return count;
}

bool role_is_bold(int role) {
  const auto r = static_cast<platform::FontRole>(role);
  return r == platform::FontRole::kBold ||
         r == platform::FontRole::kBoldItalic ||
         r == platform::FontRole::kMonospaceBold ||
         r == platform::FontRole::kMonospaceBoldItalic;
}

bool role_is_italic(int role) {
  const auto r = static_cast<platform::FontRole>(role);
  return r == platform::FontRole::kItalic ||
         r == platform::FontRole::kBoldItalic ||
         r == platform::FontRole::kMonospaceItalic ||
         r == platform::FontRole::kMonospaceBoldItalic;
}

bool load_role_face(BLFontFace& face, int role) {
  BLFontData data;
  if (data.create_from_file(platform::ui_font_path(
          static_cast<platform::FontRole>(role)).c_str()) != BL_SUCCESS)
    return false;
  return raster::create_face_for_style(face, data, role_is_bold(role),
                                        role_is_italic(role));
}

}  // namespace

namespace raster {

bool create_face_for_style(BLFontFace& face, const BLFontData& data,
                           bool bold, bool italic) {
  if (!data.is_valid()) return false;
  uint32_t chosen = 0;
  if (data.is_collection()) {
    bool found = false;
    uint32_t best_distance = 0;
    const uint32_t target =
        bold ? static_cast<uint32_t>(BL_FONT_WEIGHT_BOLD)
             : static_cast<uint32_t>(BL_FONT_WEIGHT_NORMAL);
    for (uint32_t i = 0; i < data.face_count(); ++i) {
      BLFontFace candidate;
      if (candidate.create_from_data(data, i) != BL_SUCCESS) continue;
      const bool candidate_italic =
          candidate.style() != BL_FONT_STYLE_NORMAL;
      const bool candidate_bold =
          candidate.weight() >= BL_FONT_WEIGHT_SEMI_BOLD;
      if (candidate_italic != italic || candidate_bold != bold) continue;
      const uint32_t weight = candidate.weight();
      const uint32_t distance =
          weight > target ? weight - target : target - weight;
      if (!found || distance < best_distance) {
        found = true;
        chosen = i;
        best_distance = distance;
      }
    }
    if (!found) return false;
  }
  return face.create_from_data(data, chosen) == BL_SUCCESS;
}

}  // namespace raster

void set_ui_scale(float scale) {
  g_ui_scale.store(scale > 0 ? scale : 1.0f, std::memory_order_release);
}

float ui_scale() {
  float scale = g_ui_scale.load(std::memory_order_acquire);
  if (scale > 0.0f) return scale;
  std::lock_guard<std::mutex> lock(g_ui_scale_mutex);
  scale = g_ui_scale.load(std::memory_order_relaxed);
  if (scale > 0.0f) return scale;
  scale = platform::main_display_scale();
  if (!(scale > 0.0f)) scale = 1.0f;
  g_ui_scale.store(scale, std::memory_order_release);
  return scale;
}

Blend2DCanvas::Blend2DCanvas() = default;
Blend2DCanvas::~Blend2DCanvas() { end_frame(); }

bool Blend2DCanvas::set_default_font_path(std::string path) {
  const int role = static_cast<int>(platform::FontRole::kRegular);
  faces_[role].emplace();
  face_tried_[role] = true;
  BLFontData data;
  face_ok_[role] =
      data.create_from_file(path.c_str()) == BL_SUCCESS &&
      raster::create_face_for_style(*faces_[role], data, false, false);
  return face_ok_[role];
}

bool Blend2DCanvas::attach(int width_px, int height_px, float scale) {
  scale_ = scale > 0 ? scale : 1.0f;
  set_ui_scale(scale_);
  if (width_px == width_px_ && height_px == height_px_) return true;
  if (image_.create(width_px, height_px, BL_FORMAT_PRGB32) != BL_SUCCESS) {
    width_px_ = height_px_ = 0;
    return false;
  }
  // Damage-tracked painting keeps this surface across frames, so a new one
  // must not expose whatever the allocator handed back.
  BLContext clear(image_);
  clear.set_comp_op(BL_COMP_OP_SRC_COPY);
  clear.set_fill_style(BLRgba32(0, 0, 0, 255));
  clear.fill_all();
  width_px_ = width_px;
  height_px_ = height_px;
  return true;
}

void Blend2DCanvas::begin_frame() {
  ctx_.emplace(image_);
  ctx_->scale(scale_, scale_);
}

void Blend2DCanvas::end_frame() {
  if (ctx_) {
    ctx_->end();
    ctx_.reset();
  }
}

const BLFontFace* Blend2DCanvas::face_for(const FontSpec& font,
                                          bool* synthetic_italic) {
  if (synthetic_italic) *synthetic_italic = false;
  auto load = [&](int role) -> const BLFontFace* {
    if (!face_tried_[role]) {
      face_tried_[role] = true;
      faces_[role].emplace();
      face_ok_[role] = load_role_face(*faces_[role], role);
    }
    return face_ok_[role] ? &*faces_[role] : nullptr;
  };
  FaceCandidate candidates[12];
  const int count = face_candidates(font, candidates);
  for (int i = 0; i < count; ++i) {
    const FaceCandidate& candidate = candidates[i];
    if (const BLFontFace* face = load(candidate.role)) {
      if (synthetic_italic)
        *synthetic_italic = candidate.synthetic_italic;
      return face;
    }
  }
  return nullptr;
}

Blend2DCanvas::PreparedFont Blend2DCanvas::font_for(const FontSpec& font,
                                                    double scale) {
  PreparedFont out;
  bool synthetic = false;
  if (const BLFontFace* face = face_for(font, &synthetic))
    out.font.create_from_face(*face, raster::device_font_size(font.size, scale));
  out.synthetic_italic = synthetic;
  return out;
}

void Blend2DCanvas::fill_rect(const Rect& r, Color c) {
  if (r.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  raster::PixelRect p = d.snap(r);
  // Hairlines (separators, bevel edges) must survive snapping.
  if (p.w() <= 0) p.x1 = p.x0 + 1;
  if (p.h() <= 0) p.y1 = p.y0 + 1;
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_style(to_bl(c));
    ctx_->fill_rect(to_bl(p));
  });
}

void Blend2DCanvas::stroke_rect(const Rect& r, Color c, float width) {
  if (r.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect outer = d.snap(r);
  const double w = raster::device_stroke_width(width, d.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  in_device_space(*ctx_, [&] {
    ctx_->set_stroke_style(to_bl(c));
    ctx_->set_stroke_width(w);
    // The stroke is centered on the path, so insetting by half the width
    // keeps the border inside the snapped edges and on whole pixels.
    ctx_->stroke_rect(
        BLRect(outer.x0 + w / 2, outer.y0 + w / 2, outer.w() - w,
               outer.h() - w));
  });
}

void Blend2DCanvas::fill_rounded_rect(const Rect& r, float radius, Color c) {
  if (r.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect p = d.snap(r);
  if (p.empty()) return;
  const double rad = std::max(0.0, static_cast<double>(radius) * d.scale());
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_style(to_bl(c));
    ctx_->fill_round_rect(to_bl(p), rad);
  });
}

void Blend2DCanvas::stroke_rounded_rect(const Rect& r, float radius, Color c,
                                        float width) {
  if (r.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect outer = d.snap(r);
  const double w = raster::device_stroke_width(width, d.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  const double rad = std::max(0.0, static_cast<double>(radius) * d.scale());
  in_device_space(*ctx_, [&] {
    ctx_->set_stroke_style(to_bl(c));
    ctx_->set_stroke_width(w);
    ctx_->stroke_round_rect(
        BLRect(outer.x0 + w / 2, outer.y0 + w / 2, outer.w() - w,
               outer.h() - w),
        std::max(0.0, rad - w / 2));
  });
}

void Blend2DCanvas::fill_rounded_rect_gradient(const Rect& r, float radius,
                                               Color top, Color bottom) {
  if (r.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect p = d.snap(r);
  if (p.empty()) return;
  const double rad = std::max(0.0, static_cast<double>(radius) * d.scale());
  in_device_space(*ctx_, [&] {
    BLGradient gradient(
        BLLinearGradientValues(p.x0, p.y0, p.x0, p.y1));
    gradient.add_stop(0.0, to_bl(top));
    gradient.add_stop(1.0, to_bl(bottom));
    ctx_->set_fill_style(gradient);
    ctx_->fill_round_rect(to_bl(p), rad);
  });
}

void Blend2DCanvas::stroke_line(Point a, Point b, Color c, float width) {
  const raster::DeviceSpace d = device_space(*ctx_);
  const double w = raster::device_stroke_width(width, d.scale());
  const double ax = d.x(a.x, a.y), ay = d.y(a.x, a.y);
  const double bx = d.x(b.x, b.y), by = d.y(b.x, b.y);
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_style(to_bl(c));
    ctx_->set_stroke_style(to_bl(c));
    ctx_->set_stroke_width(w);
    if (std::fabs(ay - by) < 0.01) {
      // Axis-aligned lines are the common chrome case (separators, bevel
      // edges): fill a whole-pixel band instead of stroking a path that
      // would straddle two rows.
      const double y0 = std::round(ay - w / 2);
      const double x0 = std::round(std::min(ax, bx));
      const double x1 = std::round(std::max(ax, bx));
      if (x1 > x0) ctx_->fill_rect(BLRect(x0, y0, x1 - x0, w));
    } else if (std::fabs(ax - bx) < 0.01) {
      const double x0 = std::round(ax - w / 2);
      const double y0 = std::round(std::min(ay, by));
      const double y1 = std::round(std::max(ay, by));
      if (y1 > y0) ctx_->fill_rect(BLRect(x0, y0, w, y1 - y0));
    } else {
      ctx_->stroke_line(
          BLLine(std::round(ax), std::round(ay), std::round(bx),
                 std::round(by)));
    }
  });
}

void Blend2DCanvas::draw_text(std::string_view utf8, Point origin,
                              const FontSpec& font, Color c) {
  const raster::DeviceSpace d = device_space(*ctx_);
  const PreparedFont prepared = font_for(font, d.scale());
  if (!prepared.font.is_valid()) return;
  // Baseline on a whole pixel keeps glyph stems from smearing.
  const double x = std::round(d.x(origin.x, origin.y));
  const double y = std::round(d.y(origin.x, origin.y));
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_style(to_bl(c));
    if (prepared.synthetic_italic) {
      const double slant = kSyntheticSlant;
      ctx_->set_transform(
          BLMatrix2D(1.0, 0.0, slant, 1.0, -slant * y, 0.0));
    }
    ctx_->fill_utf8_text(BLPoint(x, y), prepared.font, utf8.data(),
                         utf8.size());
  });
}

float Blend2DCanvas::measure_text(std::string_view utf8,
                                  const FontSpec& font) {
  const PreparedFont prepared = font_for(font, scale_);
  if (!prepared.font.is_valid()) return 0;
  BLGlyphBuffer gb;
  gb.set_utf8_text(reinterpret_cast<const uint8_t*>(utf8.data()),
                   utf8.size());
  prepared.font.shape(gb);
  BLTextMetrics tm;
  prepared.font.get_text_metrics(gb, tm);
  return static_cast<float>(tm.advance.x) / scale_;
}

float Blend2DCanvas::line_height(const FontSpec& font) {
  const PreparedFont prepared = font_for(font, scale_);
  if (!prepared.font.is_valid()) return font.size * 1.2f;
  BLFontMetrics fm = prepared.font.metrics();
  return static_cast<float>(
             std::round(fm.ascent + fm.descent + fm.line_gap)) /
         scale_;
}

void Blend2DCanvas::draw_image(const Image& img, const Rect& dest) {
  if (img.empty() || dest.is_empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect p = d.snap(dest);
  if (p.empty()) return;
  in_device_space(*ctx_, [&] { ctx_->blit_image(to_bl(p), img.impl_->image); });
}

void Blend2DCanvas::push_clip(const Rect& r) {
  ctx_->save();
  const BLMatrix2D user = ctx_->user_transform();
  const raster::DeviceSpace d = device_space(*ctx_);
  const raster::PixelRect p = d.snap_out(r);
  // The clip is set in device space so its edges are whole pixels. The
  // transform is put back by hand: restoring a saved state here would
  // restore the clip along with it and drop the clip entirely.
  ctx_->reset_transform();
  if (!p.empty())
    ctx_->clip_to_rect(to_bl(p));
  else
    ctx_->clip_to_rect(BLRect(0, 0, 0, 0));
  ctx_->set_transform(user);
}

void Blend2DCanvas::pop_clip() { ctx_->restore(); }

void Blend2DCanvas::save() { ctx_->save(); }

void Blend2DCanvas::restore() { ctx_->restore(); }

void Blend2DCanvas::translate(Point d) {
  const raster::DeviceSpace space = device_space(*ctx_);
  // Whole-pixel offsets keep the whole subtree crisp; a fractional view
  // origin blurs every child drawn below it.
  if (space.sx == 0 || space.sy == 0) {
    ctx_->translate(d.x, d.y);
    return;
  }
  const double dx = std::round(space.sx * d.x);
  const double dy = std::round(space.sy * d.y);
  ctx_->translate(dx / space.sx, dy / space.sy);
}

namespace {

// Shared faces for event-time text metrics (see kumikokit/measure.h); the
// widgets have no Canvas outside paint frames. Deliberately leaked: a
// static-storage BLFontFace crashes create_from_file on win32 (BL_STATIC),
// so faces are heap-allocated on first use and never destroyed.
const BLFontFace* measure_face_role(int role) {
  static BLFontFace* faces[8] = {nullptr, nullptr, nullptr, nullptr,
                                 nullptr, nullptr, nullptr, nullptr};
  static bool tried[8] = {false, false, false, false,
                          false, false, false, false};
  if (!tried[role]) {
    tried[role] = true;
    auto* face = new BLFontFace();
    if (load_role_face(*face, role))
      faces[role] = face;
    else
      delete face;
  }
  return faces[role];
}

const BLFontFace* measure_face(const FontSpec& font) {
  FaceCandidate candidates[12];
  const int count = face_candidates(font, candidates);
  for (int i = 0; i < count; ++i)
    if (const BLFontFace* face = measure_face_role(candidates[i].role))
      return face;
  return nullptr;
}

// Metrics use the same whole-pixel font size painting uses, so layout,
// hit-testing and carets agree with the glyphs that get drawn.
BLFont measure_font(const FontSpec& font, float scale) {
  BLFont out;
  if (const BLFontFace* face = measure_face(font))
    out.create_from_face(*face, raster::device_font_size(font.size, scale));
  return out;
}

}  // namespace

void set_ui_text_measurer(TextMeasurer* measurer) {
  g_ui_measurer.store(measurer, std::memory_order_release);
}

float measure_ui_text(std::string_view utf8, const FontSpec& font) {
  if (TextMeasurer* measurer =
          g_ui_measurer.load(std::memory_order_acquire))
    return measurer->measure(utf8, font);
  const float scale = ui_scale();
#if defined(_WIN32) || defined(__APPLE__) || defined(__HAIKU__)
  float native_width = 0.0f;
  if (raster::native_measure_text(utf8, font, scale, &native_width))
    return native_width;
#endif
  std::lock_guard<std::mutex> lock(g_measure_fallback_mutex);
  BLFont blfont = measure_font(font, scale);
  if (!blfont.is_valid()) return 0;
  BLGlyphBuffer gb;
  gb.set_utf8_text(reinterpret_cast<const uint8_t*>(utf8.data()),
                   utf8.size());
  blfont.shape(gb);
  BLTextMetrics tm;
  blfont.get_text_metrics(gb, tm);
  return static_cast<float>(tm.advance.x) / scale;
}

float ui_line_height(const FontSpec& font) {
  if (TextMeasurer* measurer =
          g_ui_measurer.load(std::memory_order_acquire))
    return measurer->line_height(font);
  const float scale = ui_scale();
#if defined(_WIN32) || defined(__APPLE__) || defined(__HAIKU__)
  float native_height = 0.0f;
  if (raster::native_line_height(font, scale, &native_height))
    return native_height;
#endif
  std::lock_guard<std::mutex> lock(g_measure_fallback_mutex);
  BLFont blfont = measure_font(font, scale);
  if (!blfont.is_valid()) return font.size * 1.2f;
  BLFontMetrics fm = blfont.metrics();
  return static_cast<float>(
             std::round(fm.ascent + fm.descent + fm.line_gap)) /
         scale;
}

}  // namespace kumiko
