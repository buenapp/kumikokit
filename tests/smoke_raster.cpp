// Headless smoke test for the Blend2D raster layer: attaches an offscreen
// canvas, draws the M1 demo primitives, writes smoke_raster.png, and
// checks that fractional geometry lands on whole device pixels.
// Usage: smoke_raster <font.ttf> [out.png]

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "../src/raster/blend2d_canvas.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                          \
  do {                                                       \
    if (!(cond)) {                                           \
      ++g_failures;                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    }                                                        \
  } while (0)

// Device pixel of the test canvas (scale 2), as a packed 0xAARRGGBB value.
uint32_t pixel(const BLImageData& data, int x, int y) {
  const auto* row = static_cast<const uint8_t*>(data.pixel_data) +
                    static_cast<ptrdiff_t>(y) * data.stride;
  return reinterpret_cast<const uint32_t*>(row)[x];
}

constexpr uint32_t kWhite = 0xFFFFFFFFu;
constexpr uint32_t kBlack = 0xFF000000u;

uint16_t read_be16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

void write_be32(uint8_t* p, uint32_t value) {
  p[0] = static_cast<uint8_t>(value >> 24);
  p[1] = static_cast<uint8_t>(value >> 16);
  p[2] = static_cast<uint8_t>(value >> 8);
  p[3] = static_cast<uint8_t>(value);
}

std::vector<uint8_t> read_bytes(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
}

std::string ascii_lower(std::string text) {
  for (char& ch : text) {
    if (ch >= 'A' && ch <= 'Z')
      ch = static_cast<char>(ch - 'A' + 'a');
  }
  return text;
}

std::filesystem::path find_face_file(const std::filesystem::path& directory,
                                     const char* name) {
  const std::filesystem::path exact = directory / name;
  if (std::filesystem::exists(exact)) return exact;
  const std::string wanted = ascii_lower(name);
  std::error_code ec;
  for (const auto& entry :
       std::filesystem::directory_iterator(directory, ec)) {
    if (ascii_lower(entry.path().filename().string()) == wanted)
      return entry.path();
  }
  return {};
}

