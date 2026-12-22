#pragma once

#include <cstdint>

namespace kumiko {

struct Color {
  uint8_t r = 0, g = 0, b = 0, a = 255;

  static constexpr Color rgb(uint8_t r, uint8_t g, uint8_t b) {
    return {r, g, b, 255};
  }
  static constexpr Color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return {r, g, b, a};
  }

  constexpr bool operator==(const Color& o) const {
    return r == o.r && g == o.g && b == o.b && a == o.a;
  }
  constexpr bool operator!=(const Color& o) const { return !(*this == o); }
};

constexpr Color with_alpha(Color c, uint8_t a) {
  return {c.r, c.g, c.b, a};
}

// t = 0 yields a, t = 1 yields b; alpha is kept from a.
constexpr Color mix(Color a, Color b, float t) {
  auto lerp = [t](uint8_t x, uint8_t y) {
    return static_cast<uint8_t>(x + (y - x) * t);
  };
  return {lerp(a.r, b.r), lerp(a.g, b.g), lerp(a.b, b.b), a.a};
}

namespace colors {
inline constexpr Color kWhite{255, 255, 255, 255};
inline constexpr Color kBlack{0, 0, 0, 255};
inline constexpr Color kTransparent{0, 0, 0, 0};
}  // namespace colors

}  // namespace kumiko
