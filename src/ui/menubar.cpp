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

char32_t first_label_codepoint(const std::string& label) {
  if (label.empty()) return 0;
  const auto* p = reinterpret_cast<const unsigned char*>(label.data());
  const unsigned char b0 = p[0];
  if (b0 < 0x80) return b0;
  int len = (b0 & 0xE0) == 0xC0 ? 2
            : (b0 & 0xF0) == 0xE0 ? 3
            : (b0 & 0xF8) == 0xF0 ? 4
                                  : 0;
  if (len == 0 || label.size() < static_cast<size_t>(len)) return 0;
  char32_t cp = b0 & (len == 2 ? 0x1F : len == 3 ? 0x0F : 0x07);
  for (int i = 1; i < len; ++i)
    cp = (cp << 6) | (p[i] & 0x3F);
  return cp;
}

char32_t fold_letter(char32_t ch) {
  if (ch >= 'A' && ch <= 'Z') return ch + ('a' - 'A');
  return ch;
}

bool label_starts_with_letter(const std::string& label, char32_t ch) {
  const char32_t first = first_label_codepoint(label);
  return first != 0 && fold_letter(first) == fold_letter(ch);
}

}  // namespace

// --- MenuPopupView ---------------------------------------------------------

MenuPopupView::MenuPopupView(MenuLayer* layer,
                             const std::vector<MenuItem>& items,
                             std::string name)
    : layer_(layer), items_(items), name_(std::move(name)) {}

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

int MenuPopupView::focused_row() const {
  if (hot_ < 0 || hot_ >= static_cast<int>(items_.size())) return -1;
  const MenuItem& item = items_[hot_];
  if (item.separator || !item.enabled) return -1;
  return hot_;
}

void MenuPopupView::set_hot(int row) {
  if (hot_ == row) return;
  hot_ = row;
  invalidate();
  if (layer_) layer_->sync_a11y_focus();
}

void MenuPopupView::highlight_first() {
  int row = -1;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (!items_[i].separator && items_[i].enabled) {
      row = static_cast<int>(i);
      break;
    }
  }
  set_hot(row);
}

void MenuPopupView::highlight_last() {
  int row = -1;
  for (int i = static_cast<int>(items_.size()) - 1; i >= 0; --i) {
    if (!items_[i].separator && items_[i].enabled) {
      row = i;
      break;
    }
  }
  set_hot(row);
}

void MenuPopupView::move_highlight(int delta) {
  const int count = static_cast<int>(items_.size());
  if (count == 0 || delta == 0) return;
  int start = hot_;
  if (start < 0 || start >= count) start = delta > 0 ? -1 : count;
  for (int step = 0; step < count; ++step) {
    start = (start + delta + count) % count;
    if (!items_[start].separator && items_[start].enabled) {
      set_hot(start);
      return;
    }
  }
  set_hot(-1);
}

void MenuPopupView::type_letter(char32_t ch) {
  const int count = static_cast<int>(items_.size());
  if (count == 0 || ch < 0x20) return;
  int start = hot_;
  if (start < 0 || start >= count) start = -1;
  for (int step = 1; step <= count; ++step) {
    const int row = (start + step + count) % count;
    const MenuItem& item = items_[row];
    if (item.separator || !item.enabled ||
        !label_starts_with_letter(item.label, ch))
      continue;
    set_hot(row);
    return;
  }
}

void MenuPopupView::show_submenu(int row, bool highlight_first) {
  if (!layer_ || row < 0 || row >= static_cast<int>(items_.size())) return;
  const MenuItem& item = items_[row];
  if (!item.enabled || item.submenu.empty() || submenu_from_ == row) return;
  submenu_from_ = row;
  const Rect r = row_rect(row);
  const Point o = point_to_root({0, 0});
  layer_->open_submenu(this, item, {o.x + r.x, o.y + r.y, r.w, r.h},
                       highlight_first);
}

bool MenuPopupView::open_highlighted_submenu() {
  const int row = focused_row();
  if (row < 0 || items_[row].submenu.empty()) return false;
  show_submenu(row, true);
  return true;
}

