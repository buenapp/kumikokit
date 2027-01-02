#include "d2d_canvas.h"

#include <d2d1helper.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

#include "image_impl.h"
#include "platform_text.h"

namespace kumiko {

namespace {

// Layout box wide enough that DirectWrite never wraps a single run.
constexpr float kLayoutExtent = 1.0e6f;

D2D1_COLOR_F to_d2d(Color c) {
  return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f);
}

D2D1_RECT_F to_d2d(const raster::PixelRect& p) {
  return D2D1::RectF(static_cast<float>(p.x0), static_cast<float>(p.y0),
                     static_cast<float>(p.x1), static_cast<float>(p.y1));
}

float rounded(double v) { return static_cast<float>(std::round(v)); }

std::wstring wide_of(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                    static_cast<int>(utf8.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                      out.data(), n);
  return out;
}

// Synthetic oblique shear (x per device y) used when the family has no
// exact italic face.
constexpr float kSyntheticSlant = 0.2f;

bool ascii_wide_iequals(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    wchar_t ca = a[i];
    wchar_t cb = b[i];
    if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca - L'A' + L'a');
    if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb - L'A' + L'a');
    if (ca != cb) return false;
  }
  return true;
}

std::wstring localized_family_name(IDWriteFontFamily* family) {
  Microsoft::WRL::ComPtr<IDWriteLocalizedStrings> names;
  if (FAILED(family->GetFamilyNames(names.GetAddressOf()))) return {};
  UINT32 count = names->GetCount();
  if (count == 0) return {};
  UINT32 chosen = 0;
  BOOL found = FALSE;
  if (SUCCEEDED(names->FindLocaleName(L"en-us", &chosen, &found)) &&
      !found)
    chosen = 0;
  if (chosen >= count) chosen = 0;
  UINT32 length = 0;
  if (FAILED(names->GetStringLength(chosen, &length))) return {};
  std::wstring value(length + 1, L'\0');
  if (FAILED(names->GetString(chosen, value.data(), length + 1))) return {};
  value.resize(length);
  return value;
}

bool find_dwrite_family(IDWriteFactory* dwrite, std::wstring_view name,
                        std::wstring* canonical) {
  if (!dwrite || name.empty()) return false;
  Microsoft::WRL::ComPtr<IDWriteFontCollection> collection;
  if (FAILED(dwrite->GetSystemFontCollection(collection.GetAddressOf())))
    return false;
  std::wstring requested(name);
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (SUCCEEDED(collection->FindFamilyName(requested.c_str(), &index,
                                           &exists)) &&
      exists) {
    Microsoft::WRL::ComPtr<IDWriteFontFamily> family;
    if (FAILED(collection->GetFontFamily(index, family.GetAddressOf())))
      return false;
    std::wstring resolved = localized_family_name(family.Get());
    if (canonical) *canonical =
        resolved.empty() ? requested : std::move(resolved);
    return true;
  }
  const UINT32 count = collection->GetFontFamilyCount();
  for (UINT32 i = 0; i < count; ++i) {
    Microsoft::WRL::ComPtr<IDWriteFontFamily> family;
    if (FAILED(collection->GetFontFamily(i, family.GetAddressOf()))) continue;
    Microsoft::WRL::ComPtr<IDWriteLocalizedStrings> names;
    if (FAILED(family->GetFamilyNames(names.GetAddressOf()))) continue;
    const UINT32 name_count = names->GetCount();
    for (UINT32 n = 0; n < name_count; ++n) {
      UINT32 length = 0;
      if (FAILED(names->GetStringLength(n, &length))) continue;
      std::wstring value(length + 1, L'\0');
      if (FAILED(names->GetString(n, value.data(), length + 1))) continue;
      value.resize(length);
      if (!ascii_wide_iequals(value, name)) continue;
      if (canonical) *canonical = std::move(value);
      return true;
    }
  }
  return false;
}