// Builds a TrueType collection from standalone font files so collection
// face selection can be exercised without depending on system collections.
std::vector<uint8_t> make_collection(
    const std::vector<std::filesystem::path>& paths) {
  std::vector<std::vector<uint8_t>> fonts;
  for (const auto& path : paths) {
    auto bytes = read_bytes(path);
    if (bytes.size() < 12) return {};
    fonts.push_back(std::move(bytes));
  }
  std::vector<uint8_t> out(12 + 4 * fonts.size(), 0);
  const uint8_t tag[4] = {'t', 't', 'c', 'f'};
  std::copy(tag, tag + 4, out.begin());
  write_be32(out.data() + 4, 0x00010000u);
  write_be32(out.data() + 8, static_cast<uint32_t>(fonts.size()));
  size_t end = out.size();
  for (size_t fi = 0; fi < fonts.size(); ++fi) {
    const size_t base = (end + 3) & ~size_t{3};
    out.resize(base + fonts[fi].size());
    std::copy(fonts[fi].begin(), fonts[fi].end(), out.begin() + base);
    write_be32(out.data() + 12 + 4 * fi, static_cast<uint32_t>(base));
    const uint16_t tables = read_be16(out.data() + base + 4);
    if (fonts[fi].size() < 12 + size_t{tables} * 16) return {};
    for (uint16_t ti = 0; ti < tables; ++ti) {
      uint8_t* record = out.data() + base + 12 + size_t{ti} * 16;
      write_be32(record + 8,
                 read_be32(record + 8) + static_cast<uint32_t>(base));
    }
    end = base + fonts[fi].size();
  }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <font.ttf> [out.png]\n", argv[0]);
    return 2;
  }
  const char* out = argc > 2 ? argv[2] : "smoke_raster.png";

  kumiko::Blend2DCanvas canvas;
  if (!canvas.set_default_font_path(argv[1])) {
    fprintf(stderr, "font load failed: %s\n", argv[1]);
    return 1;
  }
  if (!canvas.attach(480, 240, 2.0f)) {
    fprintf(stderr, "attach failed\n");
    return 1;
  }

  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rounded_rect({10, 10, 220, 60}, 8,
                           kumiko::Color::rgb(11, 87, 208));
  canvas.stroke_rect({10, 80, 220, 30}, kumiko::Color::rgb(200, 200, 200),
                     1.0f);
  canvas.stroke_line({10, 115}, {230, 115}, kumiko::colors::kBlack, 1.0f);
  canvas.draw_text("Kumiko Kit raster smoke", {20, 45}, 16,
                   kumiko::colors::kWhite);
  float w = canvas.measure_text("measure me", 12);
  printf("measure_text(\"measure me\", 12) = %.2f\n", w);
  printf("line_height(13) = %.2f\n", canvas.line_height(13));
  canvas.push_clip({0, 0, 120, 120});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::Color::rgba(255, 0, 0, 64));
  canvas.pop_clip();

  // Snapping checks: fractional geometry must rasterize at full coverage
  // on whole pixels, never as a partial-coverage smear.
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.fill_rect({10.25f, 20.25f, 50.5f, 3.5f}, kumiko::colors::kBlack);
  canvas.stroke_rect({10.5f, 60.5f, 40.0f, 20.0f}, kumiko::colors::kBlack,
                     1.0f);
  canvas.stroke_line({10.5f, 100.25f}, {60.5f, 100.25f},
                     kumiko::colors::kBlack, 1.0f);
  canvas.end_frame();

  BLImageData data;
  bl_image_get_data(&canvas.image(), &data);
  printf("image %dx%d stride %td\n", data.size.w, data.size.h,
         static_cast<ptrdiff_t>(data.stride));

  // Fill at logical (10.25, 20.25) size 50.5x3.5 has fractional device
  // edges on both axes: it must cover x 21..121, y 41..47 exactly.
  CHECK(pixel(data, 20, 41) == kWhite);
  CHECK(pixel(data, 21, 41) == kBlack);
  CHECK(pixel(data, 121, 41) == kBlack);
  CHECK(pixel(data, 122, 41) == kWhite);
  CHECK(pixel(data, 40, 40) == kWhite);
  CHECK(pixel(data, 40, 41) == kBlack);
  CHECK(pixel(data, 40, 47) == kBlack);
  CHECK(pixel(data, 40, 48) == kWhite);
  // 1 DIP stroke at scale 2 is a 2 px border inside the snapped rect
  // (21..101, 121..161), with an untouched interior.
  CHECK(pixel(data, 20, 130) == kWhite);
  CHECK(pixel(data, 21, 130) == kBlack);
  CHECK(pixel(data, 22, 130) == kBlack);
  CHECK(pixel(data, 23, 130) == kWhite);
  CHECK(pixel(data, 50, 121) == kBlack);
  CHECK(pixel(data, 50, 122) == kBlack);
  CHECK(pixel(data, 50, 123) == kWhite);
  // A 1 DIP separator covers exactly two device rows.
  CHECK(pixel(data, 40, 199) == kWhite);
  CHECK(pixel(data, 40, 200) == kBlack);
  CHECK(pixel(data, 40, 201) == kBlack);
  CHECK(pixel(data, 40, 202) == kWhite);

  // Clip checks: a pushed clip bounds every later draw, and nested clips
  // intersect. Both mirror what the view tree does around each subtree.
  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.end_frame();
  bl_image_get_data(&canvas.image(), &data);

  // Clip (20, 20, 40, 40) at scale 2 covers device x 40..120, y 40..120;
  // the black fill beyond it must not land on the white surround.
  CHECK(pixel(data, 39, 60) == kWhite);
  CHECK(pixel(data, 40, 60) == kBlack);
  CHECK(pixel(data, 119, 60) == kBlack);
  CHECK(pixel(data, 120, 60) == kWhite);
  CHECK(pixel(data, 60, 39) == kWhite);
  CHECK(pixel(data, 60, 40) == kBlack);
  CHECK(pixel(data, 60, 119) == kBlack);
  CHECK(pixel(data, 60, 120) == kWhite);

  canvas.begin_frame();
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
  canvas.save();
  canvas.translate({10, 10});
  canvas.push_clip({20, 20, 40, 40});
  canvas.translate({10, 10});
  canvas.push_clip({20, 20, 40, 40});
  canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kBlack);
  canvas.pop_clip();
  canvas.pop_clip();
  canvas.restore();
  canvas.end_frame();
  bl_image_get_data(&canvas.image(), &data);

  // The outer clip covers device 60..140 and the inner one 80..160, so
  // only their intersection 80..140 may be painted.
  CHECK(pixel(data, 59, 110) == kWhite);
  CHECK(pixel(data, 60, 110) == kWhite);
  CHECK(pixel(data, 79, 110) == kWhite);
  CHECK(pixel(data, 80, 110) == kBlack);
  CHECK(pixel(data, 139, 110) == kBlack);
  CHECK(pixel(data, 140, 110) == kWhite);
  CHECK(pixel(data, 110, 79) == kWhite);
  CHECK(pixel(data, 110, 80) == kBlack);
  CHECK(pixel(data, 110, 139) == kBlack);
  CHECK(pixel(data, 110, 140) == kWhite);

  // Bold, italic and monospace combinations measure, draw and differ.
  auto render = [&](const kumiko::FontSpec& font) {
    canvas.begin_frame();
    canvas.fill_rect({0, 0, 240, 120}, kumiko::colors::kWhite);
    canvas.draw_text("Kumiko italic 123", {12, 70}, font,
                     kumiko::colors::kBlack);
    canvas.end_frame();
    BLImageData rendered;
    bl_image_get_data(&canvas.image(), &rendered);
    std::vector<uint32_t> pixels(
        static_cast<size_t>(rendered.size.w) *
        static_cast<size_t>(rendered.size.h));
    for (int y = 0; y < rendered.size.h; ++y)
      for (int x = 0; x < rendered.size.w; ++x)
        pixels[static_cast<size_t>(y) * rendered.size.w + x] =
            pixel(rendered, x, y);
    return pixels;
  };
  for (int mask = 0; mask < 8; ++mask) {
    const kumiko::FontSpec font{14.0f, (mask & 1) != 0, (mask & 2) != 0,
                                (mask & 4) != 0};
    CHECK(canvas.measure_text("Kumiko italic 123", font) > 0.0f);
    const auto pixels = render(font);
    bool has_ink = false;
    for (uint32_t px : pixels)
      if (px != kWhite) {
        has_ink = true;
        break;
      }
    CHECK(has_ink);
  }
  for (int bold = 0; bold < 2; ++bold) {
    for (int mono = 0; mono < 2; ++mono) {
      const kumiko::FontSpec upright{14.0f, bold != 0, mono != 0, false};
      const kumiko::FontSpec italic{14.0f, bold != 0, mono != 0, true};
      const auto a = render(upright);
      const auto b = render(italic);
      bool differs = false;
      for (size_t i = 0; i < a.size(); ++i)
        if (a[i] != b[i]) {
          differs = true;
          break;
        }
      CHECK(differs);
    }
  }

  // Font collections select the requested face instead of always face 0.
  struct FaceRequest {
    bool bold;
    bool italic;
  };
  const FaceRequest all_styles[] = {
      {false, false}, {true, false}, {false, true}, {true, true}};
  const std::filesystem::path font_path(argv[1]);
  const std::string font_name =
      ascii_lower(font_path.filename().string());
  struct SiblingFont {
    const char* name;
    bool bold;
    bool italic;
  };
  std::vector<SiblingFont> siblings;
  if (font_name == "dejavusans.ttf")
    siblings = {{"DejaVuSans-Bold.ttf", true, false},
                {"DejaVuSans-Oblique.ttf", false, true},
                {"DejaVuSans-BoldOblique.ttf", true, true}};
  else if (font_name == "notosans-regular.ttf")
    siblings = {{"NotoSans-Bold.ttf", true, false},
                {"NotoSans-Italic.ttf", false, true},
                {"NotoSans-BoldItalic.ttf", true, true}};
  else if (font_name == "segoeui.ttf")
    siblings = {{"segoeuib.ttf", true, false},
                {"segoeuii.ttf", false, true},
                {"segoeuiz.ttf", true, true}};
  if (!siblings.empty()) {
    std::vector<std::filesystem::path> faces{font_path};
    std::vector<FaceRequest> provided{{false, false}};
    std::string missing;
    for (const SiblingFont& sibling : siblings) {
      const auto path = find_face_file(font_path.parent_path(), sibling.name);
      if (path.empty()) {
        if (!missing.empty()) missing += ", ";
        missing += sibling.name;
        continue;
      }
      faces.push_back(path);
      provided.push_back({sibling.bold, sibling.italic});
    }
    printf("font collection test: %zu/%zu faces, left out: %s\n",
           faces.size(), siblings.size() + 1,
           missing.empty() ? "(none)" : missing.c_str());
    const auto collection = make_collection(faces);
    BLFontData data;
    CHECK(data.create_from_data(collection.data(), collection.size()) ==
          BL_SUCCESS);
    CHECK(data.is_collection());
    CHECK(data.face_count() == faces.size());
    for (const FaceRequest& request : provided) {
      BLFontFace face;
      CHECK(kumiko::raster::create_face_for_style(face, data, request.bold,
                                                  request.italic));
      CHECK(face.is_valid());
      CHECK((face.style() != BL_FONT_STYLE_NORMAL) == request.italic);
      CHECK((face.weight() >= BL_FONT_WEIGHT_SEMI_BOLD) == request.bold);
    }
    // Collections without an italic face fail italic requests so the
    // canvas can fall back to a slanted upright face.
    std::vector<std::filesystem::path> upright_faces;
    for (size_t i = 0; i < provided.size(); ++i)
      if (!provided[i].italic) upright_faces.push_back(faces[i]);
    const auto upright = make_collection(upright_faces);
    BLFontData upright_data;
    CHECK(upright_data.create_from_data(upright.data(), upright.size()) ==
          BL_SUCCESS);
    BLFontFace missing_face;
    CHECK(!kumiko::raster::create_face_for_style(missing_face, upright_data,
                                                 false, true));
    CHECK(!kumiko::raster::create_face_for_style(missing_face, upright_data,
                                                 true, true));
    BLFontFace regular;
    CHECK(kumiko::raster::create_face_for_style(regular, upright_data, false,
                                                false));
    CHECK(regular.is_valid() && regular.face_index() == 0);
  }
