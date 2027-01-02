#include "cg_canvas.h"

#include <ImageIO/ImageIO.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <utility>

#include "font_family_backend.h"
#include "image_impl.h"
#include "platform_text.h"

namespace kumiko {

namespace {

constexpr CGFloat kSyntheticSlant = 0.2;

CGRect to_cg(const raster::PixelRect& p) {
  return CGRectMake(p.x0, p.y0, p.w(), p.h());
}

void add_rounded_rect_path(CGContextRef ctx, CGRect rect, double radius) {
  const double r = std::min(radius, std::min(rect.size.width,
                                             rect.size.height) / 2);
  CGContextBeginPath(ctx);
  if (r <= 0) {
    CGContextAddRect(ctx, rect);
    return;
  }
  CGContextMoveToPoint(ctx, rect.origin.x + r, rect.origin.y);
  CGContextAddArcToPoint(ctx, CGRectGetMaxX(rect), CGRectGetMinY(rect),
                         CGRectGetMaxX(rect), CGRectGetMaxY(rect), r);
  CGContextAddArcToPoint(ctx, CGRectGetMaxX(rect), CGRectGetMaxY(rect),
                         CGRectGetMinX(rect), CGRectGetMaxY(rect), r);
  CGContextAddArcToPoint(ctx, CGRectGetMinX(rect), CGRectGetMaxY(rect),
                         CGRectGetMinX(rect), CGRectGetMinY(rect), r);
  CGContextAddArcToPoint(ctx, CGRectGetMinX(rect), CGRectGetMinY(rect),
                         CGRectGetMaxX(rect), CGRectGetMinY(rect), r);
  CGContextClosePath(ctx);
}

void add_path_steps(CGContextRef ctx, const raster::DeviceSpace& space,
                    const Path& path) {
  for (const Path::Step& step : path.steps()) {
    const double x0 = space.x(step.p0.x, step.p0.y);
    const double y0 = space.y(step.p0.x, step.p0.y);
    switch (step.kind) {
      case Path::Kind::Move:
        CGContextMoveToPoint(ctx, x0, y0);
        break;
      case Path::Kind::Line:
        CGContextAddLineToPoint(ctx, x0, y0);
        break;
      case Path::Kind::Cubic:
        CGContextAddCurveToPoint(
            ctx, x0, y0, space.x(step.p1.x, step.p1.y),
            space.y(step.p1.x, step.p1.y), space.x(step.p2.x, step.p2.y),
            space.y(step.p2.x, step.p2.y));
        break;
      case Path::Kind::Close:
        CGContextClosePath(ctx);
        break;
    }
  }
}

CFAttributedStringRef attributed_string(std::string_view utf8, CTFontRef font) {
  CFStringRef str = CFStringCreateWithBytes(
      kCFAllocatorDefault, reinterpret_cast<const UInt8*>(utf8.data()),
      static_cast<CFIndex>(utf8.size()), kCFStringEncodingUTF8, false);
  if (!str) return nullptr;
  // Core Text paints in black unless told to take the context fill color.
  const void* keys[] = {kCTFontAttributeName,
                        kCTForegroundColorFromContextAttributeName};
  const void* values[] = {font, kCFBooleanTrue};
  CFDictionaryRef attrs = CFDictionaryCreate(
      kCFAllocatorDefault, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks);
  CFAttributedStringRef attr =
      CFAttributedStringCreate(kCFAllocatorDefault, str, attrs);
  CFRelease(attrs);
  CFRelease(str);
  return attr;
}

struct CoreTextFontData {
  CTFontRef font = nullptr;  // owned
  float line_height_px = 0.0f;
  bool synthetic_italic = false;
};

CFStringRef cf_string(std::string_view utf8) {
  if (utf8.empty()) return nullptr;
  return CFStringCreateWithBytes(
      kCFAllocatorDefault, reinterpret_cast<const UInt8*>(utf8.data()),
      static_cast<CFIndex>(utf8.size()), kCFStringEncodingUTF8, false);
}

bool cf_family_matches(CFStringRef actual, CFStringRef requested) {
  return actual && requested &&
         CFStringCompare(actual, requested, kCFCompareCaseInsensitive) ==
             kCFCompareEqualTo;
}

bool create_named_core_text_font(const FontSpec& font, float px,
                                 CTFontRef* out_base) {
  for (const std::string& name : font.family.names()) {
    CFStringRef requested = cf_string(name);
    if (!requested) continue;
    CTFontRef candidate = CTFontCreateWithName(requested, px, nullptr);
    bool matches = false;
    if (candidate) {
      CFStringRef actual = CTFontCopyFamilyName(candidate);
      matches = cf_family_matches(actual, requested);
      if (actual) CFRelease(actual);
    }
    CFRelease(requested);
    if (matches) {
      *out_base = candidate;
      return true;
    }
    if (candidate) CFRelease(candidate);
  }
  return false;
}

bool create_core_text_font(const FontSpec& font, float px,
                           CoreTextFontData* out) {
  CTFontRef base = nullptr;
  const bool named_found =
      !font.family.is_default() &&
      create_named_core_text_font(font, px, &base);
  if (!named_found) {
    CTFontUIFontType type = kCTFontUIFontSystem;
    if (!font.monospace && font.bold) type = kCTFontUIFontEmphasizedSystem;
    base = font.monospace
               ? CTFontCreateWithName(CFSTR("Menlo"), px, nullptr)
               : CTFontCreateUIFontForLanguage(type, px, nullptr);
    if (!base) return false;
  }
  CoreTextFontData result;
  result.font = base;
  if (named_found && font.bold) {
    CTFontRef bold = CTFontCreateCopyWithSymbolicTraits(
        result.font, px, nullptr, kCTFontBoldTrait, kCTFontBoldTrait);
    if (bold && (CTFontGetSymbolicTraits(bold) & kCTFontBoldTrait) != 0) {
      CFRelease(result.font);
      result.font = bold;
    } else {
      if (bold) CFRelease(bold);
    }
  }
  if (!named_found && font.monospace && font.bold) {
    CTFontRef bold = CTFontCreateCopyWithSymbolicTraits(
        result.font, px, nullptr, kCTFontBoldTrait, kCTFontBoldTrait);
    if (bold) {
      CFRelease(result.font);
      result.font = bold;
    }
  }
  if (font.italic) {
    CTFontRef italic = CTFontCreateCopyWithSymbolicTraits(
        result.font, px, nullptr, kCTFontItalicTrait, kCTFontItalicTrait);
    if (italic &&
        (CTFontGetSymbolicTraits(italic) & kCTFontItalicTrait) != 0) {
      CFRelease(result.font);
      result.font = italic;
    } else {
      if (italic) CFRelease(italic);
      result.synthetic_italic = true;
    }
  }
  result.line_height_px = static_cast<float>(
      std::round(CTFontGetAscent(result.font) +
                 CTFontGetDescent(result.font) +
                 CTFontGetLeading(result.font)));
  *out = result;
  return true;
}

bool core_text_width(CTFontRef font, std::string_view utf8, float* out) {
  if (utf8.empty()) {
    *out = 0.0f;
    return true;
  }
  CFAttributedStringRef attr = attributed_string(utf8, font);
  if (!attr) return false;
  CTLineRef line = CTLineCreateWithAttributedString(attr);
  CFRelease(attr);
  if (!line) return false;
  *out = static_cast<float>(
      CTLineGetTypographicBounds(line, nullptr, nullptr, nullptr));
  CFRelease(line);
  return true;
}

}  // namespace

namespace raster {

bool cg_font_family_installed(std::string_view name) {
  if (name.empty()) return false;
  CFStringRef requested = cf_string(name);
  if (!requested) return false;
  CTFontRef font = CTFontCreateWithName(requested, 12.0f, nullptr);
  bool ok = false;
  if (font) {
    CFStringRef actual = CTFontCopyFamilyName(font);
    ok = cf_family_matches(actual, requested);
    if (actual) CFRelease(actual);
    CFRelease(font);
  }
  CFRelease(requested);
  return ok;
}

}  // namespace raster

CGCanvas::CGCanvas() { cs_ = CGColorSpaceCreateWithName(kCGColorSpaceSRGB); }

CGCanvas::~CGCanvas() {
  if (image_) CGImageRelease(image_);
  if (ctx_) CGContextRelease(ctx_);
  if (cs_) CGColorSpaceRelease(cs_);
  for (auto& [key, font] : fonts_) {
    (void)key;
    if (font.font) CFRelease(font.font);
  }
}

bool CGCanvas::attach(int width_px, int height_px, float scale) {
  scale_ = scale > 0 ? scale : 1.0f;
  set_ui_scale(scale_);
  if (width_px <= 0 || height_px <= 0) return false;
  if (ctx_ && width_px == width_px_ && height_px == height_px_) return true;

  if (image_) {
    CGImageRelease(image_);
    image_ = nullptr;
  }
  if (ctx_) {
    CGContextRelease(ctx_);
    ctx_ = nullptr;
  }
  const size_t stride = static_cast<size_t>(width_px) * 4;
  data_.assign(stride * static_cast<size_t>(height_px), 0);
  ctx_ = CGBitmapContextCreate(
      data_.data(), width_px, height_px, 8, stride, cs_,
      kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
  if (!ctx_) {
    width_px_ = height_px_ = 0;
    return false;
  }
  // Top-left origin with y down, the coordinate system the view tree uses.
  CGContextConcatCTM(ctx_, CGAffineTransformMake(1, 0, 0, -1, 0, height_px));
  width_px_ = width_px;
  height_px_ = height_px;
  return true;
}

void CGCanvas::begin_frame() {
  if (!ctx_) return;
  saved_.clear();
  space_ = raster::DeviceSpace{scale_, scale_, 0.0, 0.0};
  if (image_) {
    CGImageRelease(image_);
    image_ = nullptr;
  }
  CGContextResetClip(ctx_);
  CGContextSetTextMatrix(ctx_, CGAffineTransformIdentity);
}

void CGCanvas::end_frame() {
  if (!ctx_) return;
  saved_.clear();
  image_ = CGBitmapContextCreateImage(ctx_);
}

bool CGCanvas::write_png(const char* path) const {
  if (!image_) return false;
  CFStringRef path_str =
      CFStringCreateWithCString(kCFAllocatorDefault, path, kCFStringEncodingUTF8);
  if (!path_str) return false;
  CFURLRef url = CFURLCreateWithFileSystemPath(kCFAllocatorDefault, path_str,
                                               kCFURLPOSIXPathStyle, false);
  CFRelease(path_str);
  if (!url) return false;
  CGImageDestinationRef dest =
      CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, nullptr);
  CFRelease(url);
  if (!dest) return false;
  CGImageDestinationAddImage(dest, image_, nullptr);
  const bool ok = CGImageDestinationFinalize(dest);
  CFRelease(dest);
  return ok;
}

void CGCanvas::set_fill(Color c) {
  CGContextSetRGBFillColor(ctx_, c.r / 255.0f, c.g / 255.0f, c.b / 255.0f,
                           c.a / 255.0f);
}

void CGCanvas::set_stroke(Color c, double width) {
  CGContextSetRGBStrokeColor(ctx_, c.r / 255.0f, c.g / 255.0f, c.b / 255.0f,
                             c.a / 255.0f);
  CGContextSetLineWidth(ctx_, width);
}

const CGCanvas::TextFont* CGCanvas::font_for(const FontSpec& font) {
  // Metrics use the same whole-pixel font size painting uses, so layout,
  // hit-testing and carets agree with the glyphs that get drawn.
  const float px = raster::device_font_size(font.size, scale_);
  const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                   font.monospace, font.italic,
                                   font.family.id());
  auto it = fonts_.find(key);
  if (it != fonts_.end()) return &it->second;

