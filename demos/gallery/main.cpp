// KumikoKit Widget Gallery: classic-modern theme specimen app.
//
// Classic-modern widget catalog: buttons, inputs, selection controls,
// lists/trees, tabs, menus/dialogs, shell toolbar/sidebar/status bar and
// every visual state.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/app.h"
#include "kumikokit/canvas.h"
#include "kumikokit/events.h"
#include "kumikokit/file_dialog.h"
#include "kumikokit/measure.h"
#include "kumikokit/path.h"
#include "kumikokit/theme.h"
#include "kumikokit/ui/button.h"
#include "kumikokit/ui/checkbox.h"
#include "kumikokit/ui/combobox.h"
#include "kumikokit/ui/groupbox.h"
#include "kumikokit/ui/label.h"
#include "kumikokit/ui/progressbar.h"
#include "kumikokit/ui/radio.h"
#include "kumikokit/ui/root_view.h"
#include "kumikokit/ui/scrollview.h"
#include "kumikokit/ui/slider.h"
#include "kumikokit/ui/switch.h"
#include "kumikokit/ui/tab_strip.h"
#include "kumikokit/ui/tabs.h"
#include "kumikokit/ui/toolbar_button.h"
#include "kumikokit/ui/textarea.h"
#include "kumikokit/ui/textfield.h"
#include "kumikokit/ui/textview.h"
#include "kumikokit/ui/tooltip.h"
#include "kumikokit/ui/tree_row.h"
#include "kumikokit/ui/view.h"
#include "kumikokit/ui/widget.h"

#include "../../src/ui/widget_style.h"

namespace {

using namespace kumiko;

const ThemeColors& palette() { return Theme::colors(); }

Label* add_label(View* parent, std::string text, float size, bool bold,
                 bool dim, bool wrap = false) {
  auto label = std::make_unique<Label>(std::move(text));
  label->set_font(FontSpec{size, bold, false});
  if (dim) label->set_color(palette().text_dim);
  label->set_wrap(wrap);
  Label* raw = parent->add_child(std::move(label));
  return raw;
}

// Small caption/label that can align its text to the right edge.
class RightLabel final : public View {
 public:
  explicit RightLabel(std::string text = {}, float size = 11.5f)
      : text_(std::move(text)), size_(size) {}
  void set_text(std::string text) {
    if (text_ == text) return;
    text_ = std::move(text);
    invalidate();
  }
  void on_paint(Canvas& c) override {
    const FontSpec font{size_};
    const float w = c.measure_text(text_, font);
    c.draw_text(text_, {std::max(0.0f, size().w - w),
                        size().h * 0.5f + size_ * 0.35f},
                font, palette().text_dim);
  }

 private:
  std::string text_;
  float size_ = 11.5f;
};

// Static state specimen for button hover/pressed/focused rows.
class StateButton final : public View {
 public:
  StateButton(std::string label, bool hovered, bool pressed, bool focused)
      : label_(std::move(label)),
        hovered_(hovered),
        pressed_(pressed),
        focused_(focused) {}
  void on_paint(Canvas& c) override {
    const Size s = size();
    const FontSpec font{12.0f};
    widget_style::paint_button(c, {0, 0, s.w, s.h}, true, hovered_, pressed_,
                               focused_, false);
    const float tw = c.measure_text(label_, font);
    c.draw_text(label_, {(s.w - tw) * 0.5f, s.h * 0.5f + 12.0f * 0.35f},
                font, palette().text);
  }

 private:
  std::string label_;
  bool hovered_;
  bool pressed_;
  bool focused_;
};

void stroke_arc(Canvas& c, Point center, float radius, float start_deg,
                float end_deg, Color color, float width) {
  constexpr float kDeg = 3.14159265359f / 180.0f;
  Point prev{center.x + radius * std::cos(start_deg * kDeg),
             center.y + radius * std::sin(start_deg * kDeg)};
  const int steps = 10;
  for (int i = 1; i <= steps; ++i) {
    const float a = (start_deg + (end_deg - start_deg) * i / steps) * kDeg;
    const Point next{center.x + radius * std::cos(a),
                     center.y + radius * std::sin(a)};
    c.stroke_line(prev, next, color, width);
    prev = next;
  }
}

enum class ToolIcon { New, Open, Save, Copy, Cut, Paste, Refresh, Grid };

void paint_tool_icon(Canvas& c, ToolIcon icon, Point center, Color color) {
  switch (icon) {
    case ToolIcon::New:
      c.stroke_line({center.x - 4, center.y}, {center.x + 4, center.y},
                    color, 1.5f);
      c.stroke_line({center.x, center.y - 4}, {center.x, center.y + 4},
                    color, 1.5f);
      break;
    case ToolIcon::Open:
      c.fill_rounded_rect({center.x - 6, center.y - 4, 7, 4}, 1.0f,
                          Color::rgb(0x92, 0xb5, 0xee));
      c.fill_rounded_rect({center.x - 6, center.y - 2, 12, 7}, 1.5f,
                          Color::rgb(0x6b, 0x99, 0xe4));
      c.stroke_line({center.x - 5, center.y - 2}, {center.x + 5, center.y - 2},
                    with_alpha(colors::kWhite, 150), 1.0f);
      break;
    case ToolIcon::Save:
      c.stroke_rounded_rect({center.x - 6, center.y - 6, 12, 12}, 1.5f, color,
                            1.4f);
      c.stroke_rect({center.x - 3.5f, center.y - 5.5f, 7, 4}, color, 1.2f);
      c.stroke_rect({center.x - 4, center.y + 1.0f, 8, 4.5f}, color, 1.2f);
      break;
    case ToolIcon::Copy:
      c.stroke_rounded_rect({center.x - 6, center.y - 5, 8, 9}, 1.3f, color,
                            1.3f);
      c.stroke_rounded_rect({center.x - 2, center.y - 2, 8, 9}, 1.3f, color,
                            1.3f);
      break;
    case ToolIcon::Cut:
      widget_style::stroke_circle(c, {center.x - 3.8f, center.y + 3.6f}, 2.0f,
                                  color, 1.3f);
      widget_style::stroke_circle(c, {center.x + 3.8f, center.y + 3.6f}, 2.0f,
                                  color, 1.3f);
      c.stroke_line({center.x - 2.0f, center.y - 5.5f},
                    {center.x + 3.2f, center.y + 1.8f}, color, 1.3f);
      c.stroke_line({center.x + 2.0f, center.y - 5.5f},
                    {center.x - 3.2f, center.y + 1.8f}, color, 1.3f);
      break;
    case ToolIcon::Paste:
      c.stroke_rounded_rect({center.x - 5, center.y - 4.5f, 10, 11}, 1.5f,
                            color, 1.3f);
      c.fill_rounded_rect({center.x - 2.5f, center.y - 6, 5, 3}, 1.0f, color);
      c.stroke_line({center.x - 2.5f, center.y + 0.5f},
                    {center.x + 2.5f, center.y + 0.5f}, color, 1.1f);
      c.stroke_line({center.x - 2.5f, center.y + 3.0f},
                    {center.x + 1.0f, center.y + 3.0f}, color, 1.1f);
      break;
    case ToolIcon::Refresh:
      stroke_arc(c, center, 4.5f, -60.0f, 220.0f, color, 1.4f);
      c.stroke_line({center.x + 1.5f, center.y - 5.0f},
                    {center.x + 5.0f, center.y - 3.2f}, color, 1.4f);
      c.stroke_line({center.x + 5.0f, center.y - 3.2f},
                    {center.x + 3.0f, center.y - 0.5f}, color, 1.4f);
      break;
    case ToolIcon::Grid:
      for (int r = 0; r < 2; ++r) {
        for (int col = 0; col < 2; ++col) {
          c.fill_rounded_rect(
              {center.x - 5.0f + col * 6.0f, center.y - 5.0f + r * 6.0f, 4.0f,
               4.0f},
              1.0f, color);
        }
      }
      break;
  }
}

// --- Shell chrome ----------------------------------------------------------

class ToolbarView final : public View {
 public:
  struct Tool {
    int id;
    const char* label;
    float width;
    bool toggle;
    ToolIcon icon;
  };

  ToolbarView() {
    tools_ = {{1, "New", 62, false, ToolIcon::New},
              {2, "Open", 62, false, ToolIcon::Open},
              {5, "Save As", 78, false, ToolIcon::Save},
              {3, "Refresh", 76, false, ToolIcon::Refresh},
              {4, "Grid", 62, true, ToolIcon::Grid}};
  }

  void set_native_top_border(bool native) {
    native_top_border_ = native;
    invalidate();
  }

  void set_on_action(std::function<void(int)> cb) { on_action_ = std::move(cb); }
  void set_on_tooltip(std::function<void(const std::string&, Point)> show,
                      std::function<void()> hide) {
    on_show_tooltip_ = std::move(show);
    on_hide_tooltip_ = std::move(hide);
  }
  bool grid_active() const { return grid_active_; }

  void set_theme_label(std::string label) {
    theme_label_ = std::move(label);
    invalidate();
  }

  bool steals_focus_on_press() const override { return false; }

  void layout() override {
    rects_.clear();
    const float y = std::floor((size().h - 25.0f) * 0.5f);
    float x = 8.0f;
    for (const Tool& tool : tools_) {
      rects_.push_back({x, y, tool.width, 25.0f});
      x += tool.width + 4.0f;
      if (tool.id == 3) {
        sep_x_ = x + 3.0f;
        x += 8.0f;
      }
    }
    View::layout();
  }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    c.fill_rect({0, 0, s.w, s.h}, t.chrome);
    if (native_top_border_) c.fill_rect({0, 0, s.w, 1}, t.card_border);
    c.stroke_line({0, 1.5f}, {s.w, 1.5f}, with_alpha(t.bevel_light, 160));
    c.stroke_line({0, s.h - 0.5f}, {s.w, s.h - 0.5f}, t.card_border);
    c.stroke_line({0, s.h - 2.5f}, {s.w, s.h - 2.5f},
                  with_alpha(t.bevel_shadow, 90));
    for (size_t i = 0; i < tools_.size(); ++i) {
      const Tool& tool = tools_[i];
      const Rect r = rects_[i];
      const bool active = tool.toggle && grid_active_;
      widget_style::paint_button(c, r, true, hovered_ == static_cast<int>(i),
                                 pressed_ == static_cast<int>(i), false, false,
                                 active);
      paint_tool_icon(c, tool.icon, {r.x + 16.0f, r.y + r.h * 0.5f}, t.text);
      c.draw_text(tool.label, {r.x + 27.0f, r.y + r.h * 0.5f + 4.2f},
                  FontSpec{12.0f}, t.text);
    }
    const float sep = sep_x_;
    if (sep > 0) {
      c.stroke_line({sep, 6.0f}, {sep, s.h - 6.0f}, t.card_border);
      c.stroke_line({sep + 1.0f, 6.0f}, {sep + 1.0f, s.h - 6.0f},
                    with_alpha(t.bevel_light, 190));
    }
    // Right-side connection/status badge.
    const std::string right =
        "Gallery demo  |  " + theme_label_ + "  |  100%";
    const FontSpec font{11.5f};
    const float tw = c.measure_text(right, font);
    const float rx = s.w - tw - 12.0f;
    widget_style::fill_circle(c, {rx - 12.0f, s.h * 0.5f}, 4.0f,
                              Color::rgb(0x38, 0x98, 0x5e));
    c.draw_text(right, {rx, s.h * 0.5f + 4.0f}, font, t.text_dim);
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move) {
      const int hit = hit_index(e.pos);
      if (hit != hovered_) {
        hovered_ = hit;
        invalidate();
        if (hit >= 0) {
          const Rect& r = rects_[hit];
          const Point anchor =
              point_to_root({r.x + r.w * 0.5f, r.y + r.h + 4.0f});
          if (on_show_tooltip_) on_show_tooltip_(tooltip_for(tools_[hit].id), anchor);
        } else if (on_hide_tooltip_) {
          on_hide_tooltip_();
        }
      }
      return true;
    }
    if (e.kind == MouseKind::Leave) {
      if (hovered_ >= 0) {
        hovered_ = -1;
        invalidate();
        if (on_hide_tooltip_) on_hide_tooltip_();
      }
      return true;
    }
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      pressed_ = hit_index(e.pos);
      if (pressed_ >= 0) {
        invalidate();
        if (on_hide_tooltip_) on_hide_tooltip_();
      }
      return true;
    }
    if (e.kind == MouseKind::Up) {
      const int was = pressed_;
      pressed_ = -1;
      if (was >= 0 && hit_index(e.pos) == was) {
        if (tools_[was].toggle) grid_active_ = !grid_active_;
        if (on_action_) on_action_(tools_[was].id);
      }
      invalidate();
      return true;
    }
    return false;
  }

 private:
  int hit_index(Point p) const {
    for (size_t i = 0; i < rects_.size(); ++i) {
      if (rects_[i].contains(p)) return static_cast<int>(i);
    }
    return -1;
  }

  static const char* tooltip_for(int id) {
    switch (id) {
      case 1: return "New specimen (Ctrl+N)";
      case 2: return "Open specimen (Ctrl+O)";
      case 3: return "Refresh preview (F5)";
      case 4: return "Toggle grid view";
      case 5: return "Save As (native dialog)";
      default: return "";
    }
  }

  std::vector<Tool> tools_;
  std::vector<Rect> rects_;
  float sep_x_ = 0;
  int hovered_ = -1;
  int pressed_ = -1;
  bool grid_active_ = true;
  bool native_top_border_ = false;
  std::string theme_label_ = "Classic-Modern";
  std::function<void(int)> on_action_;
  std::function<void(const std::string&, Point)> on_show_tooltip_;
  std::function<void()> on_hide_tooltip_;
};

