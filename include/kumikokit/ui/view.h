#pragma once

#include <memory>
#include <string>
#include <vector>

#include "kumikokit/a11y.h"
#include "kumikokit/cursor.h"
#include "kumikokit/drop.h"
#include "kumikokit/geometry.h"

namespace kumiko {

class Canvas;
class RootView;
class IMETarget;
struct MouseEvent;
struct KeyEvent;

// Node of the owner-drawn view tree. Children are owned, painted in
// z-order (last on top) and clipped to their bounds; all event and paint
// coordinates are view-local.
class View {
 public:
  View();
  View(const View&) = delete;
  View& operator=(const View&) = delete;
  virtual ~View();

  // Hierarchy ------------------------------------------------------------

  template <typename T = View>
  T* add_child(std::unique_ptr<T> child) {
    T* raw = child.get();
    child->parent_ = this;
    children_.push_back(std::move(child));
    // Damage the area a newly attached view covers (overlays and rows are
    // often sized before they are inserted into a live tree).
    raw->invalidate();
    if (root()) a11y::notify(*this, a11y::Change::Structure);
    return raw;
  }
  // Detaches and returns `child` (no-op if not a direct child).
  std::unique_ptr<View> remove_child(View* child);
  View* parent() const { return parent_; }
  const std::vector<std::unique_ptr<View>>& children() const {
    return children_;
  }
  // Top of the tree, or nullptr when detached. A RootView returns itself.
  virtual RootView* root();
  // True when `v` is this view or a descendant of it.
  bool contains(const View* v) const;
  // The view with this a11y_id() in the subtree, or nullptr. Ids are never
  // reused, so holding one is safe where the view may be deleted meanwhile.
  View* find_view(uint64_t a11y_id);

  // Layout ---------------------------------------------------------------

  // Bounds relative to the parent's origin.
  void set_bounds(const Rect& r);
  const Rect& bounds() const { return bounds_; }
  Size size() const { return {bounds_.w, bounds_.h}; }
  // Intersection of this view's local bounds with its ancestors' clips, in
  // view-local logical coordinates. A view inside a ScrollView gets its
  // viewport-visible rectangle here.
  Rect visible_rect() const;
  // Places children, then recurses. Called top-down by the root after
  // resizes; containers override and call View::layout() at the end.
  virtual void layout();

  // Intrinsic height for a given content width (e.g. wrapped text, list
  // row total), or -1 when the view has none. ScrollView uses this to
  // size its content; containers that stretch children ignore it.
  virtual float preferred_height_for_width(float /*width*/) const {
    return -1;
  }
  // Called by a parent ScrollView after choosing a content width, before it
  // sizes and positions the content. May measure rows near the viewport for
  // that width and return the resulting height.
  virtual float prepare_height_for_width(float width,
                                         float /*viewport_height*/) const {
    return preferred_height_for_width(width);
  }

  // True when a parent ScrollView should keep this view pinned to the
  // bottom across viewport size changes while it was already at the bottom.
  virtual bool keeps_scroll_at_bottom() const { return false; }

  // Called once by a parent ScrollView before it probes preferred heights
  // for a new viewport size. Content can capture its previous layout
  // viewport and scroll anchor here.
  virtual void prepare_scroll_viewport(Size /*old_viewport*/,
                                       Size /*new_viewport*/) {}

  // Painting --------------------------------------------------------------

  // Translates to local coordinates, clips to bounds, paints this view
  // then its children.
  void paint_tree(Canvas& canvas);
  virtual void on_paint(Canvas&) {}

  // Hit-testing -----------------------------------------------------------

  // Deepest visible view containing `p` (local coordinates). Virtual:
  // overlay layers (MenuLayer) reroute hits outside their popups.
  virtual View* hit_test(Point p);

  bool visible() const { return visible_; }
  // Visible along with every ancestor.
  bool shown() const;
  // Hiding ends the focus, hover and press held in the subtree: the views get
  // on_blur, Leave and a release outside their bounds. A target hidden while a
  // drop read is pending gets one on_drag_leave when hidden.
  void set_visible(bool v);

  // Events -----------------------------------------------------------------
  // Coordinates are view-local. Return true when handled; unhandled key
  // events bubble up to the root (Tab focus traversal lives there).

  virtual bool on_mouse(const MouseEvent&) { return false; }
  virtual bool on_key(const KeyEvent&) { return false; }
  // Root fallback for keys the focused view did not handle (menu bar F10).
  virtual bool on_root_key(const KeyEvent&) { return false; }

  // Drag and drop. accepts_drop receives a view-local position and is called
  // on every move, so keep it cheap; None passes the question to the parent
  // and an answer the drag does not offer counts as None. Positions in the
  // drag callbacks are view-local. Enter, moves, then exactly one of leave
  // or drop.
  virtual DropKind accepts_drop(const DragInfo&) const {
    return DropKind::None;
  }
  virtual void on_drag_enter(const DragInfo&) {}
  virtual void on_drag_move(const DragInfo&) {}
  virtual void on_drag_leave() {}
  virtual void on_drop(const DropEvent&) {}

