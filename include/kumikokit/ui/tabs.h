#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "kumikokit/ui/view.h"

namespace kumiko {

// Tabbed container: a styled tab strip above a framed panel. Each tab
// owns a page view, laid out inside the panel with a small inset; only
// the active page is visible.
class Tabs : public View {
 public:
  Tabs() = default;

  // Adds a page; returns the raw view (owned by Tabs).
  View* add_tab(std::string label, std::unique_ptr<View> content);
  int tab_count() const { return static_cast<int>(tabs_.size()); }
  int selected() const { return selected_; }
  void set_selected(int index);
  void set_on_changed(std::function<void(int)> cb) {
    on_changed_ = std::move(cb);
  }
  const std::string& tab_label(int index) const;
  Rect tab_rect(int index) const;
  Rect panel_rect() const;
  // Page content insets inside the tab panel; defaults 12 and 9.
  void set_page_inset(float inset);
  float page_inset() const { return page_inset_; }
  void set_page_top_offset(float offset);
  float page_top_offset() const { return page_top_offset_; }

  void layout() override;
  void on_paint(Canvas& canvas) override;
  bool on_mouse(const MouseEvent& e) override;

  bool a11y_exposed() const override { return true; }
  a11y::Role a11y_role() const override { return a11y::Role::TabGroup; }
  std::string a11y_name() const override { return "Tabs"; }
  std::string a11y_value() const override {
    return selected_ >= 0 && selected_ < static_cast<int>(tabs_.size())
               ? tabs_[selected_].label
               : std::string{};
  }
  a11y::Action a11y_actions() const override {
    return a11y::Action::Increment | a11y::Action::Decrement;
  }
  bool a11y_perform(a11y::Action action, std::string_view value,
                    double number) override;

 private:
  struct Tab {
    std::string label;
    View* page = nullptr;
  };

  float tab_width(int index) const;

  static constexpr float kDefaultPageInset = 12.0f;
  static constexpr float kDefaultPageTopOffset = 9.0f;
  std::vector<Tab> tabs_;
  int selected_ = 0;
  float page_inset_ = kDefaultPageInset;
  float page_top_offset_ = kDefaultPageTopOffset;
  std::function<void(int)> on_changed_;
};

}  // namespace kumiko