class IconButtonView final : public View {
 public:
  IconButtonView(ToolIcon icon, std::string name)
      : icon_(icon), name_(std::move(name)) {}

  std::function<void()> on_click;
  std::function<void()> on_hover_enter;
  std::function<void()> on_hover_leave;

  bool steals_focus_on_press() const override { return false; }
  void on_paint(Canvas& c) override {
    const Size s = size();
    widget_style::paint_button(c, {0, 0, s.w, s.h}, true, hovered_, pressed_,
                               false, false);
    paint_tool_icon(c, icon_, {s.w * 0.5f, s.h * 0.5f}, palette().text);
  }
  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move) {
      if (!hovered_) {
        hovered_ = true;
        invalidate();
        if (on_hover_enter) on_hover_enter();
      }
      return true;
    }
    if (e.kind == MouseKind::Leave) {
      pressed_ = false;
      if (hovered_) {
        hovered_ = false;
        invalidate();
      }
      if (on_hover_leave) on_hover_leave();
      return true;
    }
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      pressed_ = true;
      invalidate();
      return true;
    }
    if (e.kind == MouseKind::Up) {
      const bool was = pressed_;
      pressed_ = false;
      invalidate();
      if (was && Rect{0, 0, size().w, size().h}.contains(e.pos) && on_click)
        on_click();
      return true;
    }
    return false;
  }
  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::Button; }
  std::string a11y_name() const override { return name_; }

 private:
  ToolIcon icon_;
  std::string name_;
  bool hovered_ = false;
  bool pressed_ = false;
};

class StatusBarView final : public View {
 public:
  StatusBarView() = default;
  void set_text(std::string text) {
    if (text_ == text) return;
    text_ = std::move(text);
    invalidate();
  }
  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    c.fill_rect({0, 0, s.w, s.h}, t.chrome);
    c.stroke_line({0, 0.5f}, {s.w, 0.5f}, t.card_border);
    c.stroke_line({0, 1.5f}, {s.w, 1.5f}, with_alpha(t.bevel_light, 190));
    const float right_w = 116.0f;
    const float mid_w = 132.0f;
    const float x_mid = s.w - right_w - mid_w;
    const float x_right = s.w - right_w;
    c.stroke_line({x_mid, 1.0f}, {x_mid, s.h - 1.0f}, t.card_border);
    c.stroke_line({x_mid + 1.0f, 1.0f}, {x_mid + 1.0f, s.h - 1.0f},
                  with_alpha(t.bevel_light, 180));
    c.stroke_line({x_right, 1.0f}, {x_right, s.h - 1.0f}, t.card_border);
    c.stroke_line({x_right + 1.0f, 1.0f}, {x_right + 1.0f, s.h - 1.0f},
                  with_alpha(t.bevel_light, 180));
    const FontSpec font{10.8f};
    const float baseline = s.h * 0.5f + 3.9f;
    c.save();
    c.push_clip({6.0f, 1.0f, std::max(0.0f, x_mid - 10.0f), s.h - 2.0f});
    c.draw_text(text_, {9.0f, baseline}, font, t.text_dim);
    c.pop_clip();
    c.restore();
    c.draw_text("Interactive demo", {x_mid + 9.0f, baseline}, font,
                t.text_dim);
    c.draw_text("100% \xC2\xB7 DPI aware", {x_right + 9.0f, baseline}, font,
                t.text_dim);
  }

 private:
  std::string text_ = "Ready  |  28 widgets catalogued  |  Theme: Classic-Modern";
};

// --- Sidebar navigation tree ----------------------------------------------

struct TreeItem {
  std::string label;
  bool folder = false;
  bool expanded = false;
  bool selected = false;
  int count = -1;
  std::vector<TreeItem> children;
};

struct FlatRow {
  TreeItem* node = nullptr;
  int depth = 0;
  bool has_next = false;
  uint32_t connector_mask = 0;
};

void flatten_tree(std::vector<TreeItem>& nodes, int depth,
                  uint32_t ancestor_next, std::vector<FlatRow>& out) {
  for (size_t i = 0; i < nodes.size(); ++i) {
    TreeItem& node = nodes[i];
    const bool has_next = i + 1 < nodes.size();
    uint32_t mask = 0;
    if (depth > 0) {
      const int parent_col = depth - 1;
      if (parent_col < 32) mask |= (1u << parent_col);
      for (int col = 0; col + 1 < depth && col < 32; ++col) {
        if (col + 1 < 32 && ((ancestor_next >> (col + 1)) & 1u) != 0)
          mask |= (1u << col);
      }
    }
    out.push_back({&node, depth, has_next, mask});
    if (node.folder && node.expanded) {
      uint32_t next_anc = ancestor_next;
      if (has_next && depth < 32) next_anc |= (1u << depth);
      flatten_tree(node.children, depth + 1, next_anc, out);
    }
  }
}

void clear_selected(std::vector<TreeItem>& nodes) {
  for (TreeItem& node : nodes) {
    node.selected = false;
    clear_selected(node.children);
  }
}

class NavTreeView final : public View {
 public:
  static constexpr float kRowH = 25.0f;
  static constexpr float kTopPad = 4.0f;

  NavTreeView() {
    nodes_ = {
        {"Controls", true, true, false, -1,
         {{"Buttons & States", false, false, true},
          {"Text & Inputs"},
          {"Selection Controls"}}},
        {"Data Views", true, true, false, -1,
         {{"Lists & Tables"}, {"Tree View"}, {"Tabs & Layout"}}},
        {"Overlays", true, false, false, 4,
         {{"Menus"}, {"Dialogs"}, {"Tooltips"}, {"Notifications"}}},
        {"Feedback", true, false, false, 4,
         {{"Status bar"}, {"Progress"}, {"Info strip"}, {"Drag & Drop"}}},
    };
  }

  void set_on_category(std::function<void(const std::string&)> cb) {
    on_category_ = std::move(cb);
  }

  bool steals_focus_on_press() const override { return false; }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    widget_style::paint_sunken_field(c, {0, 0, s.w, s.h}, false, true);
    std::vector<FlatRow> rows;
    flatten_tree(nodes_, 0, 0, rows);
    for (size_t i = 0; i < rows.size(); ++i) {
      const FlatRow& fr = rows[i];
      TreeItem* node = fr.node;
      const float y = kTopPad + static_cast<float>(i) * kRowH;
      if (y + kRowH > s.h) break;
      const Rect row{1.0f, y, s.w - 2.0f, kRowH};
      const bool selected = !node->folder && node->selected;
      const bool hovered = hovered_row_ == static_cast<int>(i);
      tree::paint_row_background(c, row, selected, hovered);
      TreeRowInfo info;
      info.depth = fr.depth;
      info.is_folder = node->folder;
      info.expanded = node->expanded;
      info.has_next_sibling = fr.has_next;
      info.connector_mask = fr.connector_mask;
      tree::paint_connectors(c, row, info);
      if (node->folder)
        tree::paint_expander(c, row, info, hovered);
      const float xc = tree::column_center_x(fr.depth);
      float label_x;
      if (node->folder) {
        tree::paint_folder_icon(
            c, {tree::icon_left(fr.depth), y + (kRowH - 16.0f) * 0.5f},
            selected, false);
        label_x = xc + 33.0f;
      } else {
        label_x = xc + 17.0f;
      }
      const FontSpec font{12.5f, node->folder, false};
      const float baseline = y + kRowH * 0.5f + 4.3f;
      const Color fg = selected ? Color::rgb(0x14, 0x37, 0x63) : t.text;
      const float right = node->folder && node->count >= 0 ? s.w - 28.0f
                                                           : s.w - 6.0f;
      c.save();
      c.push_clip({label_x, y, std::max(0.0f, right - label_x), kRowH});
      c.draw_text(node->label, {label_x, baseline}, font, fg);
      c.pop_clip();
      c.restore();
      if (node->folder && node->count >= 0) {
        const std::string count = std::to_string(node->count);
        const float cw = c.measure_text(count, FontSpec{10.5f, true, false});
        c.draw_text(count, {s.w - 10.0f - cw, y + kRowH * 0.5f + 3.8f},
                    FontSpec{10.5f, true, false}, t.text_dim);
      }
    }
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move) {
      const int row = row_at(e.pos);
      if (row != hovered_row_) {
        hovered_row_ = row;
        invalidate();
      }
      return true;
    }
    if (e.kind == MouseKind::Leave) {
      if (hovered_row_ >= 0) {
        hovered_row_ = -1;
        invalidate();
      }
      return true;
    }
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      const int index = row_at(e.pos);
      if (index < 0) return false;
      std::vector<FlatRow> rows;
      flatten_tree(nodes_, 0, 0, rows);
      if (index >= static_cast<int>(rows.size())) return false;
      TreeItem* node = rows[index].node;
      if (node->folder) {
        node->expanded = !node->expanded;
        invalidate();
      } else {
        clear_selected(nodes_);
        node->selected = true;
        invalidate();
        if (on_category_) on_category_(node->label);
      }
      return true;
    }
    return false;
  }

 private:
  int row_at(Point p) {
    if (p.y < kTopPad) return -1;
    const int row = static_cast<int>((p.y - kTopPad) / kRowH);
    std::vector<FlatRow> rows;
    flatten_tree(nodes_, 0, 0, rows);
    return row >= 0 && row < static_cast<int>(rows.size()) ? row : -1;
  }

  std::vector<TreeItem> nodes_;
  int hovered_row_ = -1;
  std::function<void(const std::string&)> on_category_;
};

class SidebarView final : public View {
 public:
  SidebarView() {
    search_ = add_child(std::make_unique<TextField>());
    search_->set_placeholder("Filter widgets...");
    nav_ = add_child(std::make_unique<NavTreeView>());
  }

  TextField* search() const { return search_; }
  NavTreeView* nav() const { return nav_; }

