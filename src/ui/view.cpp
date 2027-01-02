#include "kumikokit/ui/view.h"

#include <algorithm>
#include <atomic>

#include "kumikokit/canvas.h"
#include "kumikokit/ui/root_view.h"

namespace kumiko {

namespace {
std::atomic<uint64_t> g_next_a11y_id{1};
}

View::View()
    : a11y_id_(g_next_a11y_id.fetch_add(1, std::memory_order_relaxed)) {}

View::~View() {
  if (RootView* r = root()) r->on_view_removed(this);
}

namespace {

// Every removed view reports to the root (focus/hover/grab bookkeeping),
// not just the subtree root — a removed subtree can hold the focused
// view, and descendants lose root reachability as soon as the top is
// detached.
void report_removed(View* v, RootView& r) {
  r.on_view_removed(v);
  for (auto& child : v->children()) report_removed(child.get(), r);
}

}  // namespace

std::unique_ptr<View> View::remove_child(View* child) {
  auto find = [&] {
    return std::find_if(children_.begin(), children_.end(),
                        [&](const auto& p) { return p.get() == child; });
  };
  auto it = find();
  if (it == children_.end()) return nullptr;
  RootView* r = root();
  if (r) {
    // While still attached, so the views can stop timers and IME.
    r->release_subtree(child);
    it = find();  // the callbacks may have changed the children
    if (it == children_.end()) return nullptr;
  }
  std::unique_ptr<View> owned = std::move(*it);
  children_.erase(it);
  if (r) {
    a11y::notify(*this, a11y::Change::Structure);
    report_removed(owned.get(), *r);
    // The detached subtree is no longer painted; invalidate the area it
    // occupied while its parent chain still maps to device pixels.
    r->invalidate_view(*owned);
  }
  owned->parent_ = nullptr;
  return owned;
}

RootView* View::root() {
  return parent_ ? parent_->root() : nullptr;
}

void View::set_bounds(const Rect& r) {
  if (bounds_.x == r.x && bounds_.y == r.y && bounds_.w == r.w &&
      bounds_.h == r.h)
    return;
  invalidate();  // the area being vacated
  bounds_ = r;
  layout();
  invalidate();
}

bool View::contains(const View* v) const {
  for (; v; v = v->parent_)
    if (v == this) return true;
  return false;
}

bool View::shown() const {
  for (const View* v = this; v; v = v->parent_)
    if (!v->visible_) return false;
  return true;
}

Rect View::visible_rect() const {
  Rect visible{0, 0, bounds_.w, bounds_.h};
  Point offset{0, 0};
  const View* v = this;
  while (v->parent_) {
    offset.x += v->bounds_.x;
    offset.y += v->bounds_.y;
    v = v->parent_;
    const Rect clip{-offset.x, -offset.y, v->bounds_.w, v->bounds_.h};
    visible = visible.intersected(clip);
    if (visible.is_empty()) break;
  }
  return visible;
}

View* View::find_view(uint64_t a11y_id) {
  if (a11y_id_ == a11y_id) return this;
  for (auto& child : children_)
    if (View* found = child->find_view(a11y_id)) return found;
  return nullptr;
}

void View::layout() {
  for (auto& child : children_) child->layout();
}

void View::paint_tree(Canvas& canvas) {
  if (!visible_ || bounds_.w <= 0 || bounds_.h <= 0) return;
  canvas.save();
  canvas.translate({bounds_.x, bounds_.y});
  canvas.push_clip({0, 0, bounds_.w, bounds_.h});
  on_paint(canvas);
  for (auto& child : children_) child->paint_tree(canvas);
  canvas.pop_clip();
  canvas.restore();
}

View* View::hit_test(Point p) {
  if (!visible_ || !Rect{0, 0, bounds_.w, bounds_.h}.contains(p)) return nullptr;
  Point local{p.x, p.y};
  for (auto it = children_.rbegin(); it != children_.rend(); ++it) {
    View* hit = (*it)->hit_test(
        {local.x - (*it)->bounds_.x, local.y - (*it)->bounds_.y});
    if (hit) return hit;
  }
  return this;
}

void View::set_visible(bool v) {
  if (visible_ == v) return;
  visible_ = v;
  if (parent_) a11y::notify(*parent_, a11y::Change::Structure);
  invalidate();
  if (visible_) return;
  if (RootView* r = root())
    r->release_subtree(this, true);  // may delete this
}

Point View::point_to_root(Point p) const {
  const View* v = this;
  while (v) {
    p.x += v->bounds_.x;
    p.y += v->bounds_.y;
    v = v->parent_;
  }
  return p;
}

Point View::point_from_root(Point p) const {
  const View* v = this;
  while (v) {
    p.x -= v->bounds_.x;
    p.y -= v->bounds_.y;
    v = v->parent_;
  }
  return p;
}

void View::invalidate() {
  if (RootView* r = root()) r->invalidate_view(*this);
}

bool View::a11y_perform(a11y::Action action, std::string_view, double) {
  if (action != a11y::Action::Focus) return false;
  if (!visible() || !can_focus() || !a11y_enabled()) return false;
  RootView* r = root();
  return r && r->set_focus(this);
}

}  // namespace kumiko
