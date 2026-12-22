#include "kumikokit/ui/overlay.h"

#include "kumikokit/events.h"
#include "kumikokit/ui/root_view.h"

namespace kumiko {

OverlayLayer::~OverlayLayer() {
  if (on_destroyed_) on_destroyed_();
}

void OverlayLayer::dismiss() {
  std::function<void()> cb = std::move(on_dismissed_);
  close();  // deletes this
  if (cb) cb();
}

View* OverlayLayer::hit_test(Point p) {
  if (!visible()) return nullptr;
  if (View* content = hit_content(p)) return content;
  return this;  // blanket: swallows everything outside the content
}

bool OverlayLayer::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Down && dismiss_on_outside_press()) {
    RootView* r = root();  // `this` dies inside dismiss(); keep the root
    dismiss();
    if (r) r->dispatch_mouse(e);  // layer is at the origin: pos is root
  }
  return true;
}

bool OverlayLayer::on_key(const KeyEvent& e) {
  if (e.kind == KeyKind::Down && e.vk == kKeyEscape &&
      dismiss_on_escape())
    dismiss();
  return true;  // modal: swallow all keys while open
}

void OverlayLayer::on_root_resized(Size root_size) {
  set_bounds({0, 0, root_size.w, root_size.h});
}

void OverlayLayer::grab_focus() {
  RootView* r = root();
  if (!r) return;
  prev_focus_ = r->focused() ? r->focused()->a11y_id() : 0;
  r->set_focus(this);
  on_open(*r);
}

void OverlayLayer::close() {
  RootView* r = root();
  if (!r) return;
  on_closing(*r);
  // Focus inside the layer dies with it: restore the pre-open target
  // (possibly nothing) while the views are still alive.
  const uint64_t id = a11y_id();
  if (contains(r->focused())) r->set_focus(r->find_view(prev_focus_));
  if (!r->find_view(id)) return;  // a focus callback closed the layer
  std::function<void()> cb = std::move(on_closed_);
  r->remove_child(this);  // deletes this
  if (cb) cb();
}

}  // namespace kumiko