  void layout() override {
    const Size s = size();
    search_->set_bounds({8.0f, 37.0f, std::max(0.0f, s.w - 16.0f), 27.0f});
    const float top = 73.0f;
    const float bottom = s.h - 31.0f;
    nav_->set_bounds(
        {8.0f, top, std::max(0.0f, s.w - 16.0f), std::max(0.0f, bottom - top)});
    View::layout();
  }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    c.fill_rect({0, 0, s.w, s.h}, t.chrome);
    c.stroke_line({s.w - 0.5f, 0}, {s.w - 0.5f, s.h}, t.card_border);
    c.stroke_line({s.w - 1.5f, 0}, {s.w - 1.5f, s.h},
                  with_alpha(t.bevel_light, 160));
    c.fill_rect({0, 0, s.w, 30.0f}, mix(t.chrome, t.card, 0.25f));
    c.stroke_line({0, 29.5f}, {s.w, 29.5f}, t.card_border);
    c.stroke_line({0, 30.5f}, {s.w, 30.5f}, with_alpha(t.bevel_light, 170));
    c.draw_text("COMPONENT LIBRARY", {10.0f, 19.0f},
                FontSpec{11.0f, true, false}, t.text_dim);
    const float foot_y = s.h - 30.0f;
    c.fill_rect({0, foot_y, s.w, 30.0f}, mix(t.chrome, t.card, 0.3f));
    c.stroke_line({0, foot_y + 0.5f}, {s.w, foot_y + 0.5f}, t.card_border);
    c.stroke_line({0, foot_y + 1.5f}, {s.w, foot_y + 1.5f},
                  with_alpha(t.bevel_light, 170));
    c.draw_text("28 widgets", {10.0f, s.h - 11.0f}, FontSpec{10.8f}, t.text_dim);
    const std::string badge = "v0.3 style";
    const float bw = c.measure_text(badge, FontSpec{10.5f, true, false});
    const Rect pill{s.w - 12.0f - bw - 12.0f, s.h - 22.0f, bw + 12.0f, 15.0f};
    c.fill_rounded_rect(pill, 4.0f, t.selection_border);
    c.fill_rounded_rect(pill.inset(1.0f), 3.0f, t.accent_soft);
    c.draw_text(badge, {pill.x + 6.0f, pill.y + 11.0f},
                FontSpec{10.5f, true, false}, t.accent_strong);
  }

 private:
  TextField* search_ = nullptr;
  NavTreeView* nav_ = nullptr;
};

// --- Lists & trees specimens ----------------------------------------------

class TreeSampleView final : public View {
 public:
  TreeSampleView() {
    nodes_ = {
        {"a4f1c9d2e8b7460f9c3a5d7e1b2c4f60", true, true, false, 74,
         {{"imagePath-7c1d8e5a-core-actions", true, true, false, 9,
           {{"logout.svg", false, false, false, -1, {}},
            {"profile.svg", false, false, true, -1, {}},
            {"settings-dark.svg", false, false, false, -1, {}}}},
          {"imagePath-7c1d8e5a-core-clients", true, false, false, 40, {}},
          {"imagePath-7c1d8e5a-core-places", true, false, false, 6, {}}}},
        {"config", true, false, false, 3, {}},
    };
  }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    widget_style::paint_sunken_field(c, {0, 0, s.w, s.h}, false, true);
    std::vector<FlatRow> rows;
    flatten_tree(nodes_, 0, 0, rows);
    const float rowH = tree::row_height();
    for (size_t i = 0; i < rows.size(); ++i) {
      const FlatRow& fr = rows[i];
      TreeItem* node = fr.node;
      const float y = 2.0f + static_cast<float>(i) * rowH;
      if (y + rowH > s.h) break;
      const Rect row{0.0f, y, s.w, rowH};
      const bool selected = !node->folder && node->selected;
      const bool hovered = hovered_row_ == static_cast<int>(i);
      tree::paint_row_background(c, row, selected, hovered);
      TreeRowInfo info;
      info.depth = fr.depth;
      info.is_folder = node->folder;
      info.expanded = node->expanded;
      info.has_next_sibling = fr.has_next;
      info.connector_mask = fr.connector_mask;
      tree::paint_connectors(c, row, info);
      if (node->folder) tree::paint_expander(c, row, info, hovered);
      const Point icon_point{tree::icon_left(fr.depth),
                             y + (rowH - 16.0f) * 0.5f};
      if (node->folder)
        tree::paint_folder_icon(c, icon_point, selected, false,
                                node->expanded);
      else
        tree::paint_key_icon(c, icon_point, selected);
      const float label_x = tree::label_left(fr.depth);
      const float right =
          node->folder && node->count >= 0 ? s.w - 42.0f : s.w - 8.0f;
      tree::paint_label(c, row, label_x, right, node->label, selected,
                        node->folder);
      if (node->folder && node->count >= 0) {
        const std::string count = std::to_string(node->count);
        const FontSpec cf{10.5f, true, false};
        const float cw = c.measure_text(count, cf);
        const float pw = std::max(22.0f, cw + 12.0f);
        const Rect pill{s.w - 8.0f - pw, y + (rowH - 17.0f) * 0.5f, pw, 17.0f};
        c.fill_rounded_rect(pill, 3.0f,
                            selected ? t.selection_border : t.bevel_shadow);
        c.fill_rounded_rect_gradient(
            pill.inset(1.0f), 2.0f,
            selected ? mix(t.selection_face_top, t.bevel_light, 0.4f)
                     : mix(t.button, t.bevel_light, 0.4f),
            selected ? t.selection_face_bottom : t.button);
        c.draw_text(count, {pill.x + (pill.w - cw) * 0.5f,
                            pill.y + pill.h * 0.5f + 3.7f},
                    cf, selected ? Color::rgb(0x2a, 0x56, 0x8e) : t.text_dim);
      }
    }
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move) {
      const int row = row_at(e.pos);
      if (row != hovered_row_) {
        hovered_row_ = row;
        invalidate();
      }
      return true;
    }
    if (e.kind == MouseKind::Leave) {
      if (hovered_row_ >= 0) {
        hovered_row_ = -1;
        invalidate();
      }
      return true;
    }
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      const int index = row_at(e.pos);
      if (index < 0) return false;
      std::vector<FlatRow> rows;
      flatten_tree(nodes_, 0, 0, rows);
      if (index >= static_cast<int>(rows.size())) return false;
      TreeItem* node = rows[index].node;
      if (node->folder) {
        node->expanded = !node->expanded;
        invalidate();
      } else {
        clear_selected(nodes_);
        node->selected = true;
        invalidate();
      }
      return true;
    }
    return false;
  }

 private:
  int row_at(Point p) {
    if (p.y < 2.0f) return -1;
    const int row = static_cast<int>((p.y - 2.0f) / tree::row_height());
    std::vector<FlatRow> rows;
    flatten_tree(nodes_, 0, 0, rows);
    return row >= 0 && row < static_cast<int>(rows.size()) ? row : -1;
  }

  std::vector<TreeItem> nodes_;
  int hovered_row_ = -1;
};

class TableSampleView final : public View {
 public:
  TableSampleView() = default;
  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    const Rect outer{0.0f, 0.0f, s.w, s.h};
    c.fill_rounded_rect(outer, 4.0f, t.field_border);
    c.fill_rounded_rect(outer.inset(1.0f), 3.0f, t.field_bg);
    const float header_h = 24.0f;
    const float row_h = 23.0f;
    const Rect header{1.0f, 1.0f, s.w - 2.0f, header_h};
    c.fill_rounded_rect_gradient(header, 3.0f, mix(t.button, t.bevel_light, 0.45f),
                                 mix(t.button, t.card, 0.25f));
    c.stroke_line({1.0f, header.bottom() + 0.5f}, {s.w - 1.0f, header.bottom() + 0.5f},
                  t.bevel_shadow);
    const char* headers[] = {"Key", "Type", "TTL"};
    const float cols[] = {8.0f, s.w * 0.48f, s.w * 0.69f};
    for (int col = 0; col < 3; ++col) {
      c.draw_text(headers[col], {cols[col], 17.0f},
                  FontSpec{11.5f, true, false}, Color::rgb(0x34, 0x42, 0x55));
      if (col > 0) {
        c.stroke_line({cols[col] - 7.0f, 2.0f}, {cols[col] - 7.0f, header.bottom()},
                      t.card_border);
        c.stroke_line({cols[col] - 6.0f, 2.0f}, {cols[col] - 6.0f, header.bottom()},
                      with_alpha(t.bevel_light, 190));
      }
    }
    struct Row {
      const char* key;
      const char* type;
      const char* ttl;
    };
    const Row rows[] = {{"config/app/theme", "string", "no expiry"},
                        {"user:1001:profile", "string", "no expiry"},
                        {"session:abc123", "hash", "3600 s"}};
    for (int r = 0; r < 3; ++r) {
      const float y = 1.0f + header_h + r * row_h;
      const bool selected = r == selected_row_;
      if (selected) {
        c.fill_rounded_rect({1.0f, y + 1.0f, s.w - 2.0f, row_h - 2.0f}, 2.5f,
                            t.selection_border);
        c.fill_rounded_rect_gradient(
            {2.0f, y + 2.0f, s.w - 4.0f, row_h - 4.0f}, 2.0f,
            t.selection_face_top, t.selection_face_bottom);
      } else if (r < 2) {
        c.stroke_line({2.0f, y + row_h - 0.5f}, {s.w - 2.0f, y + row_h - 0.5f},
                      mix(t.card_border, t.field_bg, 0.55f));
      }
      const Color fg = selected ? Color::rgb(0x14, 0x37, 0x63) : t.text;
      const Color dim = selected ? fg : t.text_dim;
      const float baseline = y + row_h * 0.5f + 4.0f;
      const FontSpec font{12.0f, selected, false};
      c.draw_text(rows[r].key, {cols[0], baseline}, font, fg);
      c.draw_text(rows[r].type, {cols[1], baseline}, font, dim);
      c.draw_text(rows[r].ttl, {cols[2], baseline}, font, dim);
    }
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      const float y = e.pos.y - 25.0f;
      if (y < 0) return true;
      const int row = static_cast<int>(y / 23.0f);
      if (row >= 0 && row < 3 && row != selected_row_) {
        selected_row_ = row;
        invalidate();
      }
      return true;
    }
    return false;
  }

 private:
  int selected_row_ = 1;
};

class TextFrameView final : public View {
 public:
  TextFrameView() {
    text_ = add_child(std::make_unique<TextView>());
    text_->set_plain_text(
        "> TYPE 07d3ae9a/profile.svg\n"
        "string\n"
        "> GET 07d3ae9a/profile.svg\n"
        "<svg xmlns=\"http://www.w3.org/2000/svg\">\n"
        "  <circle cx=\"12\" cy=\"8\" r=\"4\" />\n"
        "  <path d=\"M4 21c0-4 4-6 8-6s8 2 8 6\" />\n"
        "</svg>\n"
        "> TTL 07d3ae9a/profile.svg\n"
        "(integer) -1\n"
        "> SCAN 0 MATCH 07d3ae9a/* COUNT 100\n"
        "1) \"07d3ae9a/profile.svg\"\n"
        "2) \"07d3ae9a/settings-dark.svg\"\n"
        "> ");
    text_->set_base_style(FontSpec{11.5f, false, true}, palette().text);
    text_->set_selectable(true);
  }

