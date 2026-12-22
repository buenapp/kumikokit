#include "kumikokit/ui/menubar.h"

#include <algorithm>

#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/measure.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/root_view.h"
#include "widget_style.h"

namespace kumiko {

namespace {

constexpr float kBarPadX = 8;      // bar leading padding
constexpr float kTitlePadX = 8;    // per-side title padding
constexpr float kPopupPadY = 4;    // popup top/bottom padding
constexpr float kPopupTextX = 10;  // label left padding (after check gutter)
constexpr float kCheckGutter = 14;
constexpr float kShortcutGap = 24;
constexpr float kArrowGutter = 16;  // submenu arrow column

}  // namespace

// --- MenuPopupView ---------------------------------------------------------

MenuPopupView::MenuPopupView(MenuLayer* layer,
                             const std::vector<MenuItem>& items)
    : layer_(layer), items_(items) {}

Size MenuPopupView::measure() {
  float width = 0;
  float height = 2 * kPopupPadY;
  row_y_.clear();
  for (const MenuItem& item : items_) {
    row_y_.push_back(height);
    if (item.separator) {
      height += kSeparatorHeight;
      continue;
    }
    float w = kCheckGutter + kPopupTextX +
              measure_ui_text(item.label, kFontSize);
    if (!item.shortcut.empty())
      w += kShortcutGap + measure_ui_text(item.shortcut, kFontSize);
    w += kArrowGutter;
    width = std::max(width, w);
    height += kRowHeight;
  }
  return {width, height};
}

int MenuPopupView::row_at(Point p) const {
  for (size_t i = 0; i < items_.size(); ++i) {
    const float h =
        items_[i].separator ? kSeparatorHeight : kRowHeight;
    if (p.y >= row_y_[i] && p.y < row_y_[i] + h &&
        p.x >= 0 && p.x < size().w)
      return static_cast<int>(i);
  }
  return -1;
}

Rect MenuPopupView::row_rect(int index) const {
  if (index < 0 || index >= static_cast<int>(items_.size())) return {};
  const float h =
      items_[index].separator ? kSeparatorHeight : kRowHeight;
  return {0, row_y_[index], size().w, h};
}

void MenuPopupView::on_paint(Canvas& canvas) {
  const ThemeColors& tc = Theme::colors();
  const Size s = size();
  const Rect outer{0.5f, 0.5f, s.w - 1, s.h - 1};
  canvas.fill_rounded_rect(outer, 4.0f, tc.control_border);
  canvas.fill_rounded_rect(outer.inset(1.0f), 3.0f, mix(tc.card, tc.bevel_light, 0.45f));
  const FontSpec font{kFontSize};
  for (size_t i = 0; i < items_.size(); ++i) {
    const MenuItem& item = items_[i];
    const Rect row = row_rect(static_cast<int>(i));
    if (item.separator) {
      const float cy = row.y + row.h / 2;
      canvas.stroke_line({kPopupTextX, cy - 0.5f},
                         {s.w - kPopupTextX, cy - 0.5f}, tc.bevel_shadow);
      canvas.stroke_line({kPopupTextX, cy + 0.5f},
                         {s.w - kPopupTextX, cy + 0.5f}, tc.bevel_light);
      continue;
    }
    const bool hot = static_cast<int>(i) == hot_ && item.enabled;
    if (hot) {
      canvas.fill_rounded_rect({2.0f, row.y + 1.0f, s.w - 4.0f, row.h - 2.0f},
                               2.5f, tc.accent_strong);
    }
    const Color fg = !item.enabled ? tc.text_disabled
                     : hot        ? tc.titlebar_text
                                  : tc.text;
    if (item.checked) {
      widget_style::draw_check(
          canvas, {9.0f, row.y + row.h * 0.5f},
          hot ? tc.titlebar_text : tc.accent_strong);
    }
    canvas.draw_text(item.label,
                     {kCheckGutter + kPopupTextX, row.y + row.h - 6}, font,
                     fg);
    if (!item.shortcut.empty()) {
      const float sw = measure_ui_text(item.shortcut, kFontSize);
      canvas.draw_text(item.shortcut,
                       {s.w - kArrowGutter - sw - 4, row.y + row.h - 6},
                       font, hot ? mix(tc.titlebar_text, tc.accent, 0.25f)
                                 : tc.text_dim);
    }
    if (!item.submenu.empty()) {
      const Point c{s.w - kArrowGutter + 8.0f, row.y + row.h * 0.5f};
      canvas.stroke_line({c.x - 2.0f, c.y - 3.5f}, {c.x + 2.0f, c.y}, fg,
                         1.4f);
      canvas.stroke_line({c.x + 2.0f, c.y}, {c.x - 2.0f, c.y + 3.5f}, fg,
                         1.4f);
    }
  }
}

bool MenuPopupView::on_mouse(const MouseEvent& e) {
  const int row = row_at(e.pos);
  if (e.kind == MouseKind::Move) {
    if (row != hot_) {
      hot_ = row;
      invalidate();
    }
    if (row >= 0 && items_[row].enabled) {
      if (!items_[row].submenu.empty()) {
        if (submenu_from_ != row) {
          submenu_from_ = row;
          const Rect root_row = {point_to_root({0, 0}).x + row_rect(row).x,
                                 point_to_root({0, 0}).y + row_rect(row).y,
                                 row_rect(row).w, row_rect(row).h};
          layer_->open_submenu(this, items_[row], root_row);
        }
      } else if (submenu_from_ != -1) {
        // Moved onto a leaf row: close the cascade below this popup.
        submenu_from_ = -1;
        layer_->close_after(this);
      }
    }
    return true;
  }
  if (e.kind == MouseKind::Down) {
    hot_ = row;
    invalidate();
    return true;
  }
  if (e.kind == MouseKind::Up) {
    if (row < 0 || !items_[row].enabled || items_[row].separator)
      return true;
    if (!items_[row].submenu.empty()) {
      // Click-to-open (covers touch/keyboard-less flows); hover handles
      // the rest.
      if (submenu_from_ != row) {
        submenu_from_ = row;
        const Rect r = row_rect(row);
        const Point o = point_to_root({0, 0});
        layer_->open_submenu(this, items_[row],
                             {o.x + r.x, o.y + r.y, r.w, r.h});
      }
      return true;
    }
    const int id = items_[row].id;
    MenuHandler handler = layer_->handler_;  // close() deletes the layer
    layer_->close();  // deletes this popup and the layer
    if (handler) handler(id);
    return true;
  }
  return true;
}

// --- MenuLayer -------------------------------------------------------------

MenuLayer::MenuLayer(MenuHandler handler) : handler_(std::move(handler)) {}

void MenuLayer::open(const std::vector<MenuItem>& items, Point anchor) {
  auto popup = std::make_unique<MenuPopupView>(this, items);
  const Size sz = popup->measure();
  const float x = std::clamp(anchor.x, 0.0f,
                             std::max(0.0f, size().w - sz.w));
  const float y = std::clamp(anchor.y, 0.0f,
                             std::max(0.0f, size().h - sz.h));
  popup->set_bounds({x, y, sz.w, sz.h});
  popups_.push_back(static_cast<MenuPopupView*>(add_child(std::move(popup))));
  grab_focus();
}

bool MenuLayer::hit_outside(Point p) const {
  for (const MenuPopupView* popup : popups_) {
    const Rect b = popup->bounds();
    if (b.contains(p)) return false;
  }
  return true;
}

View* MenuLayer::hit_content(Point p) {
  for (auto it = popups_.rbegin(); it != popups_.rend(); ++it) {
    const Rect b = (*it)->bounds();
    if (b.contains(p))
      return (*it)->hit_test({p.x - b.x, p.y - b.y});
  }
  return nullptr;
}

void MenuLayer::open_submenu(MenuPopupView* parent, const MenuItem& item,
                             Rect root_row) {
  close_after(parent);
  auto popup = std::make_unique<MenuPopupView>(this, item.submenu);
  const Size sz = popup->measure();
  float x = root_row.right() - 2;
  if (x + sz.w > size().w)  // flip to the parent's left when clipped
    x = std::max(0.0f, root_row.x - sz.w + 2);
  const float y = std::clamp(root_row.y - kPopupPadY, 0.0f,
                             std::max(0.0f, size().h - sz.h));
  popup->set_bounds({x, y, sz.w, sz.h});
  popups_.push_back(static_cast<MenuPopupView*>(add_child(std::move(popup))));
}

void MenuLayer::close_after(MenuPopupView* popup) {
  auto it = std::find(popups_.begin(), popups_.end(), popup);
  if (it == popups_.end()) return;
  for (auto jt = it + 1; jt != popups_.end(); ++jt) remove_child(*jt);
  popups_.erase(it + 1, popups_.end());
}

// --- MenuBarView -----------------------------------------------------------

MenuBarView::MenuBarView() = default;

MenuBarView::~MenuBarView() {
  if (!layer_) return;
  layer_->set_on_closed({});
  layer_->set_on_destroyed({});
  layer_->close();
}

void MenuBarView::set_menus(std::vector<Menu> menus, MenuHandler handler) {
  menus_ = std::move(menus);
  handler_ = std::move(handler);
  layout();
  invalidate();
}

int MenuBarView::title_at(Point p) const {
  if (p.y < 0 || p.y >= size().h) return -1;
  for (size_t i = 0; i < menus_.size(); ++i) {
    const float w = measure_ui_text(menus_[i].title, 13) + 2 * kTitlePadX;
    if (p.x >= title_x_[i] && p.x < title_x_[i] + w)
      return static_cast<int>(i);
  }
  return -1;
}

Rect MenuBarView::title_rect(int index) const {
  if (index < 0 || index >= static_cast<int>(menus_.size())) return {};
  const float w =
      measure_ui_text(menus_[index].title, 13) + 2 * kTitlePadX;
  return {title_x_[index], 0, w, size().h};
}

void MenuBarView::open_menu(int index) {
  if (layer_ || index < 0 || index >= static_cast<int>(menus_.size()))
    return;
  RootView* r = root();
  if (!r) return;
  auto layer = std::make_unique<MenuLayer>(handler_);
  layer_ = layer.get();
  open_ = index;
  layer_->set_on_closed([this] { on_layer_closed(); });
  layer_->set_on_destroyed([this] { layer_ = nullptr; });
  const Size rs = r->size();
  layer_->set_bounds({0, 0, rs.w, rs.h});
  r->add_child(std::move(layer));
  const Rect title = title_rect(index);
  const Point anchor = point_to_root({title.x, size().h});
  layer_->open(menus_[index].items, anchor);
  invalidate();
}

void MenuBarView::on_layer_closed() {
  layer_ = nullptr;
  open_ = -1;
  pressed_ = -1;
  invalidate();
}

void MenuBarView::layout() {
  title_x_.clear();
  float x = kBarPadX;
  for (const Menu& menu : menus_) {
    title_x_.push_back(x);
    x += measure_ui_text(menu.title, 13) + 2 * kTitlePadX;
  }
  titles_width_ = x;
  View::layout();
}

void MenuBarView::on_paint(Canvas& canvas) {
  const ThemeColors& tc = Theme::colors();
  const Size s = size();
  canvas.fill_rect({0, 0, s.w, s.h}, tc.chrome);
  canvas.stroke_line({0, s.h - 0.5f}, {s.w, s.h - 0.5f}, tc.edge);
  canvas.stroke_line({0, s.h - 1.5f}, {s.w, s.h - 1.5f},
                     with_alpha(tc.bevel_light, 140));
  const FontSpec font{13};
  for (size_t i = 0; i < menus_.size(); ++i) {
    const int idx = static_cast<int>(i);
    const Rect tr = title_rect(idx);
    if (idx == pressed_ || idx == open_) {
      canvas.fill_rounded_rect({tr.x, tr.y + 2.0f, tr.w, tr.h - 4.0f}, 3.0f,
                               tc.accent_soft);
      canvas.stroke_rounded_rect({tr.x + 0.5f, tr.y + 2.5f, tr.w - 1.0f,
                                  tr.h - 5.0f},
                                 3.0f, tc.selection_border, 1.0f);
    }
    canvas.draw_text(menus_[i].title,
                     {title_x_[i] + kTitlePadX, s.h - 7}, font, tc.text);
  }
}

bool MenuBarView::on_mouse(const MouseEvent& e) {
  if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
    const int idx = title_at(e.pos);
    if (idx >= 0) {
      pressed_ = idx;
      open_menu(idx);
      return true;
    }
  }
  if (e.kind == MouseKind::Up && pressed_ >= 0) return true;
  return false;
}

}  // namespace kumiko
