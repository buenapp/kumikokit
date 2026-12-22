#include "kumikokit/ui/root_view.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"

namespace kumiko {

RootView::RootView() = default;

void RootView::set_size(Size s) {
  set_bounds({0, 0, s.w, s.h});
}

void RootView::layout() {
  const Size s = size();
  for (const auto& child : children()) child->on_root_resized(s);
  View::layout();
}

void RootView::dispatch_paint(Canvas& canvas) {
  const Damage damage = take_damage();
  if (damage.full || damage.rects.empty()) {
    paint_tree(canvas);
    return;
  }
  // One clipped pass per damaged rect; the canvas clip intersects with
  // the per-view bounds clips inside paint_tree.
  for (const Rect& r : damage.rects) {
    canvas.save();
    canvas.push_clip(r);
    paint_tree(canvas);
    canvas.pop_clip();
    canvas.restore();
  }
}

void RootView::dispatch_mouse(const MouseEvent& e) {
  if (input_blocked_) {
    if (e.kind == MouseKind::Down) set_focus(nullptr);
    return;
  }
  switch (e.kind) {
    case MouseKind::Down: {
      View* target = hit_test(e.pos);
      if (target) {
        mouse_target_ = target;
        ++buttons_down_;
        // Focus the deepest mouse-focusable view in the hit chain.
        // Chrome that opts out (menu bars, overlay layers) leaves
        // focus untouched — whether the opt-out view is the focusable
        // endpoint or a view climbed over.
        bool touch_focus = true;
        View* f = target;
        while (f && !f->focusable_via_mouse()) {
          if (!f->steals_focus_on_press()) {
            touch_focus = false;
            break;
          }
          f = f->parent();
        }
        if (f && !f->steals_focus_on_press()) touch_focus = false;
        if (touch_focus) set_focus(f);
        if (mouse_target_ != target) break;  // removed by a focus handler
        MouseEvent local = e;
        local.pos = target->point_from_root(e.pos);
        target->on_mouse(local);
        if (mouse_target_ == target)
          update_cursor(target->cursor_shape());
      } else {
        set_focus(nullptr);
        update_cursor(CursorShape::Default);
      }
      break;
    }
    case MouseKind::Up: {
      View* target = mouse_target_ ? mouse_target_ : hit_test(e.pos);
      // The grab ends before the handler runs: a view that hides or removes
      // itself here has its release already.
      if (buttons_down_ > 0 && --buttons_down_ == 0) mouse_target_ = nullptr;
      if (target) {
        MouseEvent local = e;
        local.pos = target->point_from_root(e.pos);
        target->on_mouse(local);
      }
      View* under = hit_test(e.pos);
      update_cursor(under ? under->cursor_shape() : CursorShape::Default);
      break;
    }
    case MouseKind::Move: {
      if (mouse_target_) {
        MouseEvent local = e;
        local.pos = mouse_target_->point_from_root(e.pos);
        mouse_target_->on_mouse(local);
        if (mouse_target_)
          update_cursor(mouse_target_->cursor_shape());
        break;
      }
      View* target = hit_test(e.pos);
      if (target != hovered_) {
        View* left = hovered_;
        hovered_ = target;
        if (left)
          left->on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
      }
      // Handlers may remove views; hovered_ is cleared when target goes.
      if (target && hovered_ == target) {
        MouseEvent local = e;
        local.pos = target->point_from_root(e.pos);
        target->on_mouse(local);
      }
      if (hovered_ != target) break;
      update_cursor(target ? target->cursor_shape() : CursorShape::Default);
      break;
    }
    case MouseKind::Leave: {
      if (hovered_ && !mouse_target_) {
        View* left = hovered_;
        hovered_ = nullptr;
        left->on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
      }
      if (!mouse_target_) update_cursor(CursorShape::Default);
      break;
    }
    case MouseKind::Wheel: {
      // Innermost-first bubbling so nested scroll views work: the view
      // under the cursor scrolls first; if it cannot consume the delta
      // (at its end, or not scrollable) the event climbs to ancestors.
      // A handler may delete views, so the ancestors are held by id.
      View* target = hit_test(e.pos);
      std::vector<uint64_t> ancestors;
      for (View* v = target ? target->parent() : nullptr; v; v = v->parent())
        ancestors.push_back(v->a11y_id());
      size_t next = 0;
      while (true) {
        if (target) {
          MouseEvent local = e;
          local.pos = target->point_from_root(e.pos);
          if (target->on_mouse(local)) break;
        }
        if (next == ancestors.size()) break;
        target = find_view(ancestors[next++]);
      }
      break;
    }
  }
}

bool RootView::dispatch_key(const KeyEvent& e) {
  if (input_blocked_) return false;
  bool handled = focused_ ? focused_->on_key(e) : false;
  if (!handled && e.kind == KeyKind::Down && e.vk == kKeyTab && !e.ctrl &&
      !e.alt && !e.accel) {
    advance_focus(e.shift);
    return true;
  }
  // Modal trap: the dialog layer sees keys its children did not handle
  // (Escape closes it; it swallows the rest).
  if (!handled && focus_trap_ && focus_trap_ != focused_) {
    focus_trap_->on_key(e);
    return true;
  }
  return handled;
}

bool RootView::set_focus(View* v) {
  if (v && (!v->can_focus() || !v->shown())) v = nullptr;
  if (v == focused_) return true;
  View* old = focused_;
  focused_ = v;
  // Either callback may delete its view or move the focus again, so neither
  // view is touched after its callback.
  if (old) old->invalidate();
  if (v) v->invalidate();
  if (old) old->on_blur();
  if (v && focused_ == v) v->on_focus();
  return true;
}

void RootView::advance_focus(bool reverse) {
  std::vector<View*> focusable;
  if (focus_trap_) {
    // The trap view itself (a key-swallowing overlay layer) is not part
    // of the cycle; traversal covers its descendants only.
    for (auto& child : focus_trap_->children())
      collect_focusable(child.get(), &focusable);
  } else {
    collect_focusable(this, &focusable);
  }
  if (focusable.empty()) return;
  auto it = std::find(focusable.begin(), focusable.end(), focused_);
  size_t next;
  if (it == focusable.end()) {
    next = reverse ? focusable.size() - 1 : 0;
  } else {
    size_t i = static_cast<size_t>(it - focusable.begin());
    next = reverse ? (i + focusable.size() - 1) % focusable.size()
                   : (i + 1) % focusable.size();
  }
  set_focus(focusable[next]);
}

void RootView::collect_focusable(View* v, std::vector<View*>* out) {
  if (!v->visible()) return;
  if (v->can_focus()) out->push_back(v);
  for (auto& child : v->children()) collect_focusable(child.get(), out);
}

void RootView::on_view_removed(View* v) {
  if (focus_trap_ == v) focus_trap_ = nullptr;
  if (mouse_target_ == v) {
    mouse_target_ = nullptr;
    buttons_down_ = 0;
  }
  if (hovered_ == v) hovered_ = nullptr;
  if (focused_ == v) focused_ = nullptr;
}

void RootView::release_subtree(View* v) {
  // Each callback may delete any of these views, `v` included, so what is
  // still to be told is held by id.
  const auto id_within = [v](View* held) {
    return v->contains(held) ? held->a11y_id() : 0;
  };
  const uint64_t pressed = id_within(mouse_target_);
  const uint64_t hovered = id_within(hovered_);
  const uint64_t focused = id_within(focused_);
  if (hovered) hovered_ = nullptr;
  if (pressed) cancel_press();
  if (hovered)
    if (View* left = find_view(hovered))
      left->on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
  if (focused && focused_ && focused_->a11y_id() == focused)
    set_focus(nullptr);
}

void RootView::cancel_press() {
  View* target = mouse_target_;
  mouse_target_ = nullptr;
  buttons_down_ = 0;
  // A release outside the view ends the press without activating it.
  if (target) target->on_mouse({MouseKind::Up, {-1, -1}, MouseButton::Left, 0});
}

void RootView::set_input_blocked(bool blocked) {
  input_blocked_ = blocked;
  if (blocked) cancel_press();
}

void RootView::update_cursor(CursorShape shape) {
  if (cursor_shape_ == shape) return;
  cursor_shape_ = shape;
  if (cursor_cb_) cursor_cb_(shape);
}

void RootView::invalidate() {
  damage_.full = true;
  damage_.rects.clear();
  notify_damage();
}

void RootView::invalidate_rect(const Rect& r) {
  if (damage_.full) {
    notify_damage();
    return;
  }
  Rect acc = r.intersected({0, 0, size().w, size().h});
  if (acc.is_empty()) return;  // nothing on screen changed
  // Clip edges must land on pixel boundaries; a fractional clip makes
  // Blend2D antialias the clip, which leaks layered fills as faint seams.
  const float x0 = std::floor(acc.x);
  const float y0 = std::floor(acc.y);
  const float x1 = std::ceil(acc.right());
  const float y1 = std::ceil(acc.bottom());
  acc = {x0, y0, x1 - x0, y1 - y0};
  // Merge with any overlapping rects until the set is disjoint.
  for (bool merged = true; merged;) {
    merged = false;
    for (size_t i = 0; i < damage_.rects.size(); ++i) {
      if (damage_.rects[i].intersects(acc)) {
        acc = damage_.rects[i].united(acc);
        damage_.rects.erase(damage_.rects.begin() + i);
        merged = true;
        break;
      }
    }
  }
  damage_.rects.push_back(acc);
  if (damage_.rects.size() > kMaxDamageRects) {
    Rect u;
    for (const Rect& d : damage_.rects) u = u.united(d);
    damage_.rects = {u};
  }
  notify_damage();
}

Damage RootView::take_damage() {
  Damage d = std::move(damage_);
  damage_ = Damage{};
  damage_.full = false;
  return d;
}

void RootView::notify_damage() {
  if (invalidate_cb_) invalidate_cb_();
}

void RootView::set_invalidate_callback(std::function<void()> cb) {
  invalidate_cb_ = std::move(cb);
}

}  // namespace kumiko