bool has_matching_face(IDWriteFactory* dwrite, const wchar_t* family,
                       DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style,
                       bool exact_weight) {
  Microsoft::WRL::ComPtr<IDWriteFontCollection> collection;
  if (FAILED(dwrite->GetSystemFontCollection(collection.GetAddressOf())))
    return false;
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(family, &index, &exists)) || !exists)
    return false;
  Microsoft::WRL::ComPtr<IDWriteFontFamily> font_family;
  if (FAILED(collection->GetFontFamily(index, font_family.GetAddressOf())))
    return false;
  Microsoft::WRL::ComPtr<IDWriteFont> font;
  if (FAILED(font_family->GetFirstMatchingFont(
          weight, DWRITE_FONT_STRETCH_NORMAL, style, font.GetAddressOf())))
    return false;
  if (font->GetStyle() != style) return false;
  return !exact_weight || font->GetWeight() == weight;
}

// Face metrics for the family DirectWrite will shape with, so baseline
// placement and line height match the glyphs that get drawn.
bool font_metrics(IDWriteFactory* dwrite, const wchar_t* family,
                  DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style,
                  DWRITE_FONT_METRICS* out) {
  Microsoft::WRL::ComPtr<IDWriteFontCollection> collection;
  if (FAILED(dwrite->GetSystemFontCollection(collection.GetAddressOf())))
    return false;
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(family, &index, &exists)) || !exists)
    return false;
  Microsoft::WRL::ComPtr<IDWriteFontFamily> font_family;
  if (FAILED(collection->GetFontFamily(index, font_family.GetAddressOf())))
    return false;
  Microsoft::WRL::ComPtr<IDWriteFont> font;
  if (FAILED(font_family->GetFirstMatchingFont(
          weight, DWRITE_FONT_STRETCH_NORMAL, style,
          font.GetAddressOf())))
    return false;
  font->GetMetrics(out);
  return true;
}

struct DWriteFormatData {
  Microsoft::WRL::ComPtr<IDWriteTextFormat> format;
  float ascent_px = 0.0f;
  float line_height_px = 0.0f;
  bool synthetic_italic = false;
};

bool create_dwrite_format(IDWriteFactory* dwrite, const FontSpec& font,
                          float px, DWriteFormatData* out) {
  if (!dwrite) return false;
  const wchar_t* family = font.monospace ? L"Consolas" : L"Segoe UI";
  std::wstring resolved_family;
  bool named_family = false;
  if (!font.family.is_default()) {
    for (const std::string& name : font.family.names()) {
      const std::wstring wide = wide_of(name);
      if (!wide.empty() &&
          find_dwrite_family(dwrite, wide, &resolved_family)) {
        family = resolved_family.c_str();
        named_family = true;
        break;
      }
    }
  }
  const DWRITE_FONT_WEIGHT weight =
      font.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
  DWRITE_FONT_STYLE style =
      font.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
  DWriteFormatData tf;
  if (font.italic &&
      !has_matching_face(dwrite, family, weight, style, !named_family)) {
    // No real italic face: use the upright face and shear it while drawing.
    style = DWRITE_FONT_STYLE_NORMAL;
    tf.synthetic_italic = true;
  }
  HRESULT hr = dwrite->CreateTextFormat(
      family, nullptr, weight, style, DWRITE_FONT_STRETCH_NORMAL, px, L"",
      tf.format.GetAddressOf());
  if (FAILED(hr) && style != DWRITE_FONT_STYLE_NORMAL) {
    style = DWRITE_FONT_STYLE_NORMAL;
    tf.synthetic_italic = true;
    hr = dwrite->CreateTextFormat(
        family, nullptr, weight, style, DWRITE_FONT_STRETCH_NORMAL, px, L"",
        tf.format.GetAddressOf());
  }
  if (FAILED(hr)) return false;
  tf.format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
  tf.format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
  tf.format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

  DWRITE_FONT_METRICS fm{};
  if (font_metrics(dwrite, family, weight, style, &fm) &&
      fm.designUnitsPerEm != 0) {
    const float units = px / static_cast<float>(fm.designUnitsPerEm);
    tf.ascent_px = static_cast<float>(fm.ascent) * units;
    tf.line_height_px =
        std::round(static_cast<float>(fm.ascent + fm.descent + fm.lineGap) *
                   units);
  } else {
    tf.ascent_px = px * 0.8f;
    tf.line_height_px = std::round(px * 1.2f);
  }
  *out = std::move(tf);
  return true;
}