  void layout() override {
    const Size s = size();
    const float text_w = std::max(1.0f, s.w - 8.0f - 25.0f);
    const float view_h = std::max(1.0f, s.h - 12.0f);
    const float content_h =
        std::max(view_h, text_->preferred_height_for_width(text_w));
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, content_h - view_h));
    text_->set_bounds({8.0f, 6.0f - scroll_, text_w, content_h});
    View::layout();
  }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    widget_style::paint_sunken_field(c, {0, 0, s.w, s.h}, false, true);
    const float x = s.w - 17.0f;
    const Rect track{x, 1.0f, 16.0f, s.h - 2.0f};
    c.fill_rect(track, mix(t.chrome, t.panel, 0.4f));
    c.stroke_line({x + 0.5f, 1.0f}, {x + 0.5f, s.h - 1.0f}, t.bevel_shadow);
    auto arrow_btn = [&](float y, bool down) {
      const Rect b{x + 1.0f, y, 14.0f, 15.0f};
      c.fill_rounded_rect(b, 2.0f, t.control_border);
      c.fill_rounded_rect_gradient(b.inset(1.0f), 1.5f,
                                   mix(t.button, t.bevel_light, 0.55f),
                                   t.button);
      const Point center{b.x + b.w * 0.5f, b.y + b.h * 0.5f};
      for (int i = 0; i < 6; ++i) {
        const float v = static_cast<float>(i) / 5.0f;
        const float half = 3.4f * (down ? (1.0f - v) : v);
        const float yy = center.y - 3.0f + v * 5.5f;
        c.fill_rect({center.x - half, yy, half * 2.0f, 1.05f}, t.text);
      }
    };
    arrow_btn(2.0f, false);
    arrow_btn(s.h - 17.0f, true);
    const Rect thumb = thumb_rect();
    if (!thumb.is_empty()) {
      c.fill_rounded_rect(thumb, 3.0f, t.control_border);
      c.fill_rounded_rect_gradient(thumb.inset(1.0f), 2.0f,
                                   mix(t.button, t.bevel_light, 0.55f),
                                   t.button);
    }
  }

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Wheel) {
      const float before = scroll_;
      set_scroll(scroll_ - e.wheel_delta * 24.0f);
      return scroll_ != before;
    }
    if (e.kind == MouseKind::Down && e.button == MouseButton::Left) {
      if (up_arrow_rect().contains(e.pos)) {
        set_scroll(scroll_ - 24.0f);
        return true;
      }
      if (down_arrow_rect().contains(e.pos)) {
        set_scroll(scroll_ + 24.0f);
        return true;
      }
      const Rect thumb = thumb_rect();
      if (!thumb.is_empty() && thumb.contains(e.pos)) {
        dragging_ = true;
        drag_grab_ = e.pos.y - thumb.y;
        return true;
      }
      const Rect area = scroll_area_rect();
      if (e.pos.x >= area.x && e.pos.x < area.right() && e.pos.y >= area.y &&
          e.pos.y < area.bottom() && !thumb.is_empty()) {
        const float page = std::max(24.0f, size().h - 12.0f);
        set_scroll(e.pos.y < thumb.y ? scroll_ - page : scroll_ + page);
        return true;
      }
      return false;
    }
    if (e.kind == MouseKind::Move && dragging_) {
      const Rect area = scroll_area_rect();
      const Rect thumb = thumb_rect();
      const float maxs = max_scroll();
      const float travel = area.h - thumb.h;
      if (maxs > 0.0f && travel > 0.0f) {
        const float y = e.pos.y - drag_grab_ - area.y;
        set_scroll(maxs * std::clamp(y / travel, 0.0f, 1.0f));
      }
      return true;
    }
    if (e.kind == MouseKind::Up && dragging_) {
      dragging_ = false;
      return true;
    }
    return false;
  }

 private:
  float viewport_height() const { return std::max(1.0f, size().h - 12.0f); }
  float text_width() const { return std::max(1.0f, size().w - 33.0f); }
  float max_scroll() const {
    const float content_h =
        std::max(viewport_height(),
                 text_->preferred_height_for_width(text_width()));
    return std::max(0.0f, content_h - viewport_height());
  }
  Rect scroll_area_rect() const {
    return {size().w - 17.0f, 18.0f, 16.0f, std::max(1.0f, size().h - 36.0f)};
  }
  Rect up_arrow_rect() const {
    return {size().w - 16.0f, 2.0f, 14.0f, 15.0f};
  }
  Rect down_arrow_rect() const {
    return {size().w - 16.0f, size().h - 17.0f, 14.0f, 15.0f};
  }
  Rect thumb_rect() const {
    const Rect area = scroll_area_rect();
    const float maxs = max_scroll();
    if (maxs <= 0.0f) return {};
    const float view_h = viewport_height();
    const float content_h = view_h + maxs;
    const float thumb_h =
        std::clamp(area.h * view_h / content_h, 20.0f, area.h);
    const float travel = area.h - thumb_h;
    const float y = area.y + (maxs > 0.0f ? scroll_ / maxs : 0.0f) * travel;
    return {area.x + 2.0f, y, area.w - 4.0f, thumb_h};
  }
  void set_scroll(float offset) {
    const float clamped = std::clamp(offset, 0.0f, max_scroll());
    if (clamped == scroll_) return;
    scroll_ = clamped;
    layout();
    invalidate();
  }

  TextView* text_ = nullptr;
  float scroll_ = 0.0f;
  float drag_grab_ = 0.0f;
  bool dragging_ = false;
};

// --- Selection controls labels helpers -------------------------------------

class FormPage final : public View {
 public:
  enum class Kind { Connection, Display, Advanced };

  FormPage(Kind kind, std::function<void(const std::string&)> status)
      : status_(std::move(status)) {
    auto field_row = [&](const char* caption, const char* value) {
      Label* label = add_label(this, caption, 11.5f, false, false);
      auto field = std::make_unique<TextField>();
      field->set_text(value);
      TextField* raw = add_child(std::move(field));
      raw->set_accessible_name(caption);
      fields_.push_back({label, raw});
    };
    if (kind == Kind::Connection) {
      field_row("Name", "local");
      field_row("Host", "127.0.0.1");
      field_row("Port", "6379");
      field_row("Database", "0");
      options_ = add_child(std::make_unique<GroupBox>("Options"));
      options_->set_legend_background(palette().card);
      auto* ro = options_->add_child(
          std::make_unique<CheckBox>("Read-only browsing", true));
      auto* save = options_->add_child(
          std::make_unique<CheckBox>("Save this profile", false));
      ro->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Read-only browsing: ") + (v ? "on" : "off"));
      });
      save->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Save profile: ") + (v ? "on" : "off"));
      });
      checks_ = {ro, save};
    } else if (kind == Kind::Display) {
      combo_label_ = add_label(this, "Row density", 11.5f, false, false);
      combo_ = add_child(std::make_unique<ComboBox>());
      combo_->set_items({"Comfortable (28 px)", "Compact (24 px)"});
      combo_->set_selected(0);
      combo_->set_on_changed([this](int, const std::string& v) {
        if (status_) status_("Row density: " + v);
      });
      auto* lines = add_child(std::make_unique<CheckBox>(
          "Show folder connector lines", true));
      auto* counts = add_child(std::make_unique<CheckBox>("Show key counts", true));
      lines->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Connector lines: ") + (v ? "on" : "off"));
      });
      counts->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Key counts: ") + (v ? "on" : "off"));
      });
      checks_ = {lines, counts};
    } else {
      field_row("Scan count", "1000");
      auto* logging = add_child(std::make_unique<CheckBox>(
          "Enable command console logging", false));
      auto* confirm = add_child(std::make_unique<CheckBox>(
          "Confirm before delete", true));
      logging->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Console logging: ") + (v ? "on" : "off"));
      });
      confirm->set_on_toggled([this](bool v) {
        if (status_) status_(std::string("Confirm delete: ") + (v ? "on" : "off"));
      });
      checks_ = {logging, confirm};
    }
  }

  void layout() override {
    const Size s = size();
    if (options_) {
      const float col_w = std::max(0.0f, (s.w - 12.0f) * 0.5f);
      float y = 0.0f;
      for (size_t i = 0; i < fields_.size(); ++i) {
        const int col = static_cast<int>(i % 2);
        const int row = static_cast<int>(i / 2);
        const float x = col == 0 ? 0.0f : col_w + 12.0f;
        const float fy = row * 49.0f;
        fields_[i].label->set_bounds({x, fy, col_w, 14.0f});
        fields_[i].field->set_bounds({x, fy + 15.0f, col_w, 28.0f});
        y = fy + 44.0f;
      }
      options_->set_bounds({0.0f, 101.0f, s.w, 60.0f});
      if (checks_.size() >= 1)
        checks_[0]->set_bounds({10.0f, 18.0f, std::max(0.0f, s.w - 20.0f), 19.0f});
      if (checks_.size() >= 2)
        checks_[1]->set_bounds({10.0f, 39.0f, std::max(0.0f, s.w - 20.0f), 19.0f});
      (void)y;
    } else {
      float y = 0.0f;
      if (combo_) {
        combo_label_->set_bounds({0.0f, 0.0f, s.w, 14.0f});
        const float cw = std::min(240.0f, std::max(80.0f, s.w));
        combo_->set_bounds({0.0f, 17.0f, cw, 28.0f});
        y = 57.0f;
      } else {
        if (!fields_.empty()) {
          fields_[0].label->set_bounds({0.0f, 0.0f, 180.0f, 14.0f});
          fields_[0].field->set_bounds({0.0f, 17.0f, 180.0f, 28.0f});
        }
        y = 57.0f;
      }
      for (size_t i = 0; i < checks_.size(); ++i) {
        checks_[i]->set_bounds({0.0f, y + static_cast<float>(i) * 26.0f,
                                s.w, 20.0f});
      }
    }
    View::layout();
  }

 private:
  struct FieldRow {
    Label* label = nullptr;
    TextField* field = nullptr;
  };
  std::function<void(const std::string&)> status_;
  std::vector<FieldRow> fields_;
  std::vector<CheckBox*> checks_;
  GroupBox* options_ = nullptr;
  Label* combo_label_ = nullptr;
  ComboBox* combo_ = nullptr;
};

// --- Menus, dialogs, feedback specimen ------------------------------------

class HoverButton final : public Button {
 public:
  using Button::Button;
  std::function<void()> on_hover_enter;
  std::function<void()> on_hover_leave;

  bool on_mouse(const MouseEvent& e) override {
    if (e.kind == MouseKind::Move && !inside_) {
      inside_ = true;
      if (on_hover_enter) on_hover_enter();
    } else if (e.kind == MouseKind::Leave && inside_) {
      inside_ = false;
      if (on_hover_leave) on_hover_leave();
    }
    return Button::on_mouse(e);
  }

 private:
  bool inside_ = false;
};

class InfoStripView final : public View {
 public:
  explicit InfoStripView(std::string text) : text_(std::move(text)) {}

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    const Rect outer{0.0f, 0.0f, s.w, s.h};
    c.fill_rounded_rect(outer, 4.0f, Color::rgb(0xb3, 0xb7, 0xb5));
    c.fill_rounded_rect(outer.inset(1.0f), 3.0f, Color::rgb(0xf5, 0xf7, 0xfb));
    const float baseline = s.h * 0.5f + 4.0f;
    c.draw_text("i", {8.0f, baseline}, FontSpec{11.0f, true, false}, t.accent);
    c.draw_text(text_, {22.0f, baseline - 0.2f}, FontSpec{10.5f},
                Color::rgb(0x3e, 0x50, 0x66));
  }

 private:
  std::string text_;
};

class PathPictureView final : public View {
 public:
  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    const Rect outer{0, 0, s.w, s.h};
    c.fill_rounded_rect(outer, 4.0f, Color::rgb(0xb3, 0xb7, 0xb5));
    c.fill_rounded_rect(outer.inset(1.0f), 3.0f, Color::rgb(0xf5, 0xf7, 0xfb));
    const float left = 12.0f;
    const float right = s.w - 12.0f;
    const float top = 14.0f;
    const float bottom = s.h - 14.0f;
    auto at = [&](float u, float v) {
      return Point{left + (right - left) * u,
                   bottom - (bottom - top) * v};
    };
    Path line;
    line.move_to(at(0.0f, 0.30f));
    line.cubic_to(at(0.22f, 0.88f), at(0.38f, 0.12f), at(0.56f, 0.58f));
    line.cubic_to(at(0.70f, 0.92f), at(0.84f, 0.30f), at(1.0f, 0.66f));
    Path area = line;
    area.line_to(at(1.0f, 0.0f));
    area.line_to(at(0.0f, 0.0f));
    area.close();
    c.fill_path(area, with_alpha(t.accent, 48));
    c.stroke_line({left, bottom}, {right, bottom},
                  with_alpha(t.card_border, 160), 1.0f);
    c.stroke_path(line, t.accent_strong, 1.8f);
  }
};

class DropAreaView final : public View {
 public:
  DropKind accepts_drop(const DragInfo& info) const override {
    if (info.files) return DropKind::Files;
    if (info.text) return DropKind::Text;
    return DropKind::None;
  }

  void on_drag_enter(const DragInfo&) override { set_active(true); }
  void on_drag_move(const DragInfo&) override { set_active(true); }
  void on_drag_leave() override { set_active(false); }

  void on_drop(const DropEvent& event) override {
    set_active(false);
    if (event.kind == DropKind::Files) {
      for (const std::string& path : event.files)
        add_line("file: " + display_line(path));
    } else if (event.kind == DropKind::Text) {
      add_line("text: " + display_line(event.text));
    }
  }

