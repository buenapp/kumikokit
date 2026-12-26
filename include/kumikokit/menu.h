#pragma once

#include <functional>
#include <string>
#include <vector>

namespace kumiko {

// Platform-neutral menu description. The same model feeds the native
// menu bars (win32 HMENU, Cocoa NSMenu, Haiku BMenuBar) and the
// owner-drawn bar/popups used on X11/Wayland and for context menus.
struct MenuItem {
  int id = 0;  // app-defined command id dispatched to the MenuHandler
  std::string label;
  std::string shortcut;  // display hint only ("Ctrl+Q"); keys stay app-side
  bool enabled = true;
  // Checked state. MenuItem has no separate checkable flag, so false cannot
  // distinguish an unchecked checkable item from a plain item.
  bool checked = false;
  bool separator = false;
  std::vector<MenuItem> submenu;

  static MenuItem make_separator() {
    MenuItem item;
    item.separator = true;
    return item;
  }
};

struct Menu {
  std::string title;  // bar entry name ("File"); unused for context menus
  std::vector<MenuItem> items;

  Menu& add(MenuItem item) {
    items.push_back(std::move(item));
    return *this;
  }
};

// Called with the id of the chosen item. Dispatched synchronously on the
// UI thread (native: WM_COMMAND / NSMenuItem action / BMessage).
using MenuHandler = std::function<void(int id)>;

}  // namespace kumiko