  // Pointer shape requested while this view is hovered or has the mouse
  // grab. SplitView returns a resize shape over its divider strip.
  virtual CursorShape cursor_shape() const { return CursorShape::Default; }

  // Focus -------------------------------------------------------------------

  virtual bool can_focus() const { return false; }
  // Whether a mouse press on this view moves focus to it (deepest
  // focusable ancestor is used otherwise). Buttons stay false, matching
  // Windows chrome behavior; they are reachable via Tab.
  virtual bool focusable_via_mouse() const { return can_focus(); }
  // False for chrome that must not disturb focus at all when pressed
  // (menu bars): the press leaves the current focus untouched instead
  // of clearing it. Only meaningful for non-focusable views.
  virtual bool steals_focus_on_press() const { return true; }
  virtual void on_focus() {}
  virtual void on_blur() {}

  // Coordinates -------------------------------------------------------------

  Point point_to_root(Point p) const;
  Point point_from_root(Point p) const;

  // Marks the view's bounds damaged; the root coalesces damage rects
  // and the next paint is clipped to them (see RootView::take_damage).
  virtual void invalidate();

  // Called on direct children of a RootView when the root is laid out,
  // so overlays can keep covering the client area across window resizes.
  virtual void on_root_resized(Size /*root_size*/) {}

  // Accessibility ---------------------------------------------------------
  // Chrome widgets override; the snapshot walk recurses through
  // unexposed views. Defaults: an unexposed plain container.
  uint64_t a11y_id() const { return a11y_id_; }
  virtual bool a11y_exposed() const { return false; }
  // False when this view forwards keyboard focus to a virtual a11y child
  // (TabStrip reports its selected tab focused instead of the group).
  virtual bool a11y_report_focused() const { return true; }
  virtual a11y::Role a11y_role() const { return a11y::Role::Group; }
  virtual std::string a11y_name() const { return {}; }
  virtual std::string a11y_description() const { return {}; }
  virtual std::string a11y_value() const { return {}; }
  virtual bool a11y_enabled() const { return true; }
  virtual a11y::Action a11y_actions() const { return a11y::Action::None; }
  virtual bool a11y_selected() const { return false; }
  virtual bool a11y_checkable() const { return false; }
  virtual bool a11y_checked() const { return false; }
  virtual bool a11y_mixed() const { return false; }
  virtual bool a11y_expandable() const { return false; }
  virtual bool a11y_expanded() const { return false; }
  virtual bool a11y_editable() const { return false; }
  virtual bool a11y_read_only() const { return false; }
  virtual bool a11y_password() const { return false; }
  virtual bool a11y_modal() const { return false; }
  virtual bool a11y_default_action() const { return false; }
  // Optional numeric range (Slider, ProgressBar).
  virtual bool a11y_range(double* /*min_value*/, double* /*max_value*/,
                          double* /*step*/, double* /*value*/) const {
    return false;
  }
  // Optional UTF-8 byte selection/caret range (TextField).
  virtual bool a11y_text_selection(size_t* /*start*/, size_t* /*end*/) const {
    return false;
  }
  // Optional collection metadata. Zero means unset; index_in_set is
  // meaningful when item_count > 0. ListView populates these on its rows.
  virtual size_t a11y_item_count() const { return a11y_item_count_; }
  virtual size_t a11y_index_in_set() const { return a11y_index_in_set_; }
  virtual uint64_t a11y_item_id() const { return a11y_item_id_; }
  // Dispatches an accessibility action. The default handles Focus.
  virtual bool a11y_perform(a11y::Action action, std::string_view value,
                            double number);
  // Optional semantic children not backed by child View objects (menus).
  // `origin` is this view's top-left in root-client coordinates.
  virtual void a11y_virtual_children(const RootView& /*root*/,
                                     Point /*origin*/,
                                     std::vector<a11y::Node>& /*out*/) const {}
  virtual bool a11y_perform_virtual(uint64_t /*id*/,
                                    a11y::Action /*action*/,
                                    std::string_view /*value*/,
                                    double /*number*/) {
    return false;
  }

  // IME (M7): text-input widgets override to return themselves so the
  // platform backend can drive composition updates on the focused widget.
  virtual IMETarget* as_ime_target() { return nullptr; }

 private:
  friend class ListView;
  View* parent_ = nullptr;
  std::vector<std::unique_ptr<View>> children_;
  Rect bounds_;
  uint64_t a11y_id_ = 0;
  bool visible_ = true;
  size_t a11y_item_count_ = 0;
  size_t a11y_index_in_set_ = 0;
  uint64_t a11y_item_id_ = 0;
};

}  // namespace kumiko