void MenuPopupView::activate_highlighted() {
  const int row = focused_row();
  if (row < 0 || !layer_) return;
  const MenuItem& item = items_[row];
  if (!item.submenu.empty()) {
    show_submenu(row, true);
    return;
  }
  const int id = item.id;
  MenuHandler handler = layer_->handler_;
  layer_->close();  // deletes this popup and the layer
  if (handler) handler(id);
}

void MenuPopupView::a11y_virtual_children(
    const RootView&, Point origin, std::vector<a11y::Node>& out) const {
  for (size_t i = 0; i < items_.size(); ++i) {
    const MenuItem& item = items_[i];
    if (item.separator) continue;  // no role/action; omitted from a11y tree
    if (i >= row_y_.size()) continue;
    const Rect row = row_rect(static_cast<int>(i));
    a11y::Node node;
    node.id = a11y::make_virtual_id(a11y_id(), static_cast<uint32_t>(i));
    node.role = a11y::Role::MenuItem;
    node.name = item.label;
    node.description = item.shortcut;
    node.bounds = {origin.x + row.x, origin.y + row.y, row.w, row.h};
    node.enabled = item.enabled;
    node.focused =
        layer_ && layer_->focused_popup() == this &&
        static_cast<int>(i) == hot_ && item.enabled;
    node.checkable = item.checked;
    node.checked = item.checked;
    node.expandable = !item.submenu.empty();
    node.expanded =
        node.expandable && submenu_from_ == static_cast<int>(i);
    node.actions = a11y::Action::Press;
    if (item.checked) node.actions = node.actions | a11y::Action::Toggle;
    if (node.expandable) {
      node.actions =
          node.actions | a11y::Action::Expand | a11y::Action::Collapse;
    }
    out.push_back(std::move(node));
  }
}