  void on_paint(Canvas& c) override {
    const ThemeColors& t = palette();
    const Size s = size();
    const Rect outer{0, 0, s.w, s.h};
    c.fill_rounded_rect(outer, 4.0f,
                        active_ ? t.selection_border : t.card_border);
    c.fill_rounded_rect(outer.inset(1.0f), 3.0f, t.card);
    c.draw_text("Drag & Drop", {12.0f, 22.0f},
                FontSpec{12.0f, true, false}, t.text);
    c.draw_text(active_ ? "Drop files or text here"
                        : "Drop files or text to list received paths and text",
                {12.0f, 40.0f}, FontSpec{10.5f},
                active_ ? t.accent_strong : t.text_dim);
    float y = 62.0f;
    if (lines_.empty()) {
      c.draw_text("Nothing received yet.", {12.0f, y}, FontSpec{10.5f},
                  t.text_dim);
      return;
    }
    size_t visible = 0;
    for (const std::string& line : lines_) {
      if (y + 16.0f > s.h - 6.0f) break;
      c.draw_text(line, {12.0f, y}, FontSpec{10.5f}, t.text);
      y += 16.0f;
      ++visible;
    }
    if (visible < lines_.size()) {
      const std::string more =
          "... " + std::to_string(lines_.size() - visible) + " more";
      c.draw_text(more, {12.0f, y}, FontSpec{10.5f}, t.text_dim);
    }
  }

 private:
  void set_active(bool active) {
    if (active_ == active) return;
    active_ = active;
    invalidate();
  }

  static std::string display_line(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
      if (ch == '\n') {
        out += "\\n";
      } else if (ch == '\r') {
        out += "\\r";
      } else if (ch == '\0') {
        out += "\xEF\xBF\xBD";
      } else {
        out += ch;
      }
    }
    return out;
  }

  void add_line(std::string line) {
    lines_.push_back(std::move(line));
    invalidate();
  }

  bool active_ = false;
  std::vector<std::string> lines_;
};

struct GalleryCallbacks {
  std::function<void(std::string)> status;
  std::function<void(Point)> open_context_menu;
  std::function<void()> open_confirm_dialog;
  std::function<void()> open_native_confirm_dialog;
  std::function<void(const std::string&, Point)> show_tooltip;
  std::function<void()> hide_tooltip;
};

// --- Main gallery cards ----------------------------------------------------

class GalleryContent final : public View {
 public:
  explicit GalleryContent(GalleryCallbacks callbacks)
      : callbacks_(std::move(callbacks)) {
    build_buttons();
    build_text();
    build_lists();
    build_selection();
    build_tabs();
    build_menus();
    build_toolbar_strip();
    build_drop_area();
    progress_timer_ = set_timer(
        std::chrono::milliseconds(900),
        [this] {
          progress_value_ += 0.04f;
          if (progress_value_ > 1.0f) progress_value_ = 0.10f;
          progress_->set_value(progress_value_);
          progress_percent_->set_text(
              std::to_string(static_cast<int>(std::lround(progress_value_ * 100))) +
              "%");
        },
        true);
  }

  ~GalleryContent() override {
    if (progress_timer_) cancel_timer(progress_timer_);
  }

  void focus_initial() {
    if (RootView* r = root()) {
      if (focused_field_) {
        focused_field_->select_all();
        r->set_focus(focused_field_);
      }
    }
  }

  float preferred_height_for_width(float) const override { return 1360.0f; }

  float category_y(const std::string& category) const {
    if (category == "Text & Inputs") return std::max(0.0f, text_group_->bounds().y - 14.0f);
    if (category == "Selection Controls") return std::max(0.0f, selection_group_->bounds().y - 14.0f);
    if (category == "Lists & Tables" || category == "Tree View")
      return std::max(0.0f, lists_group_->bounds().y - 14.0f);
    if (category == "Tabs & Layout") return std::max(0.0f, tabs_group_->bounds().y - 14.0f);
    if (category == "Menus" || category == "Dialogs" || category == "Tooltips" ||
        category == "Notifications" || category == "Status bar" ||
        category == "Progress" || category == "Info strip")
      return std::max(0.0f, menus_group_->bounds().y - 14.0f);
    if (category == "Drag & Drop")
      return std::max(0.0f, drop_area_->bounds().y - 14.0f);
    return 0.0f;
  }

  void layout() override {
    const Size s = size();
    if (s.w < 200.0f) {
      View::layout();
      return;
    }
    const float pad_x = 15.0f;
    const float pad_top = 14.0f;
    const float gap = 13.0f;
    const float usable = std::max(100.0f, s.w - 2.0f * pad_x);
    const float left_w = (usable - gap) * 1.04f / 2.0f;
    const float right_w = usable - gap - left_w;
    const float x_left = pad_x;
    const float x_right = pad_x + left_w + gap;

    float y = pad_top;
    buttons_group_->set_bounds({x_left, y, left_w, 132.0f});
    layout_buttons();
    y += 132.0f + gap;
    text_group_->set_bounds({x_left, y, left_w, 364.0f});
    layout_text();
    y += 364.0f + gap;
    lists_group_->set_bounds({x_left, y, left_w, 388.0f});
    layout_lists();
    const float left_bottom = y + 388.0f;

    y = pad_top;
    selection_group_->set_bounds({x_right, y, right_w, 336.0f});
    layout_selection();
    y += 336.0f + gap;
    tabs_group_->set_bounds({x_right, y, right_w, 250.0f});
    layout_tabs();
    y += 250.0f + gap;
    menus_group_->set_bounds({x_right, y, right_w, 229.0f});
    layout_menus();
    y += 229.0f + gap;
    toolbar_tabs_group_->set_bounds({x_right, y, right_w, 164.0f});
    layout_toolbar_strip();
    const float right_bottom = y + 164.0f;
    const float drop_y = std::max(left_bottom, right_bottom) + gap;
    drop_area_->set_bounds({x_left, drop_y, usable, 170.0f});
    path_picture_->set_bounds({x_left, drop_y + 170.0f + gap, 260.0f, 96.0f});
    View::layout();
  }

  void on_paint(Canvas& c) override {
    const Size s = size();
    c.fill_rect({0, 0, s.w, s.h}, palette().panel);
  }

 private:
  GroupBox* add_group(const char* title) {
    return add_child(std::make_unique<GroupBox>(title));
  }

  void status(std::string text) {
    if (callbacks_.status) callbacks_.status(std::move(text));
  }

  enum class DocPhase { Ready, Connecting, Error, Disconnected };
  struct DocTab {
    std::string id;
    std::string title;
    DocPhase phase = DocPhase::Disconnected;
  };

  std::vector<TabStrip::Item> doc_tab_items() const {
    std::vector<TabStrip::Item> items;
    items.reserve(doc_tabs_.size());
    for (const DocTab& tab : doc_tabs_)
      items.push_back({tab.id, tab.title});
    return items;
  }

  void apply_doc_tab_marks() {
    if (!tab_strip_) return;
    const ThemeColors& t = palette();
    for (const DocTab& tab : doc_tabs_) {
      Color color = t.text_disabled;
      const char* text = "disconnected";
      switch (tab.phase) {
        case DocPhase::Ready:
          color = Color::rgb(44, 140, 74);
          text = "ready";
          break;
        case DocPhase::Connecting:
          color = t.accent;
          text = "connecting";
          break;
        case DocPhase::Error:
          color = t.danger;
          text = "error";
          break;
        case DocPhase::Disconnected:
          break;
      }
      tab_strip_->set_mark(
          tab.id,
          [color](Canvas& c, const Rect& r, Color) {
            const float cx = r.x + r.w * 0.5f;
            const float cy = r.y + r.h * 0.5f;
            c.fill_rounded_rect({cx - 3.0f, cy - 3.0f, 6.0f, 6.0f}, 3.0f,
                                color);
          },
          text);
    }
  }

  // --- Buttons card ------------------------------------------------------
  void build_buttons() {
    buttons_group_ = add_group("Buttons & States");
    auto button = [&](const char* label, std::function<void()> cb) {
      auto* b = buttons_group_->add_child(std::make_unique<Button>(label));
      b->set_on_click([this, cb = std::move(cb)] {
        cb();
      });
      return b;
    };
    normal_btn_ = button("Normal", [this] { status("Normal button clicked"); });
    hover_btn_ = buttons_group_->add_child(
        std::make_unique<StateButton>("Hover", true, false, false));
    pressed_btn_ = buttons_group_->add_child(
        std::make_unique<StateButton>("Pressed", false, true, false));
    disabled_btn_ = button("Disabled", [] {});
    disabled_btn_->set_enabled(false);
    default_btn_ = button("Default", [this] { status("Default button clicked"); });
    default_btn_->set_default(true);
    focused_btn_ = buttons_group_->add_child(
        std::make_unique<StateButton>("Focused", false, false, true));
    row1_ = {normal_btn_, hover_btn_, pressed_btn_, disabled_btn_, default_btn_,
             focused_btn_};

    auto add_icon_button = [&](ToolIcon icon, const char* name) {
      auto view = std::make_unique<IconButtonView>(icon, name);
      IconButtonView* raw = view.get();
      buttons_group_->add_child(std::move(view));
      raw->on_click = [this, name] {
        status(std::string("Icon toolbar: ") + name);
      };
      raw->on_hover_enter = [this, raw, name] {
        if (callbacks_.show_tooltip) {
          callbacks_.show_tooltip(
              name, raw->point_to_root(
                        {raw->size().w * 0.5f, raw->size().h + 4.0f}));
        }
      };
      raw->on_hover_leave = [this] {
        if (callbacks_.hide_tooltip) callbacks_.hide_tooltip();
      };
      icon_row_.push_back(raw);
    };
    add_icon_button(ToolIcon::Save, "Save");
    add_icon_button(ToolIcon::Open, "Open");
    add_icon_button(ToolIcon::Copy, "Copy");
    add_icon_button(ToolIcon::Cut, "Cut");
    add_icon_button(ToolIcon::Paste, "Paste");
    add_icon_button(ToolIcon::Refresh, "Refresh");
    ok_btn_ = button("OK", [this] { status("Small button: OK"); });
    cancel_btn_ = button("Cancel", [this] { status("Small button: Cancel"); });

    caption_ = add_label(
        buttons_group_,
        "Lighter 25 px buttons with 3 px radii and crisp 1 px bevels. The "
        "icon-only toolbar row shows Save, Open, Copy, Cut, Paste and Refresh.",
        11.0f, false, true, true);
  }

  void layout_buttons() {
    const float widths1[] = {64, 64, 68, 72, 72, 72};
    float x = 13.0f;
    for (size_t i = 0; i < row1_.size(); ++i) {
      row1_[i]->set_bounds({x, 24.0f, widths1[i], 25.0f});
      x += widths1[i] + 8.0f;
    }
    x = 13.0f;
    for (IconButtonView* icon : icon_row_) {
      icon->set_bounds({x, 55.0f, 25.0f, 25.0f});
      x += 29.0f;
    }
    x += 8.0f;
    ok_btn_->set_bounds({x, 57.0f, 44.0f, 22.0f});
    cancel_btn_->set_bounds({x + 50.0f, 57.0f, 54.0f, 22.0f});
    caption_->set_bounds({13.0f, 89.0f, std::max(40.0f, buttons_group_->size().w - 26.0f), 32.0f});
  }

  // --- Text card ---------------------------------------------------------
  void build_text() {
    text_group_ = add_group("Text & Inputs");
    auto field = [&](const char* caption, const char* value, bool enabled = true,
                     bool password = false) {
      Label* label = add_label(text_group_, caption, 11.5f, false, false);
      auto tf = std::make_unique<TextField>();
      tf->set_text(value);
      tf->set_enabled(enabled);
      if (password) tf->set_password(true);
      TextField* raw = text_group_->add_child(std::move(tf));
      raw->set_accessible_name(caption);
      raw->set_on_submit([this](const std::string& text) {
        status("Submit: " + text);
      });
      return std::pair<Label*, TextField*>(label, raw);
    };
    normal_item_ = field("Normal", "Valkey 9.1.3");
    focused_item_ = field("Focused", "127.0.0.1");
    disabled_item_ = field("Disabled", "localhost", false);
    password_item_ = field("Password", "demo-password", true, true);
    focused_field_ = focused_item_.second;

    search_label_ = add_label(text_group_, "Search / placeholder", 11.5f, false, false);
    auto search = std::make_unique<TextField>();
    search->set_placeholder("Filter keys (e.g. user:*)");
    search_ = text_group_->add_child(std::move(search));
    search_->set_on_submit([this](const std::string& text) {
      status("Filter: " + text);
    });

    text_subhead_ = add_label(text_group_, "TEXT AREA + CLASSIC SCROLLBAR", 10.5f,
                              true, true);
    textarea_ = text_group_->add_child(std::make_unique<TextArea>());
    textarea_->set_placeholder("Write a message...");
    textarea_->set_min_lines(2);
    textarea_->set_max_lines(4);
    textarea_->set_text(
        "Multi-line message box.\nEnter adds a line; Shift+Enter sends.");
    textarea_->set_on_submit([this](const std::string& text) {
      status("Send: " + text);
    });
    text_frame_ = text_group_->add_child(std::make_unique<TextFrameView>());
  }