bool dwrite_width(IDWriteFactory* dwrite, IDWriteTextFormat* format,
                  std::string_view utf8, float scale, float* width) {
  if (!dwrite || !format) return false;
  if (utf8.empty()) {
    *width = 0.0f;
    return true;
  }
  const std::wstring wide = wide_of(utf8);
  if (wide.empty()) {
    *width = 0.0f;
    return true;
  }
  Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
  if (FAILED(dwrite->CreateTextLayout(
          wide.data(), static_cast<UINT32>(wide.size()), format,
          kLayoutExtent, kLayoutExtent, layout.GetAddressOf())))
    return false;
  DWRITE_TEXT_METRICS tm{};
  layout->GetMetrics(&tm);
  *width = static_cast<float>(tm.widthIncludingTrailingWhitespace) / scale;
  return true;
}

Microsoft::WRL::ComPtr<ID2D1PathGeometry> create_path_geometry(
    ID2D1Factory* factory, const raster::DeviceSpace& space,
    const Path& path) {
  using Microsoft::WRL::ComPtr;
  ComPtr<ID2D1PathGeometry> geometry;
  if (!factory ||
      FAILED(factory->CreatePathGeometry(geometry.GetAddressOf())))
    return {};
  ComPtr<ID2D1GeometrySink> sink;
  if (FAILED(geometry->Open(sink.GetAddressOf()))) return {};
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);
  auto map = [&](Point p) {
    return D2D1::Point2F(
        static_cast<float>(space.x(p.x, p.y)),
        static_cast<float>(space.y(p.x, p.y)));
  };
  bool figure_open = false;
  for (const Path::Step& step : path.steps()) {
    switch (step.kind) {
      case Path::Kind::Move:
        if (figure_open) {
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
          figure_open = false;
        }
        sink->BeginFigure(map(step.p0), D2D1_FIGURE_BEGIN_FILLED);
        figure_open = true;
        break;
      case Path::Kind::Line:
        if (!figure_open) return {};
        sink->AddLine(map(step.p0));
        break;
      case Path::Kind::Cubic: {
        if (!figure_open) return {};
        D2D1_BEZIER_SEGMENT segment{};
        segment.point1 = map(step.p0);
        segment.point2 = map(step.p1);
        segment.point3 = map(step.p2);
        sink->AddBezier(segment);
        break;
      }
      case Path::Kind::Close:
        if (figure_open) {
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
          figure_open = false;
        }
        break;
    }
  }
  if (figure_open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
  if (FAILED(sink->Close())) return {};
  return geometry;
}

}  // namespace

namespace raster {

bool d2d_font_family_installed(std::string_view name) {
  if (name.empty()) return false;
  Microsoft::WRL::ComPtr<IDWriteFactory> factory;
  if (FAILED(DWriteCreateFactory(
          DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
          reinterpret_cast<IUnknown**>(factory.GetAddressOf()))))
    return false;
  const std::wstring wide = wide_of(name);
  if (wide.empty()) return false;
  std::wstring canonical;
  return find_dwrite_family(factory.Get(), wide, &canonical);
}

}  // namespace raster

D2DCanvas::D2DCanvas() {
  D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                    factory_.GetAddressOf());
  if (factory_) {
    D2D1_STROKE_STYLE_PROPERTIES props{};
    props.startCap = D2D1_CAP_STYLE_FLAT;
    props.endCap = D2D1_CAP_STYLE_FLAT;
    props.dashCap = D2D1_CAP_STYLE_FLAT;
    props.lineJoin = D2D1_LINE_JOIN_ROUND;
    props.miterLimit = 10.0f;
    props.dashStyle = D2D1_DASH_STYLE_SOLID;
    props.dashOffset = 0.0f;
    factory_->CreateStrokeStyle(&props, nullptr, 0,
                                stroke_style_.GetAddressOf());
  }
  DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                      reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
}

