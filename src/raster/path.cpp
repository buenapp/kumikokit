#include "kumikokit/path.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#include "kumikokit/canvas.h"

namespace kumiko {

namespace {

bool finite_point(Point p) {
  return std::isfinite(p.x) && std::isfinite(p.y);
}

Point current_part_start(const std::vector<Path::Step>& steps) {
  for (size_t i = steps.size(); i > 0; --i) {
    if (steps[i - 1].kind == Path::Kind::Move) return steps[i - 1].p0;
  }
  return {};
}

constexpr double kFlattenTolerance = 0.25;
constexpr int kMaxFlattenDepth = 8;
constexpr int kMaxFillRows = 256;

struct FlatPoint {
  double x = 0.0;
  double y = 0.0;
};

FlatPoint midpoint(const FlatPoint& a, const FlatPoint& b) {
  return {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
}

double distance_to_segment(const FlatPoint& p, const FlatPoint& a,
                           const FlatPoint& b) {
  const double dx = b.x - a.x;
  const double dy = b.y - a.y;
  const double len2 = dx * dx + dy * dy;
  const double px = p.x - a.x;
  const double py = p.y - a.y;
  if (len2 <= 0.0) return std::sqrt(px * px + py * py);
  const double t = (px * dx + py * dy) / len2;
  if (t <= 0.0) return std::sqrt(px * px + py * py);
  if (t >= 1.0) {
    const double qx = p.x - b.x;
    const double qy = p.y - b.y;
    return std::sqrt(qx * qx + qy * qy);
  }
  const double cross = dx * py - dy * px;
  return std::sqrt((cross * cross) / len2);
}

struct FlatContour {
  std::vector<FlatPoint> points;
  bool closed = false;
};

struct Flattener {
  std::vector<FlatContour> contours;
  FlatContour active;
  bool have_active = false;

  void finish_active() {
    if (!have_active) return;
    contours.push_back(std::move(active));
    active = FlatContour{};
    have_active = false;
  }

  void start(Point p) {
    finish_active();
    have_active = true;
    active.closed = false;
    active.points.push_back({p.x, p.y});
  }

  void append_point(Point p) {
    if (!have_active) return;
    active.points.push_back({p.x, p.y});
  }

  void append_cubic(const FlatPoint& p0, const FlatPoint& p1,
                    const FlatPoint& p2, const FlatPoint& p3, int depth) {
    if (!have_active) return;
    const bool flat =
        depth >= kMaxFlattenDepth ||
        (distance_to_segment(p1, p0, p3) <= kFlattenTolerance &&
         distance_to_segment(p2, p0, p3) <= kFlattenTolerance);
    if (flat) {
      active.points.push_back(p3);
      return;
    }
    const FlatPoint p01 = midpoint(p0, p1);
    const FlatPoint p12 = midpoint(p1, p2);
    const FlatPoint p23 = midpoint(p2, p3);
    const FlatPoint p012 = midpoint(p01, p12);
    const FlatPoint p123 = midpoint(p12, p23);
    const FlatPoint p0123 = midpoint(p012, p123);
    append_cubic(p0, p01, p012, p0123, depth + 1);
    append_cubic(p0123, p123, p23, p3, depth + 1);
  }

  void record_cubic(Point c1, Point c2, Point end) {
    if (!have_active) return;
    const FlatPoint p0 = active.points.back();
    append_cubic(p0, {c1.x, c1.y}, {c2.x, c2.y}, {end.x, end.y}, 0);
  }
};

std::vector<FlatContour> flatten_path(const Path& path) {
  Flattener flattener;
  for (const Path::Step& step : path.steps()) {
    switch (step.kind) {
      case Path::Kind::Move:
        flattener.start(step.p0);
        break;
      case Path::Kind::Line:
        flattener.append_point(step.p0);
        break;
      case Path::Kind::Cubic:
        flattener.record_cubic(step.p0, step.p1, step.p2);
        break;
      case Path::Kind::Close:
        if (flattener.have_active) flattener.active.closed = true;
        break;
    }
  }
  flattener.finish_active();
  return std::move(flattener.contours);
}

}  // namespace

void Path::move_to(Point p) {
  if (!finite_point(p)) return;
  if (!steps_.empty() && steps_.back().kind == Kind::Move) {
    steps_.back().p0 = p;
    return;
  }
  steps_.push_back(Step{Kind::Move, p, {}, {}});
}

void Path::line_to(Point p) {
  if (!finite_point(p)) return;
  if (steps_.empty()) {
    steps_.push_back(Step{Kind::Move, p, {}, {}});
    steps_.push_back(Step{Kind::Line, p, {}, {}});
    return;
  }
  if (steps_.back().kind == Kind::Close) {
    const Point start = current_part_start(steps_);
    steps_.push_back(Step{Kind::Move, start, {}, {}});
  }
  steps_.push_back(Step{Kind::Line, p, {}, {}});
}

void Path::cubic_to(Point c1, Point c2, Point end) {
  if (!finite_point(c1) || !finite_point(c2) || !finite_point(end)) return;
  if (steps_.empty()) {
    steps_.push_back(Step{Kind::Move, c1, {}, {}});
    steps_.push_back(Step{Kind::Cubic, c1, c2, end});
    return;
  }
  if (steps_.back().kind == Kind::Close) {
    const Point start = current_part_start(steps_);
    steps_.push_back(Step{Kind::Move, start, {}, {}});
  }
  steps_.push_back(Step{Kind::Cubic, c1, c2, end});
}

void Path::close() {
  if (steps_.empty() || steps_.back().kind == Kind::Close) return;
  steps_.push_back(Step{Kind::Close, {}, {}, {}});
}

void Path::clear() { steps_.clear(); }

bool Path::empty() const {
  for (const Step& step : steps_) {
    if (step.kind == Kind::Line || step.kind == Kind::Cubic) return false;
  }
  return true;
}

void Canvas::fill_path(const Path& path, Color c) {
  if (path.empty()) return;
  const std::vector<FlatContour> contours = flatten_path(path);
  double left = 0.0;
  double top = 0.0;
  double right = 0.0;
  double bottom = 0.0;
  bool first = true;
  for (const FlatContour& contour : contours) {
    for (const FlatPoint& p : contour.points) {
      if (first) {
        left = right = p.x;
        top = bottom = p.y;
        first = false;
      } else {
        if (p.x < left) left = p.x;
        if (p.x > right) right = p.x;
        if (p.y < top) top = p.y;
        if (p.y > bottom) bottom = p.y;
      }
    }
  }
  if (first || !(right > left) || !(bottom > top)) return;

  struct Event {
    double x;
    int delta;
  };
  std::vector<Event> events;
  const double height = bottom - top;
  const double row_height =
      height <= static_cast<double>(kMaxFillRows)
          ? 1.0
          : height / static_cast<double>(kMaxFillRows);
  const Rect bounds{static_cast<float>(left), static_cast<float>(top),
                    static_cast<float>(right - left),
                    static_cast<float>(bottom - top)};
  for (int row = 0; row < kMaxFillRows; ++row) {
    const double row_y = top + static_cast<double>(row) * row_height;
    if (row_y >= bottom) break;
    double row_bottom = row_y + row_height;
    if (row_bottom > bottom) row_bottom = bottom;
    if (!(row_bottom > row_y)) break;
    const double y = (row_y + row_bottom) * 0.5;
    events.clear();
    for (const FlatContour& contour : contours) {
      const size_t count = contour.points.size();
      if (count < 2) continue;
      for (size_t i = 0; i < count; ++i) {
        const FlatPoint& a = contour.points[i];
        const FlatPoint& b = contour.points[(i + 1) % count];
        if (a.y == b.y) continue;
        int delta = 0;
        if (a.y <= y && b.y > y)
          delta = 1;
        else if (b.y <= y && a.y > y)
          delta = -1;
        else
          continue;
        const double x =
            a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y);
        events.push_back({x, delta});
      }
    }
    std::sort(events.begin(), events.end(),
              [](const Event& a, const Event& b) { return a.x < b.x; });
    int winding = 0;
    double span_start = 0.0;
    bool in_span = false;
    for (const Event& event : events) {
      const int next = winding + event.delta;
      if (winding == 0 && next != 0) {
        span_start = event.x;
        in_span = true;
      } else if (winding != 0 && next == 0) {
        if (in_span) {
          const double x0 = std::max(span_start, left);
          const double x1 = std::min(event.x, right);
          if (x1 > x0) {
            Rect piece{static_cast<float>(x0), static_cast<float>(row_y),
                       static_cast<float>(x1 - x0),
                       static_cast<float>(row_bottom - row_y)};
            piece = piece.intersected(bounds);
            if (!piece.is_empty()) fill_rect(piece, c);
          }
        }
        in_span = false;
      }
      winding = next;
    }
  }
}

void Canvas::stroke_path(const Path& path, Color c, float width) {
  if (path.empty() || !(width > 0.0f)) return;
  const std::vector<FlatContour> contours = flatten_path(path);
  for (const FlatContour& contour : contours) {
    const size_t count = contour.points.size();
    if (count < 2) continue;
    for (size_t i = 0; i + 1 < count; ++i) {
      const FlatPoint& a = contour.points[i];
      const FlatPoint& b = contour.points[i + 1];
      stroke_line({static_cast<float>(a.x), static_cast<float>(a.y)},
                  {static_cast<float>(b.x), static_cast<float>(b.y)}, c,
                  width);
    }
    if (contour.closed) {
      const FlatPoint& a = contour.points.back();
      const FlatPoint& b = contour.points.front();
      stroke_line({static_cast<float>(a.x), static_cast<float>(a.y)},
                  {static_cast<float>(b.x), static_cast<float>(b.y)}, c,
                  width);
    }
  }
}

}  // namespace kumiko