  CoreTextFontData built;
  if (!create_core_text_font(font, px, &built)) return nullptr;
  TextFont tf;
  tf.font = built.font;
  tf.line_height_px = built.line_height_px;
  tf.synthetic_italic = built.synthetic_italic;
  return &fonts_.emplace(key, tf).first->second;
}

void CGCanvas::fill_rect(const Rect& r, Color c) {
  if (!ctx_ || r.is_empty()) return;
  raster::PixelRect p = space_.snap(r);
  // Hairlines (separators, bevel edges) must survive snapping.
  if (p.w() <= 0) p.x1 = p.x0 + 1;
  if (p.h() <= 0) p.y1 = p.y0 + 1;
  set_fill(c);
  CGContextFillRect(ctx_, to_cg(p));
}

void CGCanvas::stroke_rect(const Rect& r, Color c, float width) {
  if (!ctx_ || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  set_stroke(c, w);
  // The stroke is centered on the path, so insetting by half the width
  // keeps the border inside the snapped edges and on whole pixels.
  CGContextStrokeRect(ctx_, CGRectMake(outer.x0 + w / 2, outer.y0 + w / 2,
                                       outer.w() - w, outer.h() - w));
}

void CGCanvas::fill_rounded_rect(const Rect& r, float radius, Color c) {
  if (!ctx_ || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  set_fill(c);
  add_rounded_rect_path(ctx_, to_cg(p), rad);
  CGContextFillPath(ctx_);
}

void CGCanvas::stroke_rounded_rect(const Rect& r, float radius, Color c,
                                   float width) {
  if (!ctx_ || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  set_stroke(c, w);
  add_rounded_rect_path(
      ctx_,
      CGRectMake(outer.x0 + w / 2, outer.y0 + w / 2, outer.w() - w,
                 outer.h() - w),
      std::max(0.0, rad - w / 2));
  CGContextStrokePath(ctx_);
}

void CGCanvas::fill_rounded_rect_gradient(const Rect& r, float radius,
                                          Color top, Color bottom) {
  if (!ctx_ || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const double rad =
      std::max(0.0, static_cast<double>(radius) * space_.scale());
  const CGFloat components[8] = {
      top.r / 255.0f,    top.g / 255.0f,    top.b / 255.0f,    top.a / 255.0f,
      bottom.r / 255.0f, bottom.g / 255.0f, bottom.b / 255.0f, bottom.a / 255.0f};
  const CGFloat locations[2] = {0.0f, 1.0f};
  CGGradientRef gradient = CGGradientCreateWithColorComponents(
      cs_, components, locations, 2);
  if (!gradient) return;
  CGContextSaveGState(ctx_);
  add_rounded_rect_path(ctx_, to_cg(p), rad);
  CGContextClip(ctx_);
  CGContextDrawLinearGradient(
      ctx_, gradient, CGPointMake(p.x0, p.y0), CGPointMake(p.x0, p.y1),
      kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
  CGContextRestoreGState(ctx_);
  CGGradientRelease(gradient);
}

void CGCanvas::stroke_line(Point a, Point b, Color c, float width) {
  if (!ctx_) return;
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
    set_fill(c);
    CGContextFillRect(ctx_, CGRectMake(x0, y0, x1 - x0, w));
  } else if (std::fabs(ax - bx) < 0.01) {
    const double x0 = std::round(ax - w / 2);
    const double y0 = std::round(std::min(ay, by));
    const double y1 = std::round(std::max(ay, by));
    if (y1 <= y0) return;
    set_fill(c);
    CGContextFillRect(ctx_, CGRectMake(x0, y0, w, y1 - y0));
  } else {
    set_stroke(c, w);
    CGContextBeginPath(ctx_);
    CGContextMoveToPoint(ctx_, std::round(ax), std::round(ay));
    CGContextAddLineToPoint(ctx_, std::round(bx), std::round(by));
    CGContextStrokePath(ctx_);
  }
}

void CGCanvas::fill_path(const Path& path, Color c) {
  if (!ctx_ || path.empty()) return;
  CGContextSaveGState(ctx_);
  set_fill(c);
  CGContextBeginPath(ctx_);
  add_path_steps(ctx_, space_, path);
  // CGContextFillPath is the nonzero winding fill.
  CGContextFillPath(ctx_);
  CGContextBeginPath(ctx_);
  CGContextRestoreGState(ctx_);
}

void CGCanvas::stroke_path(const Path& path, Color c, float width) {
  if (!ctx_ || path.empty() || !(width > 0.0f)) return;
  double w = static_cast<double>(width) * space_.scale();
  if (w < 1.0) w = 1.0;
  CGContextSaveGState(ctx_);
  set_stroke(c, w);
  CGContextSetLineCap(ctx_, kCGLineCapButt);
  CGContextSetLineJoin(ctx_, kCGLineJoinRound);
  CGContextBeginPath(ctx_);
  add_path_steps(ctx_, space_, path);
  CGContextStrokePath(ctx_);
  CGContextBeginPath(ctx_);
  CGContextRestoreGState(ctx_);
}

void CGCanvas::draw_text(std::string_view utf8, Point origin,
                         const FontSpec& font, Color c) {
  if (!ctx_ || utf8.empty()) return;
  const TextFont* tf = font_for(font);
  if (!tf) return;
  CFAttributedStringRef attr = attributed_string(utf8, tf->font);
  if (!attr) return;
  CTLineRef line = CTLineCreateWithAttributedString(attr);
  CFRelease(attr);
  if (!line) return;
  // Baseline on a whole pixel keeps glyph stems from smearing; glyphs are
  // y-up, so the flipped frame CTM is countered around the baseline.
  const double x = std::round(space_.x(origin.x, origin.y));
  const double y = std::round(space_.y(origin.x, origin.y));
  set_fill(c);
  CGContextSaveGState(ctx_);
  CGContextTranslateCTM(ctx_, x, y);
  CGContextScaleCTM(ctx_, 1, -1);
  CGContextSetTextMatrix(
      ctx_, tf->synthetic_italic
                ? CGAffineTransformMake(1, 0, kSyntheticSlant, 1, 0, 0)
                : CGAffineTransformIdentity);
  CTLineDraw(line, ctx_);
  CGContextRestoreGState(ctx_);
  CFRelease(line);
}

float CGCanvas::measure_text(std::string_view utf8, const FontSpec& font) {
  const TextFont* tf = font_for(font);
  if (!tf) return 0;
  float width_px = 0.0f;
  if (!core_text_width(tf->font, utf8, &width_px)) return 0;
  return width_px / scale_;
}

float CGCanvas::line_height(const FontSpec& font) {
  const TextFont* tf = font_for(font);
  if (!tf) return font.size * 1.2f;
  return tf->line_height_px / scale_;
}

void CGCanvas::draw_image(const Image& img, const Rect& dest) {
  if (!ctx_ || img.empty() || dest.is_empty()) return;
  const raster::PixelRect p = space_.snap(dest);
  if (p.empty()) return;
  const BLImage& bl = img.impl_->image;
  BLImageData data;
  if (bl_image_get_data(&bl, &data) != BL_SUCCESS) return;
  CGDataProviderRef provider = CGDataProviderCreateWithData(
      nullptr, data.pixel_data,
      static_cast<size_t>(data.stride) * static_cast<size_t>(bl.height()),
      nullptr);
  if (!provider) return;
  CGImageRef image = CGImageCreate(
      bl.width(), bl.height(), 8, 32, data.stride, cs_,
      kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, provider,
      nullptr, false, kCGRenderingIntentDefault);
  CGDataProviderRelease(provider);
  if (!image) return;
  // Images draw bottom-up; the flipped frame CTM would mirror them, so the
  // destination rect is entered from its bottom edge.
  CGContextSaveGState(ctx_);
  CGContextTranslateCTM(ctx_, p.x0, p.y1);
  CGContextScaleCTM(ctx_, 1, -1);
  CGContextSetInterpolationQuality(ctx_, kCGInterpolationMedium);
  CGContextDrawImage(ctx_, CGRectMake(0, 0, p.w(), p.h()), image);
  CGContextRestoreGState(ctx_);
  CGImageRelease(image);
}

void CGCanvas::push_clip(const Rect& r) {
  if (!ctx_) return;
  CGContextSaveGState(ctx_);
  CGContextClipToRect(ctx_, to_cg(space_.snap_out(r)));
}

void CGCanvas::pop_clip() {
  if (!ctx_) return;
  CGContextRestoreGState(ctx_);
}

void CGCanvas::save() { saved_.push_back(space_); }

void CGCanvas::restore() {
  if (saved_.empty()) return;
  space_ = saved_.back();
  saved_.pop_back();
}

void CGCanvas::translate(Point d) {
  // Whole-pixel offsets keep the whole subtree crisp; a fractional view
  // origin blurs every child drawn below it.
  space_.tx += std::round(space_.sx * d.x);
  space_.ty += std::round(space_.sy * d.y);
}

#if KUMIKOKIT_MACOS_NATIVE_CANVAS
namespace {

// Process-lifetime Core Text metrics. Font objects are immutable and Core
// Text calls are thread-safe; the cache is still serialized so entries are
// never created or mutated concurrently.
class CoreTextMetrics {
 public:
  bool measure(std::string_view utf8, const FontSpec& font, float scale,
               float* width) {
    if (!(scale > 0.0f)) scale = 1.0f;
    if (utf8.empty()) {
      *width = 0.0f;
      return true;
    }
    std::lock_guard<std::mutex> lock(mu_);
    const CoreTextFontData* tf = font_for(font, scale);
    if (!tf) return false;
    float width_px = 0.0f;
    if (!core_text_width(tf->font, utf8, &width_px)) {
      *width = 0.0f;  // unconvertible text draws nothing, as on the canvas
      return true;
    }
    *width = width_px / scale;
    return true;
  }

  bool line_height(const FontSpec& font, float scale, float* height) {
    if (!(scale > 0.0f)) scale = 1.0f;
    std::lock_guard<std::mutex> lock(mu_);
    const CoreTextFontData* tf = font_for(font, scale);
    if (!tf) return false;
    *height = tf->line_height_px / scale;
    return true;
  }

 private:
  const CoreTextFontData* font_for(const FontSpec& font, float scale) {
    const float px = raster::device_font_size(font.size, scale);
    const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                     font.monospace, font.italic,
                                     font.family.id());
    auto it = fonts_.find(key);
    if (it != fonts_.end()) return &it->second;
    CoreTextFontData built;
    if (!create_core_text_font(font, px, &built)) return nullptr;
    return &fonts_.emplace(key, built).first->second;
  }

  // Deliberately leaked so cached Core Foundation objects outlive static
  // destruction order; they live for the process lifetime.
  std::mutex mu_;
  std::map<std::tuple<int, bool, bool, bool, uint32_t>, CoreTextFontData>
      fonts_;
};

CoreTextMetrics& core_text_metrics() {
  static CoreTextMetrics* metrics = new CoreTextMetrics();
  return *metrics;
}

}  // namespace

namespace raster {

bool native_measure_text(std::string_view utf8, const FontSpec& font,
                         float scale, float* width) {
  return core_text_metrics().measure(utf8, font, scale, width);
}

bool native_line_height(const FontSpec& font, float scale, float* height) {
  return core_text_metrics().line_height(font, scale, height);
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