D2DCanvas::~D2DCanvas() = default;

bool D2DCanvas::attach(HDC hdc, int width_px, int height_px, float scale) {
  if (!factory_ || !dwrite_) return false;
  scale_ = scale > 0 ? scale : 1.0f;
  set_ui_scale(scale_);

  if (!rt_) {
    // 96 DPI keeps DirectWrite's DIP space identical to device pixels; the
    // canvas rasterizes at device scale itself.
    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                          D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    if (FAILED(factory_->CreateDCRenderTarget(&props, rt_.GetAddressOf())))
      return false;
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
  }
  const RECT rc{0, 0, width_px, height_px};
  return SUCCEEDED(rt_->BindDC(hdc, &rc));
}

void D2DCanvas::begin_frame() {
  if (!rt_) return;
  saved_.clear();
  space_ = raster::DeviceSpace{scale_, scale_, 0.0, 0.0};
  rt_->BeginDraw();
}

bool D2DCanvas::end_frame() {
  if (!rt_) return true;
  saved_.clear();
  if (rt_->EndDraw() != D2DERR_RECREATE_TARGET) return true;
  brush_.Reset();
  rt_.Reset();
  return false;
}

ID2D1SolidColorBrush* D2DCanvas::brush(Color c) {
  if (!rt_) return nullptr;
  if (!brush_) {
    if (FAILED(rt_->CreateSolidColorBrush(to_d2d(c),
                                          brush_.GetAddressOf())))
      return nullptr;
    return brush_.Get();
  }
  brush_->SetColor(to_d2d(c));
  return brush_.Get();
}

const D2DCanvas::TextFormat* D2DCanvas::format_for(const FontSpec& font) {
  if (!dwrite_) return nullptr;
  // Metrics use the same whole-pixel font size painting uses, so layout,
  // hit-testing and carets agree with the glyphs that get drawn.
  const float px = raster::device_font_size(font.size, scale_);
  const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                   font.monospace, font.italic,
                                   font.family.id());
  auto it = formats_.find(key);
  if (it != formats_.end()) return &it->second;

  DWriteFormatData built;
  if (!create_dwrite_format(dwrite_.Get(), font, px, &built)) return nullptr;
  TextFormat tf;
  tf.format = std::move(built.format);
  tf.ascent_px = built.ascent_px;
  tf.line_height_px = built.line_height_px;
  tf.synthetic_italic = built.synthetic_italic;
  return &formats_.emplace(key, std::move(tf)).first->second;
}

void D2DCanvas::fill_rect(const Rect& r, Color c) {
  if (!rt_ || r.is_empty()) return;
  raster::PixelRect p = space_.snap(r);
  // Hairlines (separators, bevel edges) must survive snapping.
  if (p.w() <= 0) p.x1 = p.x0 + 1;
  if (p.h() <= 0) p.y1 = p.y0 + 1;
  ID2D1SolidColorBrush* b = brush(c);
  if (b) rt_->FillRectangle(to_d2d(p), b);
}

void D2DCanvas::stroke_rect(const Rect& r, Color c, float width) {
  if (!rt_ || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  ID2D1SolidColorBrush* b = brush(c);
  if (!b) return;
  // The stroke is centered on the path, so insetting by half the width
  // keeps the border inside the snapped edges and on whole pixels.
  rt_->DrawRectangle(
      D2D1::RectF(static_cast<float>(outer.x0 + w / 2),
                  static_cast<float>(outer.y0 + w / 2),
                  static_cast<float>(outer.x1 - w / 2),
                  static_cast<float>(outer.y1 - w / 2)),
      b, static_cast<float>(w));
}

void D2DCanvas::fill_rounded_rect(const Rect& r, float radius, Color c) {
  if (!rt_ || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const float rad =
      static_cast<float>(std::max(0.0, static_cast<double>(radius) *
                                           space_.scale()));
  ID2D1SolidColorBrush* b = brush(c);
  if (b) rt_->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(p), rad, rad), b);
}

