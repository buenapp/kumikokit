#pragma once

#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {

// A plain path value in logical units: copyable, comparable, and stored as
// one vector of steps. Recording keeps the steps clean for every Canvas:
// each part starts with a Move, non-finite input is dropped, repeated Close
// steps are ignored, and after Close the next drawing step starts at the
// closed part's start point. Line or cubic steps without a part begin a part
// at their first point.
//
// Step read access:
// - Move: p0 is the destination and starts a part.
// - Line: p0 is the end point; the line starts at the previous point.
// - Cubic: p0 and p1 are the two control points, p2 is the end point.
// - Close: closes the current part; p0, p1 and p2 are unused.
class Path {
 public:
  enum class Kind { Move, Line, Cubic, Close };

  struct Step {
    Kind kind = Kind::Move;
    Point p0{};
    Point p1{};
    Point p2{};

    constexpr bool operator==(const Step& o) const {
      return kind == o.kind && p0.x == o.p0.x && p0.y == o.p0.y &&
             p1.x == o.p1.x && p1.y == o.p1.y && p2.x == o.p2.x &&
             p2.y == o.p2.y;
    }
  };

  Path() = default;

  void move_to(Point p);
  void line_to(Point p);
  void cubic_to(Point c1, Point c2, Point end);
  void close();
  void clear();

  // True when no Line or Cubic step exists, so nothing can be drawn. A path
  // with only Move (and optional Close) steps counts as empty.
  bool empty() const;

  const std::vector<Step>& steps() const { return steps_; }

  bool operator==(const Path&) const = default;

 private:
  std::vector<Step> steps_;
};

}  // namespace kumiko