  void layout_text() {
    const float w = text_group_->size().w;
    const float inner_x = 13.0f;
    const float inner_w = std::max(80.0f, w - 26.0f);
    const float col_w = (inner_w - 12.0f) * 0.5f;
    auto place = [&](std::pair<Label*, TextField*>& item, float x, float y) {
      item.first->set_bounds({x, y, col_w, 14.0f});
      item.second->set_bounds({x, y + 14.0f, col_w, 28.0f});
    };
    place(normal_item_, inner_x, 21.0f);
    place(focused_item_, inner_x + col_w + 12.0f, 21.0f);
    place(disabled_item_, inner_x, 71.0f);
    place(password_item_, inner_x + col_w + 12.0f, 71.0f);
    search_label_->set_bounds({inner_x, 121.0f, inner_w, 14.0f});
    search_->set_bounds({inner_x, 135.0f, inner_w, 28.0f});
    text_subhead_->set_bounds({inner_x, 173.0f, inner_w, 13.0f});
    textarea_->set_bounds({inner_x, 189.0f, inner_w, 64.0f});
    text_frame_->set_bounds({inner_x, 261.0f, inner_w, 89.0f});
  }

  // --- Lists & trees card ------------------------------------------------
  void build_lists() {
    lists_group_ = add_group("Lists & Trees");
    tree_subhead_ = add_label(lists_group_, "TREE VIEW", 10.5f, true, true);
    tree_sample_ = lists_group_->add_child(std::make_unique<TreeSampleView>());
    table_subhead_ = add_label(lists_group_, "LIST VIEW / TABLE", 10.5f, true, true);
    table_sample_ = lists_group_->add_child(std::make_unique<TableSampleView>());
  }

  void layout_lists() {
    const float w = lists_group_->size().w;
    const float inner_x = 13.0f;
    const float inner_w = std::max(80.0f, w - 26.0f);
    tree_subhead_->set_bounds({inner_x, 21.0f, inner_w, 13.0f});
    tree_sample_->set_bounds({inner_x, 36.0f, inner_w, 228.0f});
    table_subhead_->set_bounds({inner_x, 270.0f, inner_w, 13.0f});
    table_sample_->set_bounds({inner_x, 285.0f, inner_w, 93.0f});
  }

  // --- Selection controls card ------------------------------------------
  void build_selection() {
    selection_group_ = add_group("Selection Controls");
    check_subhead_ = add_label(selection_group_, "CHECK BOXES", 10.5f, true, true);
    check_checked_ = selection_group_->add_child(
        std::make_unique<CheckBox>("Show hidden keys", true));
    check_wrap_ = selection_group_->add_child(
        std::make_unique<CheckBox>("Wrap long values", false));
    check_mixed_ = selection_group_->add_child(
        std::make_unique<CheckBox>("Mixed state", false));
    check_mixed_->set_indeterminate(true);
    check_disabled_ = selection_group_->add_child(
        std::make_unique<CheckBox>("Disabled", true));
    check_disabled_->set_enabled(false);
    check_checked_->set_on_toggled([this](bool v) {
      status(std::string("Show hidden keys: ") + (v ? "on" : "off"));
    });
    check_wrap_->set_on_toggled([this](bool v) {
      status(std::string("Wrap long values: ") + (v ? "on" : "off"));
    });
    check_mixed_->set_on_toggled([this](bool v) {
      status(std::string("Mixed state resolved: ") + (v ? "checked" : "unchecked"));
    });

    radio_subhead_ = add_label(selection_group_, "RADIO BUTTONS", 10.5f, true, true);
    radio_comfort_ = selection_group_->add_child(
        std::make_unique<RadioButton>("Comfortable", true));
    radio_compact_ = selection_group_->add_child(
        std::make_unique<RadioButton>("Compact", false));
    radio_disabled_ = selection_group_->add_child(
        std::make_unique<RadioButton>("Disabled", false));
    radio_disabled_->set_enabled(false);
    radios_ = {radio_comfort_, radio_compact_};
    for (RadioButton* radio : radios_) {
      radio->set_on_selected([this, radio] {
        for (RadioButton* other : radios_) other->set_selected(other == radio);
        status("Density: " + radio->label());
      });
    }

    switch_ = selection_group_->add_child(std::make_unique<Switch>(
        "Modern switch: Show advanced widgets", true));
    switch_->set_on_toggled([this](bool v) {
      status(std::string("Show advanced widgets: ") + (v ? "on" : "off"));
    });

    combo_subhead_ = add_label(selection_group_, "COMBO BOX", 10.5f, true, true);
    combo_label_ = add_label(selection_group_, "Encoding", 11.5f, false, false);
    combo_ = selection_group_->add_child(std::make_unique<ComboBox>());
    combo_->set_items({"Auto-detect (recommended)", "UTF-8", "UTF-16"});
    combo_->set_selected(0);
    combo_->set_on_changed([this](int, const std::string& value) {
      status("Encoding: " + value);
    });

    slider_subhead_ = add_label(selection_group_, "SLIDER & PROGRESS", 10.5f, true, true);
    slider_caption_ = add_label(selection_group_, "Row height", 11.5f, false, true);
    slider_ = selection_group_->add_child(std::make_unique<Slider>());
    slider_->set_range(16.0, 36.0);
    slider_->set_value(28.0);
    slider_value_ = selection_group_->add_child(
        std::make_unique<RightLabel>("28 px", 11.5f));
    slider_->set_on_changed([this](double value) {
      const int px = static_cast<int>(std::lround(value));
      slider_value_->set_text(std::to_string(px) + " px");
      status("Row height: " + std::to_string(px) + " px");
    });

    progress_label_ = add_label(selection_group_, "Importing keys...", 11.5f, false, true);
    progress_percent_ = selection_group_->add_child(
        std::make_unique<RightLabel>("64%", 11.5f));
    progress_ = selection_group_->add_child(std::make_unique<ProgressBar>(0.64f));
  }

  void layout_selection() {
    const float w = selection_group_->size().w;
    const float inner_x = 13.0f;
    const float inner_w = std::max(80.0f, w - 26.0f);
    const float col_w = (inner_w - 15.0f) * 0.5f;
    check_subhead_->set_bounds({inner_x, 21.0f, inner_w, 13.0f});
    check_checked_->set_bounds({inner_x, 37.0f, col_w, 19.0f});
    check_wrap_->set_bounds({inner_x + col_w + 15.0f, 37.0f, col_w, 19.0f});
    check_mixed_->set_bounds({inner_x, 59.0f, col_w, 19.0f});
    check_disabled_->set_bounds({inner_x + col_w + 15.0f, 59.0f, col_w, 19.0f});

    radio_subhead_->set_bounds({inner_x, 87.0f, inner_w, 13.0f});
    radio_comfort_->set_bounds({inner_x, 103.0f, col_w, 19.0f});
    radio_compact_->set_bounds({inner_x + col_w + 15.0f, 103.0f, col_w, 19.0f});
    radio_disabled_->set_bounds({inner_x, 126.0f, col_w, 19.0f});

    switch_->set_bounds({inner_x, 146.0f, inner_w, 24.0f});
    combo_subhead_->set_bounds({inner_x, 176.0f, inner_w, 13.0f});
    combo_label_->set_bounds({inner_x, 191.0f, inner_w, 14.0f});
    combo_->set_bounds({inner_x, 206.0f, inner_w, 28.0f});

    slider_subhead_->set_bounds({inner_x, 242.0f, inner_w, 13.0f});
    slider_caption_->set_bounds({inner_x, 261.0f, 64.0f, 18.0f});
    slider_->set_bounds({inner_x + 72.0f, 258.0f,
                         std::max(40.0f, inner_w - 72.0f - 48.0f), 22.0f});
    slider_value_->set_bounds({inner_x + inner_w - 42.0f, 261.0f, 42.0f, 18.0f});
    progress_label_->set_bounds({inner_x, 287.0f, inner_w * 0.6f, 13.0f});
    progress_percent_->set_bounds({inner_x + inner_w - 50.0f, 287.0f, 50.0f, 13.0f});
    progress_->set_bounds({inner_x, 303.0f, inner_w, 17.0f});
  }

  // --- Tabs & group boxes card ------------------------------------------
  void build_tabs() {
    tabs_group_ = add_group("Tabs & Group Boxes");
    tabs_ = tabs_group_->add_child(std::make_unique<Tabs>());
    auto status_cb = [this](const std::string& text) { status(text); };
    tabs_->add_tab("Connection",
                   std::make_unique<FormPage>(FormPage::Kind::Connection, status_cb));
    tabs_->add_tab("Display",
                   std::make_unique<FormPage>(FormPage::Kind::Display, status_cb));
    tabs_->add_tab("Advanced",
                   std::make_unique<FormPage>(FormPage::Kind::Advanced, status_cb));
    tabs_->set_on_changed([this](int) {
      status("Tab: " + tabs_->tab_label(tabs_->selected()));
    });
  }

  void layout_tabs() {
    const float w = tabs_group_->size().w;
    tabs_->set_bounds({13.0f, 22.0f, std::max(120.0f, w - 26.0f), 216.0f});
  }

  // --- Menus & dialogs card ---------------------------------------------
  void build_menus() {
    menus_group_ = add_group("Menus, Dialogs & Feedback");
    context_btn_ = menus_group_->add_child(
        std::make_unique<Button>("Context menu..."));
    context_btn_->set_on_click([this] {
      if (callbacks_.open_context_menu && context_btn_) {
        callbacks_.open_context_menu(
            context_btn_->point_to_root({0.0f, context_btn_->size().h + 2.0f}));
      }
    });
    native_btn_ = menus_group_->add_child(
        std::make_unique<Button>("Native dialog..."));
    native_btn_->set_on_click([this] {
      if (callbacks_.open_native_confirm_dialog)
        callbacks_.open_native_confirm_dialog();
    });
    confirm_btn_ = menus_group_->add_child(
        std::make_unique<Button>("Overlay dialog..."));
    confirm_btn_->set_on_click([this] {
      if (callbacks_.open_confirm_dialog) callbacks_.open_confirm_dialog();
    });
    auto tip_button = std::make_unique<HoverButton>("Hover for tooltip");
    tooltip_btn_ = menus_group_->add_child(std::move(tip_button));
    tooltip_btn_->set_on_click([this] {
      status("Tooltip demo: refresh requested");
    });
    tooltip_btn_->on_hover_enter = [this] {
      if (callbacks_.show_tooltip && tooltip_btn_) {
        callbacks_.show_tooltip(
            "Refresh key list (F5)",
            tooltip_btn_->point_to_root(
                {tooltip_btn_->size().w * 0.5f, tooltip_btn_->size().h + 4.0f}));
      }
    };
    tooltip_btn_->on_hover_leave = [this] {
      if (callbacks_.hide_tooltip) callbacks_.hide_tooltip();
    };
    tooltip_hint_ = add_label(menus_group_,
                              "Toolbar buttons also show live tooltips.", 11.0f,
                              false, true, true);
    info_strip_ = menus_group_->add_child(std::make_unique<InfoStripView>(
        "Inline info strip for non-modal notices and validation hints."));
    menus_note_ = add_label(
        menus_group_,
        "Native dialogs are separate movable windows; overlay dialogs stay "
        "inside this window. Context menus support shortcuts, checkmarks and "
        "disabled rows; tooltips float without stealing input.",
        11.0f, false, true, true);
    family_note_ = add_label(menus_group_, "Named serif family caption.",
                             11.0f, false, true);
    family_note_->set_font(
        FontSpec{11.0f, false, false, false,
                 FontFamily({"DejaVu Serif", "Liberation Serif",
                             "Times New Roman", "Georgia"})});
  }

