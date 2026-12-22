#pragma once

#include <functional>

#include "kumikokit/ui/view.h"

namespace kumiko {

struct MouseEvent;
struct KeyEvent;

// Full-window modal overlay base: menus (MenuLayer) and dialogs
// (DialogLayer). A layer is the root's topmost child while open,
// swallows all input outside its content, grabs keyboard focus for
// Escape (restoring it on close), and removes itself on close().
// Pressing a layer never disturbs the current focus
// (steals_focus_on_press is false).
class OverlayLayer : public View {
 public:
  ~OverlayLayer() override;

  bool can_focus() const override { return true; }
  bool steals_focus_on_press() const override { return false; }

  View* hit_test(Point p) override final;
  bool on_mouse(const MouseEvent& e) override;
  bool on_key(const KeyEvent& e) override;

  // Fires after the layer detaches.
  void set_on_closed(std::function<void()> cb) { on_closed_ = std::move(cb); }
  // Fires after on_closed when the user dismissed the layer (Escape or an
  // outside press) rather than the app closing it.
  void set_on_dismissed(std::function<void()> cb) {
    on_dismissed_ = std::move(cb);
  }
  // Fires whenever the layer is destroyed, including with its window. For
  // views that hold a pointer to their popup.
  void set_on_destroyed(std::function<void()> cb) {
    on_destroyed_ = std::move(cb);
  }

  // Keeps the modal/menu blanket covering the whole root after a resize.
  void on_root_resized(Size root_size) override;

  // Captures the current focus and focuses the layer. Call once the
  // layer is attached and sized.
  void grab_focus();
  // Restores the captured focus and detaches (deletes this). Safe to
  // call from within the layer's own event handlers: no member is
  // touched after remove_child.
  void close();

 protected:
  // The content under `p` (layer-local == root coords, the layer sits
  // at the origin), or nullptr when the blanket is hit.
  virtual View* hit_content(Point p) = 0;
  virtual bool dismiss_on_escape() const { return true; }
  // Menus: outside press closes and the click is re-delivered
  // underneath. Dialogs: outside press just flashes/blocks (modal).
  virtual bool dismiss_on_outside_press() const { return false; }
  virtual void on_open(RootView&) {}
  virtual void on_closing(RootView&) {}

 private:
  void dismiss();

  uint64_t prev_focus_ = 0;  // a11y id; the view may be gone by close()
  std::function<void()> on_closed_;
  std::function<void()> on_dismissed_;
  std::function<void()> on_destroyed_;
};

}  // namespace kumiko
