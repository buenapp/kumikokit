#pragma once

#include <functional>
#include <memory>
#include <vector>

#include "kumikokit/menu.h"
#include "kumikokit/ui/overlay.h"
#include "kumikokit/ui/view.h"

namespace kumiko {

class MenuLayer;
class MenuPopupView;

// Owner-drawn menu bar (X11/Wayland window bars; also the headless
// reference implementation). Menu titles across the top; pressing one
// opens its dropdown in a MenuLayer overlay. On platforms with a native
// bar Widget uses that instead and this view never enters the tree.
class MenuBarView : public View {
 public:
  static constexpr float kHeight = 24;

  MenuBarView();
  ~MenuBarView() override;

  void set_menus(std::vector<Menu> menus, MenuHandler handler);
  const std::vector<Menu>& menus() const { return menus_; }

  // Title index under a view-local point, or -1.
  int title_at(Point p) const;
  Rect title_rect(int index) const;
  // Opens the dropdown for `index` (no-op out of range).
  void open_menu(int index);
  bool menu_open() const { return layer_ != nullptr; }

  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;
  bool on_root_key(const KeyEvent& e) override;
  // Chrome: pressing the bar must not blur the focused widget.
  bool steals_focus_on_press() const override { return false; }

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::MenuBar; }
  std::string a11y_name() const override { return "Menu bar"; }
  void a11y_virtual_children(const RootView& root, Point origin,
                             std::vector<a11y::Node>& out) const override;
  bool a11y_perform_virtual(uint64_t id, a11y::Action action,
                            std::string_view value, double number) override;

 private:
  void open_menu_impl(int index, bool highlight_first);
  void switch_open_menu(int delta);
  void on_layer_closed();

  std::vector<Menu> menus_;
  std::vector<float> title_x_;  // title left edges, computed in layout()
  MenuHandler handler_;
  MenuLayer* layer_ = nullptr;
  int pressed_ = -1;
  int open_ = -1;
  float titles_width_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// Full-window transparent overlay hosting an open menu popup cascade.
// Outside clicks close the menu and are re-delivered underneath
// (OverlayLayer); Escape closes via the grabbed focus.
class MenuLayer : public OverlayLayer {
 public:
  explicit MenuLayer(MenuHandler handler);

  // Opens the root popup at `anchor` (root coordinates).
  void open(const std::vector<MenuItem>& items, Point anchor,
            std::string name = {});
  // True when `p` (root coordinates) is outside every popup.
  bool hit_outside(Point p) const;
  bool empty() const { return popups_.empty(); }
  int popup_count() const { return static_cast<int>(popups_.size()); }
  // Cascade in open order (root popup first); for tests/inspection.
  const std::vector<MenuPopupView*>& popups() const { return popups_; }
  bool on_key(const KeyEvent& e) override;
  void focus_first_enabled();
  void set_switch_bar(std::function<void(int)> cb) {
    switch_bar_ = std::move(cb);
  }

 protected:
  View* hit_content(Point p) override;
  bool dismiss_on_outside_press() const override { return true; }

 private:
  friend class MenuPopupView;

  // Popup cascade management (submenus open to the right of their row).
  void open_submenu(MenuPopupView* parent, const MenuItem& item, Rect row,
                    bool highlight_first = false);
  void close_after(MenuPopupView* popup);
  void close_top_submenu();
  MenuPopupView* focused_popup() const;
  void sync_a11y_focus();
  void switch_bar_menu(int delta);

  MenuHandler handler_;
  std::vector<MenuPopupView*> popups_;
  std::function<void(int)> switch_bar_;
  uint64_t focused_a11y_node_ = 0;
};

// One dropdown column of menu items; owned by a MenuLayer.
class MenuPopupView : public View {
 public:
  static constexpr float kRowHeight = 22;
  static constexpr float kSeparatorHeight = 9;
  static constexpr float kFontSize = 13;

  MenuPopupView(MenuLayer* layer, const std::vector<MenuItem>& items,
                std::string name = {});

  // Preferred extent: widest label + shortcut + padding, summed rows.
  // Also computes the row offsets used by row_at/row_rect.
  Size measure();

  // Row index under a view-local point, or -1.
  int row_at(Point p) const;
  Rect row_rect(int index) const;
  const std::vector<MenuItem>& items() const { return items_; }

  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Menu; }
  std::string a11y_name() const override { return name_; }
  void a11y_virtual_children(const RootView& root, Point origin,
                             std::vector<a11y::Node>& out) const override;
  bool a11y_perform_virtual(uint64_t id, a11y::Action action,
                            std::string_view value, double number) override;

  void move_highlight(int delta);
  void highlight_first();
  void highlight_last();
  void type_letter(char32_t ch);
  void activate_highlighted();
  bool open_highlighted_submenu();

 private:
  friend class MenuLayer;
  int focused_row() const;
  void set_hot(int row);
  void show_submenu(int row, bool highlight_first = false);

  MenuLayer* layer_;
  std::vector<MenuItem> items_;
  std::string name_;
  std::vector<float> row_y_;  // row top offsets
  int hot_ = -1;              // hovered/armed row
  int submenu_from_ = -1;     // row that opened the child popup
};

}  // namespace kumiko
