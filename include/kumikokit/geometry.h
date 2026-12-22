#pragma once

namespace kumiko {

// Logical (DIP) coordinates; backends convert to physical pixels.
struct Point {
  float x = 0, y = 0;
};

struct Size {
  float w = 0, h = 0;
};

struct Rect {
  float x = 0, y = 0, w = 0, h = 0;

  float right() const { return x + w; }
  float bottom() const { return y + h; }
  bool is_empty() const { return w <= 0 || h <= 0; }
  bool contains(Point p) const {
    return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h;
  }
  bool contains(const Rect& o) const {
    return o.x >= x && o.y >= y && o.right() <= right() &&
           o.bottom() <= bottom();
  }
  bool intersects(const Rect& o) const {
    return o.x < right() && o.right() > x && o.y < bottom() &&
           o.bottom() > y;
  }
  // Bounding box of both rects (the other rect when one is empty).
  Rect united(const Rect& o) const {
    if (is_empty()) return o;
    if (o.is_empty()) return *this;
    const float nx = x < o.x ? x : o.x;
    const float ny = y < o.y ? y : o.y;
    const float nr = right() > o.right() ? right() : o.right();
    const float nb = bottom() > o.bottom() ? bottom() : o.bottom();
    return {nx, ny, nr - nx, nb - ny};
  }
  // Overlap of both rects, or an empty rect when disjoint.
  Rect intersected(const Rect& o) const {
    const float nx = x > o.x ? x : o.x;
    const float ny = y > o.y ? y : o.y;
    const float nr = right() < o.right() ? right() : o.right();
    const float nb = bottom() < o.bottom() ? bottom() : o.bottom();
    return nr > nx && nb > ny ? Rect{nx, ny, nr - nx, nb - ny} : Rect{};
  }
  Rect inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; }
};

}  // namespace kumiko