bool MenuPopupView::a11y_perform_virtual(uint64_t id, a11y::Action action,
                                         std::string_view, double) {
  if (!a11y::is_virtual_id(id)) return false;
  for (size_t i = 0; i < items_.size(); ++i) {
    if (id != a11y::make_virtual_id(a11y_id(), static_cast<uint32_t>(i)))
      continue;
    const MenuItem& item = items_[i];
    if (item.separator || !item.enabled) return false;
    const bool activate =
        action == a11y::Action::Press ||
        (action == a11y::Action::Toggle && item.checked);
    if (activate) {
      if (!item.submenu.empty()) {
        show_submenu(static_cast<int>(i));
        return true;
      }
      if (!layer_) return false;
      const int item_id = item.id;
      MenuHandler handler = layer_->handler_;
      layer_->close();  // deletes this popup and the layer
      if (handler) handler(item_id);
      return true;
    }
    if (action == a11y::Action::Expand) {
      if (item.submenu.empty() || !layer_) return false;
      show_submenu(static_cast<int>(i));
      return true;
    }
    if (action == a11y::Action::Collapse) {
      if (item.submenu.empty() || submenu_from_ != static_cast<int>(i))
        return false;
      submenu_from_ = -1;
      if (layer_) layer_->close_after(this);
      invalidate();
      return true;
    }
    return false;
  }
  return false;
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
    if (row != hot_) set_hot(row);
    if (row >= 0 && items_[row].enabled) {
      if (!items_[row].submenu.empty()) {
        if (submenu_from_ != row) show_submenu(row);
      } else if (submenu_from_ != -1) {
        // Moved onto a leaf row: close the cascade below this popup.
        submenu_from_ = -1;
        layer_->close_after(this);
      }
    }
    return true;
  }
  if (e.kind == MouseKind::Down) {
    set_hot(row);
    return true;
  }
  if (e.kind == MouseKind::Up) {
    if (row < 0 || !items_[row].enabled || items_[row].separator)
      return true;
    if (!items_[row].submenu.empty()) {
      // Click-to-open (covers touch/keyboard-less flows); hover handles
      // the rest.
      if (submenu_from_ != row) show_submenu(row);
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

void MenuLayer::open(const std::vector<MenuItem>& items, Point anchor,
                     std::string name) {
  if (name.empty()) name = "Context menu";
  auto popup =
      std::make_unique<MenuPopupView>(this, items, std::move(name));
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
                             Rect root_row, bool highlight_first) {
  close_after(parent);
  auto popup =
      std::make_unique<MenuPopupView>(this, item.submenu, item.label);
  const Size sz = popup->measure();
  float x = root_row.right() - 2;
  if (x + sz.w > size().w)  // flip to the parent's left when clipped
    x = std::max(0.0f, root_row.x - sz.w + 2);
  const float y = std::clamp(root_row.y - kPopupPadY, 0.0f,
                             std::max(0.0f, size().h - sz.h));
  popup->set_bounds({x, y, sz.w, sz.h});
  popups_.push_back(static_cast<MenuPopupView*>(add_child(std::move(popup))));
  if (highlight_first) popups_.back()->highlight_first();
  sync_a11y_focus();
}

void MenuLayer::close_after(MenuPopupView* popup) {
  auto it = std::find(popups_.begin(), popups_.end(), popup);
  if (it == popups_.end()) return;
  for (auto jt = it + 1; jt != popups_.end(); ++jt) remove_child(*jt);
  popups_.erase(it + 1, popups_.end());
  sync_a11y_focus();
}

void MenuLayer::close_top_submenu() {
  if (popups_.size() <= 1) return;
  MenuPopupView* parent = popups_[popups_.size() - 2];
  parent->submenu_from_ = -1;
  parent->invalidate();
  close_after(parent);
}

MenuPopupView* MenuLayer::focused_popup() const {
  for (auto it = popups_.rbegin(); it != popups_.rend(); ++it) {
    if ((*it)->focused_row() >= 0) return *it;
  }
  return nullptr;
}

void MenuLayer::sync_a11y_focus() {
  uint64_t next = 0;
  if (MenuPopupView* popup = focused_popup()) {
    next = a11y::make_virtual_id(
        popup->a11y_id(), static_cast<uint32_t>(popup->focused_row()));
  }
  if (next == focused_a11y_node_) return;
  if (focused_a11y_node_)
    a11y::notify_node(focused_a11y_node_, a11y::Change::Focused);
  focused_a11y_node_ = next;
  if (next) a11y::notify_node(next, a11y::Change::Focused);
}

void MenuLayer::focus_first_enabled() {
  if (!popups_.empty()) popups_.back()->highlight_first();
}

void MenuLayer::switch_bar_menu(int delta) {
  if (!switch_bar_) return;
  auto switch_bar = switch_bar_;  // callback may delete this layer
  switch_bar(delta);
}

bool MenuLayer::on_key(const KeyEvent& e) {
  if (e.kind == KeyKind::Char) {
    if (!e.ctrl && !e.alt && !e.accel && !popups_.empty()) {
      if (e.ch == ' ') {
        if (popups_.size() > 1 && popups_.back()->focused_row() < 0)
          popups_.back()->highlight_first();
        else
          popups_.back()->activate_highlighted();
      } else if (e.ch >= 0x20) {
        popups_.back()->type_letter(e.ch);
      }
    }
    return true;
  }
  if (e.kind != KeyKind::Down) return true;
  if (e.vk == kKeyEscape) {
    if (popups_.size() > 1) {
      close_top_submenu();
      return true;
    }
    return OverlayLayer::on_key(e);
  }
  if (popups_.empty()) return true;
  MenuPopupView* active = popups_.back();
  const auto enter_unhighlighted_submenu = [this]() {
    if (popups_.size() <= 1) return false;
    MenuPopupView* top = popups_.back();
    if (top->focused_row() >= 0) return false;
    top->highlight_first();
    return true;
  };
  switch (e.vk) {
    case kKeyDown: active->move_highlight(1); return true;
    case kKeyUp: active->move_highlight(-1); return true;
    case kKeyHome: active->highlight_first(); return true;
    case kKeyEnd: active->highlight_last(); return true;
    case kKeyEnter:
      if (!enter_unhighlighted_submenu()) active->activate_highlighted();
      return true;
    case kKeySpace:
      return true;  // activated by the matching Char ' '
    case kKeyRight:
      if (active->open_highlighted_submenu()) return true;
      if (enter_unhighlighted_submenu()) return true;
      switch_bar_menu(1);
      return true;
    case kKeyLeft:
      if (popups_.size() > 1) {
        close_top_submenu();
        return true;
      }
      switch_bar_menu(-1);
      return true;
    default: return true;
  }
}

// --- MenuBarView -----------------------------------------------------------

MenuBarView::MenuBarView() = default;

MenuBarView::~MenuBarView() {
  *alive_ = false;
  if (!layer_) return;
  layer_->set_on_closed({});
  layer_->set_on_destroyed({});
  layer_->set_switch_bar({});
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
  open_menu_impl(index, false);
}

void MenuBarView::open_menu_impl(int index, bool highlight_first) {
  if (layer_ || index < 0 || index >= static_cast<int>(menus_.size()))
    return;
  RootView* r = root();
  if (!r) return;
  auto layer = std::make_unique<MenuLayer>(handler_);
  layer_ = layer.get();
  open_ = index;
  layer_->set_on_closed([this] { on_layer_closed(); });
  layer_->set_on_destroyed([this] { layer_ = nullptr; });
  layer_->set_switch_bar([this](int delta) { switch_open_menu(delta); });
  const Size rs = r->size();
  layer_->set_bounds({0, 0, rs.w, rs.h});
  r->add_child(std::move(layer));
  const Rect title = title_rect(index);
  const Point anchor = point_to_root({title.x, size().h});
  layer_->open(menus_[index].items, anchor, menus_[index].title);
  if (highlight_first) layer_->focus_first_enabled();
  invalidate();
}

void MenuBarView::switch_open_menu(int delta) {
  if (!layer_ || menus_.empty()) return;
  const int count = static_cast<int>(menus_.size());
  const int next = (open_ + delta + count) % count;
  if (next == open_) return;
  const std::shared_ptr<bool> alive = alive_;
  layer_->close();
  if (!*alive) return;
  open_menu_impl(next, true);
}

bool MenuBarView::on_root_key(const KeyEvent& e) {
  if (e.kind != KeyKind::Down || e.vk != kKeyF10 || e.ctrl || e.alt ||
      e.shift || e.accel)
    return false;
  if (layer_ || menus_.empty()) return false;
  open_menu_impl(0, true);
  return true;
}

void MenuBarView::a11y_virtual_children(
    const RootView&, Point origin, std::vector<a11y::Node>& out) const {
  for (size_t i = 0; i < menus_.size(); ++i) {
    if (i >= title_x_.size()) continue;
    const Rect title = title_rect(static_cast<int>(i));
    a11y::Node node;
    node.id = a11y::make_virtual_id(a11y_id(), static_cast<uint32_t>(i));
    node.role = a11y::Role::Menu;
    node.name = menus_[i].title;
    node.bounds = {origin.x + title.x, origin.y + title.y, title.w, title.h};
    node.expandable = true;
    node.expanded = layer_ && open_ == static_cast<int>(i);
    node.actions = a11y::Action::Press | a11y::Action::Expand |
                   a11y::Action::Collapse;
    out.push_back(std::move(node));
  }
}

bool MenuBarView::a11y_perform_virtual(uint64_t id, a11y::Action action,
                                       std::string_view, double) {
  if (!a11y::is_virtual_id(id)) return false;
  for (size_t i = 0; i < menus_.size(); ++i) {
    if (id != a11y::make_virtual_id(a11y_id(), static_cast<uint32_t>(i)))
      continue;
    const int index = static_cast<int>(i);
    if (action == a11y::Action::Press || action == a11y::Action::Expand) {
      if (layer_ && open_ == index) return true;
      const std::shared_ptr<bool> alive = alive_;
      if (layer_) layer_->close();
      if (!*alive) return true;  // focus restore deleted the bar or window
      open_menu(index);
      return true;
    }
    if (action == a11y::Action::Collapse) {
      if (!layer_ || open_ != index) return false;
      layer_->close();
      return true;
    }
    return false;
  }
  return false;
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