#ifdef __APPLE__
  // The real macOS collection must provide every style from Menlo.ttc.
  {
    BLFontData menlo;
    CHECK(menlo.create_from_file("/System/Library/Fonts/Menlo.ttc") ==
          BL_SUCCESS);
    CHECK(menlo.is_collection());
    for (const FaceRequest& request : all_styles) {
      BLFontFace face;
      CHECK(kumiko::raster::create_face_for_style(face, menlo, request.bold,
                                                  request.italic));
      CHECK(face.is_valid());
      CHECK((face.style() != BL_FONT_STYLE_NORMAL) == request.italic);
      CHECK((face.weight() >= BL_FONT_WEIGHT_SEMI_BOLD) == request.bold);
    }
  }
#endif
  // Single-face files keep loading face 0; the fallback handles style.
  {
    BLFontData single;
    CHECK(single.create_from_file(argv[1]) == BL_SUCCESS);
    BLFontFace face;
    CHECK(kumiko::raster::create_face_for_style(face, single, false, true));
    CHECK(face.is_valid());
  }

  if (canvas.image().write_to_file(out) != BL_SUCCESS) {
    fprintf(stderr, "write failed\n");
    return 1;
  }
  printf("wrote %s\n", out);
  if (g_failures) {
    printf("%d check(s) failed\n", g_failures);
    return 1;
  }
  return 0;
}