  void layout_menus() {
    const float w = menus_group_->size().w;
    const float inner_x = 13.0f;
    const float inner_w = std::max(160.0f, w - 26.0f);
    const float btn_gap = 8.0f;
    const float btn_w = (inner_w - 2.0f * btn_gap) / 3.0f;
    context_btn_->set_bounds({inner_x, 23.0f, btn_w, 26.0f});
    native_btn_->set_bounds(
        {inner_x + btn_w + btn_gap, 23.0f, btn_w, 26.0f});
    confirm_btn_->set_bounds(
        {inner_x + 2.0f * (btn_w + btn_gap), 23.0f, btn_w, 26.0f});
    tooltip_btn_->set_bounds({inner_x, 61.0f, 158.0f, 26.0f});
    tooltip_hint_->set_bounds({inner_x + 176.0f, 62.0f,
                               std::max(40.0f, inner_w - 176.0f), 34.0f});
    info_strip_->set_bounds({inner_x, 104.0f, inner_w, 26.0f});
    menus_note_->set_bounds({inner_x, 140.0f, inner_w, 58.0f});
    family_note_->set_bounds({inner_x, 202.0f, inner_w, 16.0f});
  }

  // --- Toolbar buttons & document tab strip card ------------------------
  void build_drop_area() {
    drop_area_ = add_child(std::make_unique<DropAreaView>());
    path_picture_ = add_child(std::make_unique<PathPictureView>());
  }

  void build_toolbar_strip() {
    toolbar_tabs_group_ = add_group("Toolbar & Document Tabs");
    toolbar_subhead_ =
        add_label(toolbar_tabs_group_, "TOOLBAR BUTTONS", 10.5f, true, true);
    const auto draw_connect = [](Canvas& c, const Rect& r, Color color) {
      const float cx = r.x + r.w * 0.5f;
      const float cy = r.y + r.h * 0.5f;
      c.stroke_rounded_rect({cx - 6.0f, cy - 3.0f, 7.0f, 6.0f}, 2.0f, color,
                            1.4f);
      c.stroke_rounded_rect({cx - 1.0f, cy - 3.0f, 7.0f, 6.0f}, 2.0f, color,
                            1.4f);
      c.stroke_line({cx - 2.0f, cy}, {cx + 2.0f, cy}, color, 1.3f);
    };
    const auto draw_disconnect = [](Canvas& c, const Rect& r, Color color) {
      const float cx = r.x + r.w * 0.5f;
      const float cy = r.y + r.h * 0.5f;
      c.stroke_line({cx - 4.5f, cy - 4.5f}, {cx + 4.5f, cy + 4.5f}, color,
                    1.5f);
      c.stroke_line({cx + 4.5f, cy - 4.5f}, {cx - 4.5f, cy + 4.5f}, color,
                    1.5f);
    };
    const auto draw_lock = [](Canvas& c, const Rect& r, Color color) {
      const float cx = r.x + r.w * 0.5f;
      const float cy = r.y + r.h * 0.5f;
      stroke_arc(c, {cx, cy - 1.0f}, 4.0f, 200.0f, 340.0f, color, 1.4f);
      c.stroke_rect({cx - 5.0f, cy - 1.0f, 10.0f, 8.0f}, color, 1.4f);
      c.fill_rect({cx - 1.0f, cy + 2.0f, 2.0f, 3.0f}, color);
    };

    connect_btn_ = toolbar_tabs_group_->add_child(
        std::make_unique<ToolbarButton>(
            ToolbarButton::IconDraw(draw_connect), "Connect..."));
    connect_btn_->set_emphasized(true);
    connect_btn_->set_on_click([this] {
      status("Toolbar button: Connect");
    });
    disconnect_btn_ = toolbar_tabs_group_->add_child(
        std::make_unique<ToolbarButton>(
            ToolbarButton::IconDraw(draw_disconnect), "Disconnect"));
    disconnect_btn_->set_on_click([this] {
      status("Toolbar button: Disconnect");
    });
    new_key_btn_ = toolbar_tabs_group_->add_child(
        std::make_unique<ToolbarButton>(ButtonIcon::Plus, "New Key..."));
    new_key_btn_->set_on_click([this] {
      status("Toolbar button: New Key");
    });
    read_only_btn_ = toolbar_tabs_group_->add_child(
        std::make_unique<ToolbarButton>(ToolbarButton::IconDraw(draw_lock),
                                        "Read-only"));
    read_only_btn_->set_checkable(true);
    read_only_btn_->set_checked(false);
    read_only_btn_->set_on_click([this] {
      status(std::string("Toolbar button: Read-only ") +
             (read_only_btn_->checked() ? "on" : "off"));
    });

    tab_subhead_ = add_label(toolbar_tabs_group_, "DOCUMENT TAB STRIP",
                             10.5f, true, true);
    doc_tabs_ = {{"doc-1", "Connection", DocPhase::Ready},
                 {"doc-2", "Server monitoring", DocPhase::Connecting},
                 {"doc-3", "Keys", DocPhase::Error},
                 {"doc-4", "Logs", DocPhase::Disconnected}};
    tab_strip_ = toolbar_tabs_group_->add_child(std::make_unique<TabStrip>());
    tab_strip_->set_accessible_name("Document tabs");
    tab_strip_->set_tabs(doc_tab_items());
    apply_doc_tab_marks();
    tab_strip_->set_on_changed([this](int index) {
      status("Document tab: " + tab_strip_->title(index));
    });
    tab_strip_->set_on_close([this](int index) {
      if (index < 0 || index >= static_cast<int>(doc_tabs_.size())) return;
      const std::string title = doc_tabs_[static_cast<size_t>(index)].title;
      const int old_selected = tab_strip_->selected();
      doc_tabs_.erase(doc_tabs_.begin() + index);
      int next_selected = old_selected;
      if (doc_tabs_.empty()) {
        next_selected = -1;
      } else if (index < old_selected) {
        next_selected = old_selected - 1;
      } else if (index == old_selected) {
        next_selected =
            std::min(index, static_cast<int>(doc_tabs_.size()) - 1);
      }
      tab_strip_->set_tabs(doc_tab_items(), next_selected);
      apply_doc_tab_marks();
      status("Closed document tab: " + title);
    });
    tab_strip_->set_on_add([this] {
      doc_tabs_.push_back(
          {"doc-" + std::to_string(next_doc_tab_id_++),
           "Untitled " + std::to_string(next_doc_tab_++),
           DocPhase::Disconnected});
      tab_strip_->set_tabs(doc_tab_items(),
                           static_cast<int>(doc_tabs_.size()) - 1);
      apply_doc_tab_marks();
      status("Added document tab: " +
             tab_strip_->title(tab_strip_->selected()));
    });
    tab_strip_->set_on_context([this](int index, Point point) {
      if (index >= 0 && index < static_cast<int>(doc_tabs_.size()))
        status("Document tab context: " +
               doc_tabs_[static_cast<size_t>(index)].title);
      if (callbacks_.open_context_menu) callbacks_.open_context_menu(point);
    });
    tab_hint_ = add_label(
        toolbar_tabs_group_,
        "Close, add and right-click document tabs; Left/Right, Home/End "
        "and Delete work from the keyboard.",
        11.0f, false, true, true);
  }

  void layout_toolbar_strip() {
    const float w = toolbar_tabs_group_->size().w;
    const float inner_x = 13.0f;
    const float inner_w = std::max(160.0f, w - 26.0f);
    toolbar_subhead_->set_bounds({inner_x, 21.0f, inner_w, 13.0f});
    const float gap = 6.0f;
    const float btn_w = std::max(72.0f, (inner_w - 3.0f * gap) / 4.0f);
    ToolbarButton* buttons[] = {connect_btn_, disconnect_btn_, new_key_btn_,
                                read_only_btn_};
    for (int i = 0; i < 4; ++i)
      buttons[i]->set_bounds(
          {inner_x + static_cast<float>(i) * (btn_w + gap), 36.0f, btn_w,
           28.0f});
    tab_subhead_->set_bounds({inner_x, 74.0f, inner_w, 13.0f});
    tab_strip_->set_bounds({inner_x, 92.0f, inner_w, 30.0f});
    tab_hint_->set_bounds({inner_x, 128.0f, inner_w, 26.0f});
  }

  GalleryCallbacks callbacks_;

  GroupBox* buttons_group_ = nullptr;
  std::vector<View*> row1_;
  std::vector<IconButtonView*> icon_row_;
  Button* normal_btn_ = nullptr;
  View* hover_btn_ = nullptr;
  View* pressed_btn_ = nullptr;
  Button* disabled_btn_ = nullptr;
  Button* default_btn_ = nullptr;
  View* focused_btn_ = nullptr;
  Button* ok_btn_ = nullptr;
  Button* cancel_btn_ = nullptr;
  Label* caption_ = nullptr;

  GroupBox* text_group_ = nullptr;
  std::pair<Label*, TextField*> normal_item_;
  std::pair<Label*, TextField*> focused_item_;
  std::pair<Label*, TextField*> disabled_item_;
  std::pair<Label*, TextField*> password_item_;
  Label* search_label_ = nullptr;
  TextField* search_ = nullptr;
  Label* text_subhead_ = nullptr;
  TextArea* textarea_ = nullptr;
  TextFrameView* text_frame_ = nullptr;
  TextField* focused_field_ = nullptr;

  GroupBox* lists_group_ = nullptr;
  Label* tree_subhead_ = nullptr;
  TreeSampleView* tree_sample_ = nullptr;
  Label* table_subhead_ = nullptr;
  TableSampleView* table_sample_ = nullptr;

  GroupBox* selection_group_ = nullptr;
  Label* check_subhead_ = nullptr;
  CheckBox* check_checked_ = nullptr;
  CheckBox* check_wrap_ = nullptr;
  CheckBox* check_mixed_ = nullptr;
  CheckBox* check_disabled_ = nullptr;
  Label* radio_subhead_ = nullptr;
  RadioButton* radio_comfort_ = nullptr;
  RadioButton* radio_compact_ = nullptr;
  RadioButton* radio_disabled_ = nullptr;
  std::vector<RadioButton*> radios_;
  Switch* switch_ = nullptr;
  Label* combo_subhead_ = nullptr;
  Label* combo_label_ = nullptr;
  ComboBox* combo_ = nullptr;
  Label* slider_subhead_ = nullptr;
  Label* slider_caption_ = nullptr;
  Slider* slider_ = nullptr;
  RightLabel* slider_value_ = nullptr;
  Label* progress_label_ = nullptr;
  RightLabel* progress_percent_ = nullptr;
  ProgressBar* progress_ = nullptr;
  float progress_value_ = 0.64f;
  TimerId progress_timer_ = 0;

  GroupBox* tabs_group_ = nullptr;
  Tabs* tabs_ = nullptr;

  GroupBox* menus_group_ = nullptr;
  Button* context_btn_ = nullptr;
  Button* native_btn_ = nullptr;
  Button* confirm_btn_ = nullptr;
  HoverButton* tooltip_btn_ = nullptr;
  Label* tooltip_hint_ = nullptr;
  InfoStripView* info_strip_ = nullptr;
  Label* menus_note_ = nullptr;
  Label* family_note_ = nullptr;

  GroupBox* toolbar_tabs_group_ = nullptr;
  DropAreaView* drop_area_ = nullptr;
  PathPictureView* path_picture_ = nullptr;
  Label* toolbar_subhead_ = nullptr;
  ToolbarButton* connect_btn_ = nullptr;
  ToolbarButton* disconnect_btn_ = nullptr;
  ToolbarButton* new_key_btn_ = nullptr;
  ToolbarButton* read_only_btn_ = nullptr;
  Label* tab_subhead_ = nullptr;
  TabStrip* tab_strip_ = nullptr;
  Label* tab_hint_ = nullptr;
  std::vector<DocTab> doc_tabs_;
  int next_doc_tab_ = 1;
  int next_doc_tab_id_ = 5;
};

