#include "kumikokit/ui/root_view.h"

#include <algorithm>
#include <cmath>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "raster/device_space.h"

namespace kumiko {

namespace {

// The canvas attached for the current paint updates ui_scale(); damage
// mapping itself uses the scale kept by the Root.
double attached_scale() {
  const float scale = ui_scale();
  return scale > 0.0f ? static_cast<double>(scale) : 1.0;
}

}  // namespace

RootView::RootView() = default;

RootView::~RootView() { *alive_ = false; }

void RootView::set_size(Size s) {
  set_bounds({0, 0, s.w, s.h});
}

void RootView::layout() {
  const Size s = size();
  for (const auto& child : children()) child->on_root_resized(s);
  View::layout();
}

void RootView::dispatch_paint(Canvas& canvas) {
  const double paint_scale = attached_scale();
  if (paint_scale != damage_scale_) {
    damage_.full = true;
    damage_.rects.clear();
    damage_scale_ = paint_scale;
  }
  const Damage damage = take_damage();
  if (damage.full || damage.rects.empty()) {
    paint_tree(canvas);
    return;
  }
  // One clipped pass per damaged rect; the canvas clip intersects with
  // the per-view bounds clips inside paint_tree. Damage rects are whole
  // device pixels at damage_scale_; inset the inverse logical clip slightly
  // so the canvas transform rounds it back to exactly those device edges.
  const double scale = damage_scale_;
  for (const Rect& r : damage.rects) {
    const double x0 = (static_cast<double>(r.x) + 0.25) / scale;
    const double y0 = (static_cast<double>(r.y) + 0.25) / scale;
    const double x1 = (static_cast<double>(r.right()) - 0.25) / scale;
    const double y1 = (static_cast<double>(r.bottom()) - 0.25) / scale;
    const Rect clip{static_cast<float>(x0), static_cast<float>(y0),
                    static_cast<float>(x1 - x0),
                    static_cast<float>(y1 - y0)};
    canvas.save();
    canvas.push_clip(clip);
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
        local.click_count = click_count_for(e, target->a11y_id());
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

void RootView::reset_click_count(const View* view) {
  if (!view || !has_click_ || view->a11y_id() != last_click_target_) return;
  click_reset_ = true;
}

void RootView::dispatch_mouse_forwarded(const MouseEvent& e) {
  MouseEvent copy = e;
  copy.click_count = last_click_raw_ > 0 ? last_click_raw_ : 1;
  click_reset_ = true;
  dispatch_mouse(copy);
}

int RootView::click_count_for(const MouseEvent& e, uint64_t target_id) {
  const int raw = e.click_count > 0 ? e.click_count : 1;
  const int button = static_cast<int>(e.button);
  const bool reset = click_reset_;
  click_reset_ = false;
  int count;
  if (!has_click_ && !reset) {
    count = raw;
  } else if (!reset && has_click_ && target_id == last_click_target_ &&
             button == last_click_button_ && raw > 1 &&
             raw == last_click_raw_ + 1) {
    count = last_click_delivered_ + 1;
  } else {
    count = 1;
  }
  has_click_ = true;
  last_click_target_ = target_id;
  last_click_button_ = button;
  last_click_raw_ = raw;
  last_click_delivered_ = count;
  return count;
}

bool RootView::update_held_space(const KeyEvent& e) {
  // A fresh Down ends any previous press and clears a stale suppression
  // (including when a held Space lost its Up). A repeat of another key is
  // not a repeat of the held Space either.
  if (e.kind == KeyKind::Down) {
    if (!e.repeat || e.vk != kKeySpace) {
      space_suppress_ = false;
      space_drop_char_ = false;
      return false;
    }
    return space_suppress_;
  }
  if (e.kind == KeyKind::Up && e.vk == kKeySpace) {
    space_suppress_ = false;
    space_drop_char_ = false;
  }
  return false;
}

bool RootView::note_ime_key(const KeyEvent& e) {
  const bool repeat = update_held_space(e);
  if (repeat) space_drop_char_ = false;  // dropped at insertText instead
  return repeat;
}

bool RootView::dispatch_key(const KeyEvent& e) {
  if (input_blocked_) return false;
  const auto alive = alive_;
  if (update_held_space(e)) space_drop_char_ = true;  // repeat pair's Char

  if (e.kind == KeyKind::Char && e.ch == ' ' && space_drop_char_) {
    space_drop_char_ = false;
    return true;
  }

  const uint64_t focus_before = focused_ ? focused_->a11y_id() : 0;
  bool handled = focused_ ? focused_->on_key(e) : false;
  if (!*alive) return handled;
  if (!handled && e.kind == KeyKind::Down && e.vk == kKeyTab && !e.ctrl &&
      !e.alt && !e.accel) {
    advance_focus(e.shift);
    return true;
  }
  // Modal trap: the dialog layer sees keys its children did not handle
  // (Escape closes it; it swallows the rest).
  if (!handled && focus_trap_ && focus_trap_ != focused_) {
    focus_trap_->on_key(e);
    handled = true;
    if (!*alive) return true;
  }
  if (!handled && e.kind == KeyKind::Down) {
    for (const auto& child : children()) {
      const bool child_handled = child->on_root_key(e);
      if (!*alive) return child_handled;
      if (child_handled) {
        handled = true;
        break;
      }
    }
  }
  if (!*alive) return handled;
  if (e.kind == KeyKind::Down && e.vk == kKeySpace && handled) {
    const uint64_t focus_after = focused_ ? focused_->a11y_id() : 0;
    if (focus_after != focus_before) {
      space_suppress_ = true;
      space_drop_char_ = true;
    }
  } else if (e.kind == KeyKind::Char && e.ch == ' ' && handled) {
    // The Char was consumed by the view that had focus (for example a
    // ToolbarButton or menu item acting on Char); repeats of this held
    // press must not type into the focus that handler moved to.
    const uint64_t focus_after = focused_ ? focused_->a11y_id() : 0;
    if (focus_after != focus_before) {
      space_suppress_ = true;
      space_drop_char_ = false;
    }
  }
  return handled;
}

DropKind RootView::find_drop_target(const DragInfo& info, View** target,
                                    Point* local_position) const {
  if (target) *target = nullptr;
  if (input_blocked_) return DropKind::None;
  View* hit = const_cast<RootView*>(this)->hit_test(info.position);
  if (!hit) return DropKind::None;
  for (View* v = hit; v; v = v->parent()) {
    if (focus_trap_ && !focus_trap_->contains(v)) return DropKind::None;
    DragInfo local = info;
    local.position = v->point_from_root(info.position);
    DropKind kind = v->accepts_drop(local);
    if (kind == DropKind::Files && !info.files) kind = DropKind::None;
    if (kind == DropKind::Text && !info.text) kind = DropKind::None;
    if (kind != DropKind::None) {
      if (target) *target = v;
      if (local_position) *local_position = local.position;
      return kind;
    }
    if (v == focus_trap_) break;
  }
  return DropKind::None;
}

void RootView::clear_active_drag() {
  drag_target_id_ = 0;
  drag_kind_ = DropKind::None;
  drag_local_position_ = {};
  drag_info_ = {};
}

void RootView::cancel_active_drag() {
  const uint64_t id = drag_target_id_;
  clear_active_drag();
  if (!id) return;
  if (View* target = find_view(id)) target->on_drag_leave();
}

void RootView::discard_pending_in(const View* v, bool hidden,
                                  std::vector<uint64_t>* leave_ids) {
  for (auto it = pending_drops_.begin(); it != pending_drops_.end();) {
    View* target = find_view(it->second.view_id);
    if (!target || v->contains(target)) {
      if (hidden && target) {
        const uint64_t id = target->a11y_id();
        if (std::find(leave_ids->begin(), leave_ids->end(), id) ==
            leave_ids->end())
          leave_ids->push_back(id);
      }
      it = pending_drops_.erase(it);
    } else {
      ++it;
    }
  }
}

DropKind RootView::dispatch_drag(const DragInfo& info) {
  const auto alive = alive_;
  if (input_blocked_) {
    if (drag_target_id_) cancel_active_drag();
    return DropKind::None;
  }
  View* found = nullptr;
  Point local{};
  DropKind kind = find_drop_target(info, &found, &local);
  const uint64_t old_id = drag_target_id_;
  if (old_id != 0) {
    View* old = find_view(old_id);
    if (old && old == found) {
      drag_kind_ = kind;
      drag_local_position_ = local;
      drag_info_ = info;
      DragInfo view_info = info;
      view_info.position = local;
      old->on_drag_move(view_info);
      if (!*alive) return kind;
      if (drag_target_id_ != old_id) return DropKind::None;
      View* verified = nullptr;
      Point verified_local{};
      DropKind verified_kind =
          find_drop_target(info, &verified, &verified_local);
      if (verified != old) {
        cancel_active_drag();
        if (!*alive) return DropKind::None;
        return DropKind::None;
      }
      drag_kind_ = verified_kind;
      drag_local_position_ = verified_local;
      drag_info_ = info;
      return verified_kind;
    }
    clear_active_drag();
    if (old) {
      old->on_drag_leave();
      if (!*alive) return DropKind::None;
    }
  }
  if (input_blocked_) return DropKind::None;
  found = nullptr;
  local = {};
  kind = find_drop_target(info, &found, &local);
  if (!found) return DropKind::None;
  drag_target_id_ = found->a11y_id();
  drag_kind_ = kind;
  drag_local_position_ = local;
  drag_info_ = info;
  const uint64_t target_id = drag_target_id_;
  DragInfo view_info = info;
  view_info.position = local;
  found->on_drag_enter(view_info);
  if (!*alive) return kind;
  if (drag_target_id_ != target_id) return DropKind::None;
  View* verified = nullptr;
  Point verified_local{};
  DropKind verified_kind =
      find_drop_target(info, &verified, &verified_local);
  if (verified != found) {
    cancel_active_drag();
    if (!*alive) return DropKind::None;
    return DropKind::None;
  }
  drag_kind_ = verified_kind;
  drag_local_position_ = verified_local;
  drag_info_ = info;
  return verified_kind;
}

void RootView::dispatch_drag_leave() {
  const uint64_t id = drag_target_id_;
  clear_active_drag();
  if (!id) return;
  if (View* target = find_view(id)) target->on_drag_leave();
}

void RootView::dispatch_drop(const DropEvent& event) {
  const uint64_t id = drag_target_id_;
  const DragInfo info = drag_info_;
  if (!id) return;
  View* found = nullptr;
  Point local_position{};
  const DropKind kind = find_drop_target(info, &found, &local_position);
  if (!found || found->a11y_id() != id ||
      (kind != DropKind::Files && kind != DropKind::Text)) {
    cancel_active_drag();
    return;
  }
  clear_active_drag();
  DropEvent local = event;
  local.position = found->point_from_root(event.position);
  local.kind = kind;
  found->on_drop(local);
}

uint64_t RootView::release_drag_drop(DropKind* kind_out) {
  if (kind_out) *kind_out = DropKind::None;
  const uint64_t id = drag_target_id_;
  if (!id || (drag_kind_ != DropKind::Files &&
              drag_kind_ != DropKind::Text)) {
    clear_active_drag();
    return 0;
  }
  View* found = nullptr;
  Point local_position{};
  const DropKind kind = find_drop_target(drag_info_, &found, &local_position);
  if (!found || found->a11y_id() != id ||
      (kind != DropKind::Files && kind != DropKind::Text)) {
    cancel_active_drag();
    return 0;
  }
  uint64_t token = ++next_drop_token_;
  if (token == 0) token = ++next_drop_token_;
  pending_drops_[token] = {id, kind, local_position};
  if (kind_out) *kind_out = kind;
  clear_active_drag();
  return token;
}

void RootView::set_focus_trap(View* v) {
  focus_trap_ = v;
  if (v && drag_target_id_) cancel_active_drag();
}

bool RootView::deliver_drop(uint64_t token, const DropEvent& event) {
  const auto it = pending_drops_.find(token);
  if (it == pending_drops_.end()) return false;
  const PendingDrop pending = it->second;
  pending_drops_.erase(it);
  View* target = find_view(pending.view_id);
  if (!target) return false;
  DropEvent local = event;
  local.position = pending.position;
  local.kind = pending.kind;
  target->on_drop(local);
  return true;
}

void RootView::fail_drop(uint64_t token) {
  const auto it = pending_drops_.find(token);
  if (it == pending_drops_.end()) return;
  const PendingDrop pending = it->second;
  pending_drops_.erase(it);
  View* target = find_view(pending.view_id);
  if (target) target->on_drag_leave();
}

void RootView::discard_drop(uint64_t token) { pending_drops_.erase(token); }

bool RootView::set_focus(View* v) {
  if (v && (!v->can_focus() || !v->shown())) v = nullptr;
  if (v == focused_) return true;
  const auto alive = alive_;
  View* old = focused_;
  focused_ = v;
  if (old) a11y::notify(*old, a11y::Change::Focused);
  if (v) a11y::notify(*v, a11y::Change::Focused);
  // Either callback may delete its view or move the focus again, so neither
  // view is touched after its callback.
  if (old) old->invalidate();
  if (v) v->invalidate();
  if (old) old->on_blur();
  if (!*alive) return true;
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
  if (drag_target_id_ == v->a11y_id()) clear_active_drag();
  for (auto it = pending_drops_.begin(); it != pending_drops_.end();) {
    if (it->second.view_id == v->a11y_id())
      it = pending_drops_.erase(it);
    else
      ++it;
  }
}

void RootView::release_subtree(View* v, bool hidden) {
  const auto alive = alive_;
  std::vector<uint64_t> pending_leave;
  discard_pending_in(v, hidden, &pending_leave);
  // Each callback may delete any of these views, `v` included, so what is
  // still to be told is held by id.
  const auto id_within = [v](View* held) {
    return v->contains(held) ? held->a11y_id() : 0;
  };
  const uint64_t pressed = id_within(mouse_target_);
  const uint64_t hovered = id_within(hovered_);
  const uint64_t focused = id_within(focused_);
  const uint64_t drag = drag_target_id_ && find_view(drag_target_id_) &&
                                id_within(find_view(drag_target_id_))
                            ? drag_target_id_
                            : 0;
  if (drag) clear_active_drag();
  if (hovered) hovered_ = nullptr;
  if (pressed) cancel_press();
  if (!*alive) return;
  for (uint64_t id : pending_leave) {
    if (!*alive) return;
    if (View* target = find_view(id)) target->on_drag_leave();
  }
  if (!*alive) return;
  if (hovered)
    if (View* left = find_view(hovered))
      left->on_mouse({MouseKind::Leave, {}, MouseButton::None, 0});
  if (!*alive) return;
  if (drag)
    if (View* target = find_view(drag)) target->on_drag_leave();
  if (!*alive) return;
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
  const auto alive = alive_;
  input_blocked_ = blocked;
  if (!blocked) return;
  if (drag_target_id_) cancel_active_drag();
  if (!*alive) return;
  cancel_press();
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

void RootView::invalidate_view(const View& view) {
  if (damage_.full) {
    notify_damage();
    return;
  }
  if (view.bounds().is_empty()) return;
  const double scale = damage_scale_;
  raster::DeviceSpace space{scale, scale, 0.0, 0.0};
  std::vector<const View*> chain;
  for (const View* v = &view; v && v != this; v = v->parent())
    chain.push_back(v);
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const Rect& b = (*it)->bounds();
    space.translate({b.x, b.y});
  }
  const raster::PixelRect p = space.snap_out(
      {0.0f, 0.0f, view.bounds().w, view.bounds().h});
  if (p.empty()) return;
  add_device_damage({static_cast<float>(p.x0), static_cast<float>(p.y0),
                     static_cast<float>(p.w()),
                     static_cast<float>(p.h())});
}

void RootView::invalidate_rect(const Rect& r) {
  if (damage_.full) {
    notify_damage();
    return;
  }
  if (r.is_empty()) return;
  const double scale = damage_scale_;
  const raster::DeviceSpace space{scale, scale, 0.0, 0.0};
  const raster::PixelRect p = space.snap_out(r);
  if (p.empty()) return;
  add_device_damage({static_cast<float>(p.x0), static_cast<float>(p.y0),
                     static_cast<float>(p.w()),
                     static_cast<float>(p.h())});
}

void RootView::add_device_damage(Rect acc) {
  const double scale = damage_scale_;
  const double root_w =
      std::ceil(scale * std::max(0.0f, size().w));
  const double root_h =
      std::ceil(scale * std::max(0.0f, size().h));
  const double x0 = std::max(0.0, static_cast<double>(acc.x));
  const double y0 = std::max(0.0, static_cast<double>(acc.y));
  const double x1 =
      std::min(root_w, static_cast<double>(acc.right()));
  const double y1 =
      std::min(root_h, static_cast<double>(acc.bottom()));
  if (x1 <= x0 || y1 <= y0) return;  // nothing on screen changed
  acc = {static_cast<float>(x0), static_cast<float>(y0),
         static_cast<float>(x1 - x0), static_cast<float>(y1 - y0)};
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