void D2DCanvas::stroke_rounded_rect(const Rect& r, float radius, Color c,
                                    float width) {
  if (!rt_ || r.is_empty()) return;
  const raster::PixelRect outer = space_.snap(r);
  const double w = raster::device_stroke_width(width, space_.scale());
  if (outer.w() <= w || outer.h() <= w) return;
  const double rad = std::max(0.0, static_cast<double>(radius) *
                                       space_.scale());
  ID2D1SolidColorBrush* b = brush(c);
  if (!b) return;
  rt_->DrawRoundedRectangle(
      D2D1::RoundedRect(
          D2D1::RectF(static_cast<float>(outer.x0 + w / 2),
                      static_cast<float>(outer.y0 + w / 2),
                      static_cast<float>(outer.x1 - w / 2),
                      static_cast<float>(outer.y1 - w / 2)),
          static_cast<float>(std::max(0.0, rad - w / 2)),
          static_cast<float>(std::max(0.0, rad - w / 2))),
      b, static_cast<float>(w));
}

void D2DCanvas::fill_rounded_rect_gradient(const Rect& r, float radius,
                                           Color top, Color bottom) {
  if (!rt_ || r.is_empty()) return;
  const raster::PixelRect p = space_.snap(r);
  if (p.empty()) return;
  const float rad =
      static_cast<float>(std::max(0.0, static_cast<double>(radius) *
                                           space_.scale()));
  const D2D1_GRADIENT_STOP stops[2] = {{0.0f, to_d2d(top)},
                                       {1.0f, to_d2d(bottom)}};
  Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> collection;
  if (FAILED(rt_->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2,
                                              D2D1_EXTEND_MODE_CLAMP,
                                              collection.GetAddressOf())))
    return;
  const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES line =
      D2D1::LinearGradientBrushProperties(
          D2D1::Point2F(static_cast<float>(p.x0), static_cast<float>(p.y0)),
          D2D1::Point2F(static_cast<float>(p.x0), static_cast<float>(p.y1)));
  const D2D1_BRUSH_PROPERTIES brush_props = D2D1::BrushProperties();
  Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> gradient;
  if (FAILED(rt_->CreateLinearGradientBrush(&line, &brush_props,
                                            collection.Get(),
                                            gradient.GetAddressOf())))
    return;
  rt_->FillRoundedRectangle(D2D1::RoundedRect(to_d2d(p), rad, rad),
                            gradient.Get());
}

void D2DCanvas::stroke_line(Point a, Point b, Color c, float width) {
  if (!rt_) return;
  const double w = raster::device_stroke_width(width, space_.scale());
  const double ax = space_.x(a.x, a.y), ay = space_.y(a.x, a.y);
  const double bx = space_.x(b.x, b.y), by = space_.y(b.x, b.y);
  ID2D1SolidColorBrush* br = brush(c);
  if (!br) return;
  if (std::fabs(ay - by) < 0.01) {
    // Axis-aligned lines are the common chrome case (separators, bevel
    // edges): fill a whole-pixel band instead of stroking a path that
    // would straddle two rows.
    const double y0 = std::round(ay - w / 2);
    const double x0 = std::round(std::min(ax, bx));
    const double x1 = std::round(std::max(ax, bx));
    if (x1 > x0)
      rt_->FillRectangle(D2D1::RectF(static_cast<float>(x0),
                                      static_cast<float>(y0),
                                      static_cast<float>(x1),
                                      static_cast<float>(y0 + w)),
                         br);
  } else if (std::fabs(ax - bx) < 0.01) {
    const double x0 = std::round(ax - w / 2);
    const double y0 = std::round(std::min(ay, by));
    const double y1 = std::round(std::max(ay, by));
    if (y1 > y0)
      rt_->FillRectangle(D2D1::RectF(static_cast<float>(x0),
                                      static_cast<float>(y0),
                                      static_cast<float>(x0 + w),
                                      static_cast<float>(y1)),
                         br);
  } else {
    rt_->DrawLine(D2D1::Point2F(rounded(ax), rounded(ay)),
                  D2D1::Point2F(rounded(bx), rounded(by)), br,
                  static_cast<float>(w));
  }
}