// --- Root shell ------------------------------------------------------------

class GalleryShell final : public View {
 public:
  std::function<void(Point)> on_context_menu;
  std::function<void()> on_confirm_dialog;
  std::function<void()> on_native_confirm_dialog;

  GalleryShell() { build(); }
  ~GalleryShell() override { *alive_ = false; }

  void save_as() {
    SaveFileDialogOptions options;
    options.title = "Save File";
    options.initial_file = "untitled.txt";
    options.filters.push_back({"Text files", {"*.txt"}});
    options.default_extension = ".txt";
    set_status("Save As...");
    const std::shared_ptr<bool> alive = alive_;
    show_save_file_dialog(
        options, [this, alive](FileDialogResult result) {
          if (!*alive) return;
          if (!result.error.empty()) {
            set_status("Save failed: " + result.error);
          } else if (result.path.empty()) {
            set_status("Save canceled");
          } else if (result.overwrite_unprompted) {
            set_status("Save As: " + result.path + " (existing file)");
          } else {
            set_status("Save As: " + result.path);
          }
        });
  }

  // Re-creates the subtree after a theme swap: construction-time palette
  // reads (dim label colors, legend/background colors, text base styles)
  // would otherwise keep the previous theme's colors.
  void rebuild() {
    std::vector<View*> old;
    for (const auto& child : children()) old.push_back(child.get());
    for (View* child : old) remove_child(child);
    toolbar_ = nullptr;
    sidebar_ = nullptr;
    scroll_ = nullptr;
    content_ = nullptr;
    status_bar_ = nullptr;
    tooltip_ = nullptr;
    build();
    toolbar_->set_native_top_border(native_menu_bar_);
    toolbar_->set_theme_label(theme_label_);
    layout();
    invalidate();
  }

 private:
  void build() {
    toolbar_ = add_child(std::make_unique<ToolbarView>());
    toolbar_->set_on_action([this](int id) {
      if (id == 4) {
        set_status(std::string("Grid view: ") + (toolbar_->grid_active() ? "on" : "off"));
      } else if (id == 1) {
        set_status("Toolbar: New");
      } else if (id == 2) {
        set_status("Toolbar: Open");
      } else if (id == 5) {
        save_as();
      } else {
        set_status("Toolbar: Refresh");
      }
    });
    toolbar_->set_on_tooltip(
        [this](const std::string& text, Point anchor) {
          show_tooltip(text, anchor);
        },
        [this] { hide_tooltip(); });
    sidebar_ = add_child(std::make_unique<SidebarView>());
    sidebar_->nav()->set_on_category([this](const std::string& category) {
      scroll_->set_scroll_offset(content_->category_y(category));
      set_status("Category: " + category);
    });
    sidebar_->search()->set_on_submit([this](const std::string& text) {
      set_status("Filter: " + text);
    });
    scroll_ = add_child(std::make_unique<ScrollView>());
    scroll_->set_background(palette().panel);

    GalleryCallbacks callbacks;
    callbacks.status = [this](std::string text) { set_status(std::move(text)); };
    callbacks.open_context_menu = [this](Point at) {
      if (on_context_menu) on_context_menu(at);
    };
    callbacks.open_confirm_dialog = [this] {
      if (on_confirm_dialog) on_confirm_dialog();
    };
    callbacks.open_native_confirm_dialog = [this] {
      if (on_native_confirm_dialog) on_native_confirm_dialog();
    };
    callbacks.show_tooltip = [this](const std::string& text, Point anchor) {
      show_tooltip(text, anchor);
    };
    callbacks.hide_tooltip = [this] { hide_tooltip(); };
    auto content = std::make_unique<GalleryContent>(std::move(callbacks));
    content_ = content.get();
    scroll_->set_contents(std::move(content));

    status_bar_ = add_child(std::make_unique<StatusBarView>());
    tooltip_ = add_child(std::make_unique<Tooltip>());
    tooltip_->set_visible(false);
  }

 public:
  void set_status(std::string text) { status_bar_->set_text(std::move(text)); }
  void set_theme_label(std::string label) {
    theme_label_ = std::move(label);
    toolbar_->set_theme_label(theme_label_);
  }
  void focus_initial() { content_->focus_initial(); }
  GalleryContent* content() const { return content_; }
  void set_native_menu_bar(bool native) {
    native_menu_bar_ = native;
    toolbar_->set_native_top_border(native);
  }

  void open_native_confirm(Widget& owner) {
    if (native_dialog_) return;
    native_dialog_ = show_native_confirm(
        owner, "Confirm delete",
        "Delete key session:abc123? This cannot be undone.",
        {.ok_label = "Delete",
         .cancel_label = "Cancel",
         .on_result = [this](bool ok) {
           set_status(ok ? "Native dialog: Delete" : "Native dialog: Cancel");
         }},
        [this] { native_dialog_.reset(); });
  }

  void layout() override {
    hide_tooltip();
    const Size s = size();
    constexpr float kToolbarH = 36.0f;
    constexpr float kStatusH = 25.0f;
    toolbar_->set_bounds({0, 0, s.w, kToolbarH});
    const float body_h = std::max(0.0f, s.h - kToolbarH - kStatusH);
    sidebar_->set_bounds({0, kToolbarH, 222.0f, body_h});
    scroll_->set_bounds({222.0f, kToolbarH, std::max(0.0f, s.w - 222.0f), body_h});
    status_bar_->set_bounds({0, s.h - kStatusH, s.w, kStatusH});
    View::layout();
  }

 private:
  void show_tooltip(const std::string& text, Point root_anchor) {
    if (!tooltip_) return;
    tooltip_->set_text(text);
    const Size ts = tooltip_->preferred_size();
    const Point local = point_from_root(root_anchor);
    const float x = std::clamp(local.x - ts.w * 0.5f, 4.0f,
                               std::max(4.0f, size().w - ts.w - 4.0f));
    const float y = std::clamp(local.y, 4.0f,
                               std::max(4.0f, size().h - ts.h - 4.0f));
    tooltip_->set_bounds({x, y, ts.w, ts.h});
    tooltip_->set_visible(true);
    tooltip_->invalidate();
  }

  void hide_tooltip() {
    if (tooltip_ && tooltip_->visible()) tooltip_->set_visible(false);
  }

  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  ToolbarView* toolbar_ = nullptr;
  SidebarView* sidebar_ = nullptr;
  ScrollView* scroll_ = nullptr;
  GalleryContent* content_ = nullptr;
  StatusBarView* status_bar_ = nullptr;
  Tooltip* tooltip_ = nullptr;
  std::unique_ptr<Widget> native_dialog_;
  bool native_menu_bar_ = false;
  std::string theme_label_ = "Classic-Modern";
};

}  // namespace

int main() {
  Theme::set_override(classic_modern_theme());

  WindowDesc desc;
  desc.title = "KumikoKit Widget Gallery";
  desc.width = 1200;
  desc.height = 960;
  auto widget = Widget::create(desc);
  if (!widget) {
    std::fprintf(stderr, "kumikokit-gallery: failed to create window\n");
    return 1;
  }

  auto shell = std::make_unique<GalleryShell>();
  GalleryShell* shell_raw = shell.get();
  widget->set_contents(std::move(shell));

  bool classic_modern = true;
  std::function<void(bool)> apply_theme;

  auto build_menus = [&classic_modern] {
    Menu file;
    file.title = "File";
    file.add({.id = 1, .label = "New"});
    file.add({.id = 2, .label = "Open"});
    file.add({.id = 4, .label = "Save As..."});
    file.add(MenuItem::make_separator());
    file.add({.id = 3, .label = "Quit", .shortcut = "Ctrl+Q"});
    Menu edit;
    edit.title = "Edit";
    edit.add({.id = 10, .label = "Copy status"});
    edit.add({.id = 11, .label = "Clear status"});
    Menu view;
    view.title = "View";
    view.add({.id = 20, .label = "Classic-Modern theme",
              .checked = classic_modern});
    view.add({.id = 22, .label = "KumikoKit default theme",
              .checked = !classic_modern});
    view.add({.id = 21, .label = "Interactive states", .checked = true});
    Menu widgets;
    widgets.title = "Widgets";
    widgets.add({.id = 30, .label = "Focus first field"});
    widgets.add({.id = 31, .label = "Open overlay confirm dialog..."});
    widgets.add({.id = 32, .label = "Open native confirm dialog..."});
    Menu help;
    help.title = "Help";
    help.add({.id = 40, .label = "About Widget Gallery"});
    return std::vector<Menu>{file, edit, view, widgets, help};
  };

  Widget* w = widget.get();
  auto show_confirm_demo = [w, shell_raw] {
    w->show_confirm(
        "Confirm delete",
        "Delete key session:abc123? This cannot be undone.",
        {.ok_label = "Delete",
         .cancel_label = "Cancel",
         .on_result = [shell_raw](bool ok) {
           shell_raw->set_status(ok ? "Dialog: Delete" : "Dialog: Cancel");
         }});
  };
  shell_raw->on_confirm_dialog = show_confirm_demo;
  shell_raw->on_native_confirm_dialog = [w, shell_raw] {
    shell_raw->open_native_confirm(*w);
  };
  shell_raw->on_context_menu = [w, shell_raw](Point at) {
    Menu context;
    context.add({.id = 101, .label = "New key...", .shortcut = "Ctrl+N"});
    context.add({.id = 102, .label = "Refresh", .shortcut = "F5"});
    context.add(MenuItem::make_separator());
    context.add({.id = 103, .label = "Show hidden", .checked = true});
    context.add({.id = 104, .label = "Copy key", .shortcut = "Ctrl+C"});
    context.add({.id = 105, .label = "Delete key", .shortcut = "Del",
                 .enabled = false});
    w->show_context_menu(context, at, [shell_raw](int id) {
      switch (id) {
        case 101: shell_raw->set_status("Context menu: New key"); break;
        case 102: shell_raw->set_status("Context menu: Refresh"); break;
        case 103: shell_raw->set_status("Context menu: Show hidden toggled"); break;
        case 104: shell_raw->set_status("Context menu: Copy key"); break;
        default: break;
      }
    });
  };

  MenuHandler handler = [w, shell_raw, &apply_theme](int id) {
    switch (id) {
      case 1: shell_raw->set_status("Menu: New"); break;
      case 2: shell_raw->set_status("Menu: Open"); break;
      case 4: shell_raw->save_as(); break;
      case 3: w->close(); break;
      case 10: shell_raw->set_status("Status copied"); break;
      case 11: shell_raw->set_status("Ready at your service"); break;
      case 20: apply_theme(true); break;
      case 22: apply_theme(false); break;
      case 21: shell_raw->set_status("Interactive states enabled"); break;
      case 30: shell_raw->focus_initial(); shell_raw->set_status("Focused first field"); break;
      case 31:
        if (shell_raw->on_confirm_dialog) shell_raw->on_confirm_dialog();
        break;
      case 32:
        if (shell_raw->on_native_confirm_dialog)
          shell_raw->on_native_confirm_dialog();
        break;
      case 40:
        w->show_confirm(
            "KumikoKit Widget Gallery",
            "Classic-modern widget specimen app: restrained "
            "Win2000 bevels, silver chrome and steel "
            "blue accents.",
            {.ok_label = "OK"});
        break;
      default: break;
    }
  };

  apply_theme = [&widget, shell_raw, &classic_modern, &build_menus,
                 &handler](bool classic) {
    if (classic) Theme::set_override(classic_modern_theme());
    else Theme::clear_override();
    classic_modern = classic;
    shell_raw->rebuild();
    widget->set_menu_bar(build_menus(), handler);
    shell_raw->set_theme_label(classic ? "Classic-Modern"
                                        : "KumikoKit default");
    shell_raw->set_status(std::string("Theme: ") +
                          (classic ? "Classic-Modern" : "KumikoKit default"));
    shell_raw->focus_initial();
  };

  widget->set_menu_bar(build_menus(), handler);

  shell_raw->set_native_menu_bar(
      w->window() && w->window()->supports_native_menu_bar());
  widget->show();
  shell_raw->focus_initial();
  return run();
}
