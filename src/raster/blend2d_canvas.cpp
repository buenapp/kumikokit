#include "blend2d_canvas.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(KUMIKOKIT_HAVE_FONTCONFIG)
#include <fontconfig/fontconfig.h>
#endif

#include "device_space.h"
#include "font_family_backend.h"
#include "image_impl.h"
#include "kumikokit/app.h"
#include "kumikokit/measure.h"
#include "platform_text.h"
#include "raster/text_clusters.h"

namespace kumiko {

namespace {

BLRgba32 to_bl(Color c) { return BLRgba32(c.r, c.g, c.b, c.a); }

BLRect to_bl(const raster::PixelRect& p) {
  return BLRect(p.x0, p.y0, p.w(), p.h());
}

BLPath to_bl_path(const Path& path, const raster::DeviceSpace& d) {
  BLPath out;
  for (const Path::Step& step : path.steps()) {
    auto x = [&](Point p) { return d.x(p.x, p.y); };
    auto y = [&](Point p) { return d.y(p.x, p.y); };
    switch (step.kind) {
      case Path::Kind::Move:
        out.move_to(x(step.p0), y(step.p0));
        break;
      case Path::Kind::Line:
        out.line_to(x(step.p0), y(step.p0));
        break;
      case Path::Kind::Cubic:
        out.cubic_to(x(step.p0), y(step.p0), x(step.p1), y(step.p1),
                     x(step.p2), y(step.p2));
        break;
      case Path::Kind::Close:
        out.close();
        break;
    }
  }
  return out;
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

struct NamedFace {
  bool found = false;
  const BLFontFace* face = nullptr;
  bool synthetic_italic = false;
};

#if defined(KUMIKOKIT_HAVE_FONTCONFIG)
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

int pattern_int_or_range_mid(FcPattern* pattern, const char* object,
                             int fallback) {
  int value = 0;
  if (FcPatternGetInteger(pattern, object, 0, &value) == FcResultMatch)
    return value;
  FcRange* range = nullptr;
  if (FcPatternGetRange(pattern, object, 0, &range) == FcResultMatch &&
      range) {
    double begin = 0.0, end = 0.0;
    if (FcRangeGetDouble(range, &begin, &end))
      return static_cast<int>(std::lround((begin + end) * 0.5));
  }
  return fallback;
}

struct FontSource {
  std::string file;
  uint32_t face_index = 0;  // low 16 bits; high bits select a variation instance
  int weight = 80;
  int slant = 0;
  int width = 100;
  std::vector<std::string> families;
};

struct StyleSelection {
  const BLFontFace* face = nullptr;
  bool synthetic_italic = false;
};

class FamilyFaceCache {
 public:
  NamedFace resolve(const FontFamily& family, bool bold, bool italic) {
    if (family.is_default()) return {};
    const uint32_t id = family.id();
    std::lock_guard<std::mutex> lock(mu_);
    auto it = families_.find(id);
    if (it == families_.end()) {
      auto entry = std::make_unique<FamilyEntry>();
      for (const std::string& name : family.names())
        entry->groups.push_back(query_family(name));
      it = families_.emplace(id, std::move(entry)).first;
    }
    FamilyEntry& entry = *it->second;
    StyleEntry& style = entry.styles[(bold ? 1 : 0) | (italic ? 2 : 0)];
    if (!style.resolved) {
      style.resolved = true;
      for (const std::vector<FontSource>& group : entry.groups) {
        if (group.empty()) continue;
        const StyleSelection selected = select_face(group, bold, italic);
        if (selected.face) {
          style.found = true;
          style.face = selected.face;
          style.synthetic_italic = selected.synthetic_italic;
          break;
        }
      }
    }
    NamedFace out;
    out.found = style.found;
    out.face = style.face;
    out.synthetic_italic = style.synthetic_italic;
    return out;
  }

 private:
  struct StyleEntry {
    bool resolved = false;
    bool found = false;
    const BLFontFace* face = nullptr;
    bool synthetic_italic = false;
  };

  struct FamilyEntry {
    std::vector<std::vector<FontSource>> groups;
    StyleEntry styles[4];
  };
  using FamilyEntryMap =
      std::unordered_map<uint32_t, std::unique_ptr<FamilyEntry>>;

  FcConfig* config() {
    if (!config_tried_) {
      config_tried_ = true;
      config_ = FcInitLoadConfigAndFonts();
    }
    return config_;
  }

  std::vector<FontSource> query_family(const std::string& requested) {
    std::vector<FontSource> out;
    FcConfig* cfg = config();
    if (!cfg) return out;
    FcPattern* pattern = FcPatternCreate();
    if (!pattern) return out;
    FcPatternAddString(pattern, FC_FAMILY,
                       reinterpret_cast<const FcChar8*>(requested.c_str()));
    FcFontSet* set = FcFontList(cfg, pattern, nullptr);
    FcPatternDestroy(pattern);
    if (!set) return out;
    for (int i = 0; i < set->nfont; ++i) {
      FcPattern* match = set->fonts[i];
      std::vector<std::string> families;
      bool requested_match = false;
      for (int n = 0;; ++n) {
        FcChar8* name = nullptr;
        if (FcPatternGetString(match, FC_FAMILY, n, &name) != FcResultMatch ||
            !name)
          break;
        std::string family(reinterpret_cast<const char*>(name));
        if (ascii_iequals(family, requested)) requested_match = true;
        families.push_back(std::move(family));
      }
      if (!requested_match) continue;
      FcBool outline = FcFalse;
      if (FcPatternGetBool(match, FC_OUTLINE, 0, &outline) != FcResultMatch ||
          outline != FcTrue)
        continue;
      FcChar8* file = nullptr;
      if (FcPatternGetString(match, FC_FILE, 0, &file) != FcResultMatch ||
          !file || !*file)
        continue;
      int index = 0;
      if (FcPatternGetInteger(match, FC_INDEX, 0, &index) != FcResultMatch)
        index = 0;
      FontSource source;
      source.file = reinterpret_cast<const char*>(file);
      source.face_index = static_cast<uint32_t>(index) & 0xFFFFu;
      source.weight = pattern_int_or_range_mid(match, FC_WEIGHT, 80);
      source.slant = pattern_int_or_range_mid(match, FC_SLANT, 0);
      source.width = pattern_int_or_range_mid(match, FC_WIDTH, 100);
      source.families = std::move(families);
      out.push_back(std::move(source));
    }
    FcFontSetDestroy(set);
    return out;
  }

  const BLFontFace* load_face(const FontSource& source) {
    const auto key = std::make_pair(source.file, source.face_index);
    const auto it = loaded_faces_.find(key);
    if (it != loaded_faces_.end()) return it->second;
    const BLFontFace* result = nullptr;
    BLFontData data;
    if (data.create_from_file(source.file.c_str()) == BL_SUCCESS &&
        source.face_index < data.face_count()) {
      auto* candidate = new BLFontFace();
      bool ok = candidate->create_from_data(data, source.face_index) ==
                    BL_SUCCESS &&
                candidate->outline_type() != BL_FONT_OUTLINE_TYPE_NONE;
      if (ok) {
        const BLString& family = candidate->family_name();
        const std::string_view loaded(family.data(), family.size());
        ok = false;
        for (const std::string& allowed : source.families)
          if (ascii_iequals(loaded, allowed)) {
            ok = true;
            break;
          }
      }
      if (ok)
        result = candidate;
      else
        delete candidate;
    }
    loaded_faces_.emplace(key, result);
    return result;
  }

  static bool is_italic_slant(const FontSource& source) {
    return source.slant != FC_SLANT_ROMAN;
  }

  StyleSelection select_face(const std::vector<FontSource>& group, bool bold,
                             bool italic) {
    const int target = bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR;
    std::vector<size_t> pool;
    if (bold) {
      for (size_t i = 0; i < group.size(); ++i)
        if (group[i].weight >= FC_WEIGHT_DEMIBOLD) pool.push_back(i);
    }
    if (pool.empty()) {
      int best = -1;
      for (size_t i = 0; i < group.size(); ++i) {
        const int distance = std::abs(group[i].weight - target);
        if (best < 0 || distance < best) {
          best = distance;
          pool.clear();
          pool.push_back(i);
        } else if (distance == best) {
          pool.push_back(i);
        }
      }
    }
    auto rank = [&](size_t a, size_t b) {
      const FontSource& sa = group[a];
      const FontSource& sb = group[b];
      const int wa = std::abs(sa.width - FC_WIDTH_NORMAL);
      const int wb = std::abs(sb.width - FC_WIDTH_NORMAL);
      if (wa != wb) return wa < wb;
      const int da = std::abs(sa.weight - target);
      const int db = std::abs(sb.weight - target);
      if (da != db) return da < db;
      if (sa.file != sb.file) return sa.file < sb.file;
      return sa.face_index < sb.face_index;
    };
    std::sort(pool.begin(), pool.end(), rank);
    auto try_faces = [&](const std::vector<size_t>& list) -> StyleSelection {
      for (size_t idx : list) {
        const FontSource& source = group[idx];
        if (const BLFontFace* face = load_face(source))
          return {face, italic && !is_italic_slant(source)};
      }
      return {};
    };
    std::vector<size_t> upright_pool, italic_pool;
    for (size_t idx : pool)
      (is_italic_slant(group[idx]) ? italic_pool : upright_pool).push_back(idx);
    if (italic) {
      if (StyleSelection found = try_faces(italic_pool); found.face)
        return found;
      if (StyleSelection found = try_faces(upright_pool); found.face)
        return found;
    } else {
      if (StyleSelection found = try_faces(upright_pool); found.face)
        return found;
      if (StyleSelection found = try_faces(italic_pool); found.face)
        return found;
    }

    std::vector<size_t> rest(group.size());
    for (size_t i = 0; i < group.size(); ++i) rest[i] = i;
    std::sort(rest.begin(), rest.end(), [&](size_t a, size_t b) {
      const FontSource& sa = group[a];
      const FontSource& sb = group[b];
      const int da = std::abs(sa.weight - target);
      const int db = std::abs(sb.weight - target);
      if (da != db) return da < db;
      return rank(a, b);
    });
    if (italic) {
      for (size_t idx : rest) {
        if (!is_italic_slant(group[idx])) continue;
        if (const BLFontFace* face = load_face(group[idx]))
          return {face, false};
      }
      for (size_t idx : rest) {
        if (is_italic_slant(group[idx])) continue;
        if (const BLFontFace* face = load_face(group[idx]))
          return {face, true};
      }
    } else {
      for (size_t idx : rest) {
        if (is_italic_slant(group[idx])) continue;
        if (const BLFontFace* face = load_face(group[idx]))
          return {face, false};
      }
      for (size_t idx : rest) {
        if (!is_italic_slant(group[idx])) continue;
        if (const BLFontFace* face = load_face(group[idx]))
          return {face, false};
      }
    }
    return {};
  }

  std::mutex mu_;
  bool config_tried_ = false;
  FcConfig* config_ = nullptr;
  FamilyEntryMap families_;
  std::map<std::pair<std::string, uint32_t>, const BLFontFace*> loaded_faces_;
};

FamilyFaceCache& family_face_cache() {
  static FamilyFaceCache* cache = new FamilyFaceCache();
  return *cache;
}
#endif  // KUMIKOKIT_HAVE_FONTCONFIG

NamedFace resolve_named_face(const FontFamily& family, bool bold,
                             bool italic) {
#if defined(KUMIKOKIT_HAVE_FONTCONFIG)
  return family_face_cache().resolve(family, bold, italic);
#else
  (void)family;
  (void)bold;
  (void)italic;
  return {};
#endif
}

struct PreparedTextPiece {
  std::string_view text;
  bool fallback = false;
};

bool shape_advance(const BLFont& font, std::string_view text, double* advance) {
  *advance = 0.0;
  if (!font.is_valid()) return false;
  if (text.empty()) return true;
  BLGlyphBuffer gb;
  gb.set_utf8_text(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  if (font.shape(gb) != BL_SUCCESS) return false;
  BLTextMetrics metrics;
  if (font.get_text_metrics(gb, metrics) != BL_SUCCESS) return false;
  *advance = metrics.advance.x;
  return true;
}

bool cluster_missing(const BLFont& font, std::string_view cluster) {
  BLGlyphBuffer gb;
  gb.set_utf8_text(reinterpret_cast<const uint8_t*>(cluster.data()),
                   cluster.size());
  BLGlyphMappingState state{};
  if (font.map_text_to_glyphs(gb, state) != BL_SUCCESS) return true;
  return state.undefined_count != 0;
}

std::vector<PreparedTextPiece> split_named_pieces(std::string_view utf8,
                                                  const BLFont& primary,
                                                  bool* needs_fallback) {
  *needs_fallback = false;
  std::vector<PreparedTextPiece> pieces;
  if (utf8.empty()) return pieces;
  size_t piece_start = 0;
  bool piece_fallback = false;
  bool have_piece = false;
  size_t pos = 0;
  while (pos < utf8.size()) {
    const size_t end = text::utf8::cluster_end(utf8, pos);
    const bool fallback =
        cluster_missing(primary, utf8.substr(pos, end - pos));
    if (fallback) *needs_fallback = true;
    if (!have_piece) {
      piece_start = pos;
      piece_fallback = fallback;
      have_piece = true;
    } else if (fallback != piece_fallback) {
      pieces.push_back(
          {utf8.substr(piece_start, pos - piece_start), piece_fallback});
      piece_start = pos;
      piece_fallback = fallback;
    }
    pos = end;
  }
  if (have_piece)
    pieces.push_back(
        {utf8.substr(piece_start, utf8.size() - piece_start), piece_fallback});
  return pieces;
}

template <typename FallbackGetter>
float measure_named_text(const BLFont& primary, std::string_view utf8,
                         double scale, FallbackGetter&& get_fallback) {
  bool needs_fallback = false;
  const std::vector<PreparedTextPiece> pieces =
      split_named_pieces(utf8, primary, &needs_fallback);
  BLFont fallback;
  if (needs_fallback) fallback = get_fallback();
  double total = 0.0;
  for (const PreparedTextPiece& piece : pieces) {
    const BLFont& font =
        piece.fallback && fallback.is_valid() ? fallback : primary;
    double advance = 0.0;
    if (shape_advance(font, piece.text, &advance)) total += advance;
  }
  return static_cast<float>(total / scale);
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

#if defined(KUMIKOKIT_HAVE_FONTCONFIG)
bool blend2d_font_family_installed(std::string_view name) {
  if (name.empty()) return false;
  const FontFamily family(name);
  return family_face_cache().resolve(family, false, false).found;
}
#endif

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

const BLFontFace* Blend2DCanvas::default_face_for(const FontSpec& font,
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

Blend2DCanvas::PreparedFont Blend2DCanvas::default_font_for(
    const FontSpec& font, double scale) {
  PreparedFont out;
  bool synthetic = false;
  if (const BLFontFace* face = default_face_for(font, &synthetic))
    out.font.create_from_face(*face, raster::device_font_size(font.size, scale));
  out.synthetic_italic = synthetic;
  return out;
}

Blend2DCanvas::PreparedFont Blend2DCanvas::font_for(const FontSpec& font,
                                                    double scale) {
  if (!font.family.is_default()) {
    const NamedFace named =
        resolve_named_face(font.family, font.bold, font.italic);
    if (named.found) {
      PreparedFont out;
      out.font.create_from_face(*named.face,
                                raster::device_font_size(font.size, scale));
      out.synthetic_italic = named.synthetic_italic;
      return out;
    }
  }
  return default_font_for(font, scale);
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

void Blend2DCanvas::fill_path(const Path& path, Color c) {
  if (path.empty()) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  const BLPath bl = to_bl_path(path, d);
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_rule(BL_FILL_RULE_NON_ZERO);
    ctx_->set_fill_style(to_bl(c));
    ctx_->fill_path(bl);
  });
}

void Blend2DCanvas::stroke_path(const Path& path, Color c, float width) {
  if (path.empty() || !(width > 0.0f)) return;
  const raster::DeviceSpace d = device_space(*ctx_);
  double w = static_cast<double>(width) * d.scale();
  if (w < 1.0) w = 1.0;
  const BLPath bl = to_bl_path(path, d);
  in_device_space(*ctx_, [&] {
    ctx_->set_fill_rule(BL_FILL_RULE_NON_ZERO);
    ctx_->set_stroke_style(to_bl(c));
    ctx_->set_stroke_width(w);
    ctx_->set_stroke_join(BL_STROKE_JOIN_ROUND);
    ctx_->set_stroke_caps(BL_STROKE_CAP_BUTT);
    ctx_->stroke_path(bl);
  });
}

void Blend2DCanvas::draw_text(std::string_view utf8, Point origin,
                              const FontSpec& font, Color c) {
  const raster::DeviceSpace d = device_space(*ctx_);
  if (!font.family.is_default()) {
    const NamedFace named =
        resolve_named_face(font.family, font.bold, font.italic);
    if (named.found) {
      BLFont primary;
      const float px = raster::device_font_size(font.size, d.scale());
      if (primary.create_from_face(*named.face, px) == BL_SUCCESS &&
          primary.is_valid()) {
        bool needs_fallback = false;
        const std::vector<PreparedTextPiece> pieces =
            split_named_pieces(utf8, primary, &needs_fallback);
        PreparedFont fallback;
        if (needs_fallback) {
          const FontSpec default_spec{font.size, font.bold, font.monospace,
                                      font.italic};
          fallback = default_font_for(default_spec, d.scale());
        }
        // Baseline on a whole pixel keeps glyph stems from smearing.
        const double start_x = std::round(d.x(origin.x, origin.y));
        const double y = std::round(d.y(origin.x, origin.y));
        in_device_space(*ctx_, [&] {
          ctx_->set_fill_style(to_bl(c));
          double x = start_x;
          for (const PreparedTextPiece& piece : pieces) {
            const bool use_fallback =
                piece.fallback && fallback.font.is_valid();
            const BLFont& piece_font =
                use_fallback ? fallback.font : primary;
            const bool synthetic = use_fallback
                                       ? fallback.synthetic_italic
                                       : named.synthetic_italic;
            double advance = 0.0;
            if (!shape_advance(piece_font, piece.text, &advance)) continue;
            if (synthetic) {
              const double slant = kSyntheticSlant;
              ctx_->save();
              ctx_->set_transform(
                  BLMatrix2D(1.0, 0.0, slant, 1.0, -slant * y, 0.0));
              ctx_->fill_utf8_text(BLPoint(x, y), piece_font,
                                   piece.text.data(), piece.text.size());
              ctx_->restore();
            } else {
              ctx_->fill_utf8_text(BLPoint(x, y), piece_font,
                                   piece.text.data(), piece.text.size());
            }
            x += advance;
          }
        });
        return;
      }
    }
  }
  const PreparedFont prepared = default_font_for(font, d.scale());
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
  if (!font.family.is_default()) {
    const NamedFace named =
        resolve_named_face(font.family, font.bold, font.italic);
    if (named.found) {
      BLFont primary;
      const float px = raster::device_font_size(font.size, scale_);
      if (primary.create_from_face(*named.face, px) == BL_SUCCESS &&
          primary.is_valid()) {
        const FontSpec default_spec{font.size, font.bold, font.monospace,
                                    font.italic};
        return measure_named_text(
            primary, utf8, scale_, [&]() -> BLFont {
              return default_font_for(default_spec, scale_).font;
            });
      }
    }
  }
  const PreparedFont prepared = default_font_for(font, scale_);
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
  if (!font.family.is_default()) {
    const NamedFace named =
        resolve_named_face(font.family, font.bold, font.italic);
    if (named.found) {
      BLFont primary;
      primary.create_from_face(
          *named.face, raster::device_font_size(font.size, scale));
      if (primary.is_valid()) {
        const FontSpec default_spec{font.size, font.bold, font.monospace,
                                    font.italic};
        return measure_named_text(
            primary, utf8, scale, [&]() -> BLFont {
              return measure_font(default_spec, scale);
            });
      }
    }
  }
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
  BLFont blfont;
  if (!font.family.is_default()) {
    const NamedFace named =
        resolve_named_face(font.family, font.bold, font.italic);
    if (named.found)
      blfont.create_from_face(
          *named.face, raster::device_font_size(font.size, scale));
  }
  if (!blfont.is_valid()) blfont = measure_font(font, scale);
  if (!blfont.is_valid()) return font.size * 1.2f;
  BLFontMetrics fm = blfont.metrics();
  return static_cast<float>(
             std::round(fm.ascent + fm.descent + fm.line_gap)) /
         scale;
}

}  // namespace kumiko