void D2DCanvas::fill_path(const Path& path, Color c) {
  if (!rt_ || path.empty()) return;
  const Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry =
      create_path_geometry(factory_.Get(), space_, path);
  if (!geometry) return;
  ID2D1SolidColorBrush* b = brush(c);
  if (b) rt_->FillGeometry(geometry.Get(), b);
}

void D2DCanvas::stroke_path(const Path& path, Color c, float width) {
  if (!rt_ || path.empty() || !(width > 0.0f) || !stroke_style_) return;
  double w = static_cast<double>(width) * space_.scale();
  if (w < 1.0) w = 1.0;
  const Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry =
      create_path_geometry(factory_.Get(), space_, path);
  if (!geometry) return;
  ID2D1SolidColorBrush* b = brush(c);
  if (b)
    rt_->DrawGeometry(geometry.Get(), b, static_cast<float>(w),
                      stroke_style_.Get());
}

void D2DCanvas::draw_text(std::string_view utf8, Point origin,
                          const FontSpec& font, Color c) {
  if (!rt_) return;
  const TextFormat* tf = format_for(font);
  if (!tf) return;
  const std::wstring wide = wide_of(utf8);
  if (wide.empty()) return;
  Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
  if (FAILED(dwrite_->CreateTextLayout(wide.data(),
                                       static_cast<UINT32>(wide.size()),
                                       tf->format.Get(), kLayoutExtent,
                                       kLayoutExtent, layout.GetAddressOf())))
    return;
  ID2D1SolidColorBrush* b = brush(c);
  if (!b) return;
  // Baseline on a whole pixel keeps glyph stems from smearing; DirectWrite
  // lays text out from the top of the layout box.
  const float x = rounded(space_.x(origin.x, origin.y));
  const float y = rounded(space_.y(origin.x, origin.y));
  if (tf->synthetic_italic) {
    rt_->SetTransform(D2D1::Matrix3x2F(
        1.0f, 0.0f, -kSyntheticSlant, 1.0f, kSyntheticSlant * y, 0.0f));
  }
  rt_->DrawTextLayout(D2D1::Point2F(x, y - tf->ascent_px), layout.Get(), b,
                      D2D1_DRAW_TEXT_OPTIONS_NONE);
  if (tf->synthetic_italic) rt_->SetTransform(D2D1::Matrix3x2F::Identity());
}

float D2DCanvas::measure_text(std::string_view utf8, const FontSpec& font) {
  const TextFormat* tf = format_for(font);
  if (!tf) return 0;
  float width = 0.0f;
  if (!dwrite_width(dwrite_.Get(), tf->format.Get(), utf8, scale_, &width))
    return 0;
  return width;
}

float D2DCanvas::line_height(const FontSpec& font) {
  const TextFormat* tf = format_for(font);
  if (!tf) return font.size * 1.2f;
  return tf->line_height_px / scale_;
}

Microsoft::WRL::ComPtr<ID2D1Bitmap> D2DCanvas::bitmap_for(const Image& img) {
  Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
  if (!rt_) return bitmap;
  const BLImage& bl = img.impl_->image;
  BLImageData data;
  if (bl_image_get_data(&bl, &data) != BL_SUCCESS) return bitmap;
  const UINT width = static_cast<UINT>(bl.width());
  const UINT height = static_cast<UINT>(bl.height());
  if (width == 0 || height == 0) return bitmap;
  const size_t pitch = static_cast<size_t>(width) * 4;
  const uint8_t* src = static_cast<const uint8_t*>(data.pixel_data);
  if (static_cast<size_t>(data.stride) != pitch) {
    // Blend2D pads rows to its alloc alignment; repack when the stride is
    // not tight so Direct2D reads the rows it expects.
    image_scratch_.resize(pitch * height);
    for (UINT y = 0; y < height; ++y)
      std::memcpy(image_scratch_.data() + y * pitch,
                  src + static_cast<size_t>(y) * data.stride, pitch);
    src = image_scratch_.data();
  }
  const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                        D2D1_ALPHA_MODE_PREMULTIPLIED));
  if (FAILED(rt_->CreateBitmap(D2D1::SizeU(width, height), src,
                               static_cast<UINT32>(pitch), &props,
                               bitmap.GetAddressOf())))
    bitmap.Reset();
  return bitmap;
}

void D2DCanvas::draw_image(const Image& img, const Rect& dest) {
  if (!rt_ || img.empty() || dest.is_empty()) return;
  const Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap = bitmap_for(img);
  if (!bitmap) return;
  const raster::PixelRect p = space_.snap(dest);
  if (p.empty()) return;
  rt_->DrawBitmap(bitmap.Get(), to_d2d(p), 1.0f,
                  D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void D2DCanvas::push_clip(const Rect& r) {
  if (!rt_) return;
  // Aliased clips keep the whole-pixel edges snapping produces.
  rt_->PushAxisAlignedClip(to_d2d(space_.snap_out(r)),
                           D2D1_ANTIALIAS_MODE_ALIASED);
}

void D2DCanvas::pop_clip() {
  if (!rt_) return;
  rt_->PopAxisAlignedClip();
}

void D2DCanvas::save() { saved_.push_back(space_); }

void D2DCanvas::restore() {
  if (saved_.empty()) return;
  space_ = saved_.back();
  saved_.pop_back();
}

void D2DCanvas::translate(Point d) {
  // Whole-pixel offsets keep the whole subtree crisp; a fractional view
  // origin blurs every child drawn below it.
  space_.tx += std::round(space_.sx * d.x);
  space_.ty += std::round(space_.sy * d.y);
}

#if KUMIKOKIT_WIN32_NATIVE_CANVAS
namespace {

// Process-lifetime DirectWrite metrics, independent of paint canvases.
// DirectWrite formats and layouts are not documented as thread-safe, so
// every call and cache access is serialized.
class DWriteMetrics {
 public:
  bool measure(std::string_view utf8, const FontSpec& font, float scale,
               float* width) {
    if (!(scale > 0.0f)) scale = 1.0f;
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_factory()) return false;
    const DWriteFormatData* tf = format_for(font, scale);
    if (!tf) return false;
    if (!dwrite_width(dwrite_.Get(), tf->format.Get(), utf8, scale, width))
      *width = 0.0f;  // text layout failure measures as empty on the canvas
    return true;
  }

  bool line_height(const FontSpec& font, float scale, float* height) {
    if (!(scale > 0.0f)) scale = 1.0f;
    std::lock_guard<std::mutex> lock(mu_);
    if (!ensure_factory()) return false;
    const DWriteFormatData* tf = format_for(font, scale);
    if (!tf) return false;
    *height = tf->line_height_px / scale;
    return true;
  }

 private:
  bool ensure_factory() {
    if (tried_) return dwrite_ != nullptr;
    tried_ = true;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(
                            dwrite_.GetAddressOf()));
    return dwrite_ != nullptr;
  }

  const DWriteFormatData* format_for(const FontSpec& font, float scale) {
    const float px = raster::device_font_size(font.size, scale);
    const auto key = std::make_tuple(static_cast<int>(px), font.bold,
                                     font.monospace, font.italic,
                                     font.family.id());
    auto it = formats_.find(key);
    if (it != formats_.end()) return &it->second;
    DWriteFormatData built;
    if (!create_dwrite_format(dwrite_.Get(), font, px, &built)) return nullptr;
    return &formats_.emplace(key, std::move(built)).first->second;
  }

  std::mutex mu_;
  bool tried_ = false;
  Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
  std::map<std::tuple<int, bool, bool, bool, uint32_t>, DWriteFormatData>
      formats_;
};

DWriteMetrics& dwrite_metrics() {
  static DWriteMetrics* metrics = new DWriteMetrics();
  return *metrics;
}

}  // namespace

namespace raster {

bool native_measure_text(std::string_view utf8, const FontSpec& font,
                         float scale, float* width) {
  return dwrite_metrics().measure(utf8, font, scale, width);
}

bool native_line_height(const FontSpec& font, float scale, float* height) {
  return dwrite_metrics().line_height(font, scale, height);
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
