// Kumiko Kit Win32 menu surface: builds an HMENU from the menu model.
// Kept apart from the backend so embedders can link this object alone —
// no raster, IME, or a11y dependencies.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <string>
#include <string_view>
#include <vector>

#include "kumikokit/embed.h"

namespace kumiko {
namespace {

std::wstring wide_of(std::string_view u) {
  if (u.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(),
                                    nullptr, 0);
  std::wstring out(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, u.data(), (int)u.size(), out.data(), n);
  return out;
}

// Recursively appends the menu model to an HMENU. Item ids are passed
// through verbatim; the WM_COMMAND handler dispatches them.
void append_menu_items(HMENU hmenu, const std::vector<MenuItem>& items) {
  for (const MenuItem& item : items) {
    if (item.separator) {
      AppendMenuW(hmenu, MF_SEPARATOR, 0, nullptr);
      continue;
    }
    UINT flags = MF_STRING;
    if (!item.enabled) flags |= MF_GRAYED;
    if (item.checked) flags |= MF_CHECKED;
    std::wstring label = wide_of(item.label);
    if (!item.shortcut.empty()) label += L"\t" + wide_of(item.shortcut);
    if (!item.submenu.empty()) {
      HMENU sub = CreatePopupMenu();
      append_menu_items(sub, item.submenu);
      AppendMenuW(hmenu, MF_POPUP | flags,
                  reinterpret_cast<UINT_PTR>(sub), label.c_str());
    } else {
      AppendMenuW(hmenu, flags, static_cast<UINT_PTR>(item.id),
                  label.c_str());
    }
  }
}

}  // namespace

void* platform::win32::create_menu_bar(const std::vector<Menu>& menus) {
  HMENU bar = CreateMenu();
  for (const Menu& menu : menus) {
    HMENU sub = CreatePopupMenu();
    append_menu_items(sub, menu.items);
    AppendMenuW(bar, MF_POPUP, reinterpret_cast<UINT_PTR>(sub),
                wide_of(menu.title).c_str());
  }
  return bar;
}

void* platform::win32::create_popup_menu(const Menu& menu) {
  HMENU popup = CreatePopupMenu();
  append_menu_items(popup, menu.items);
  return popup;
}

void platform::win32::destroy_menu_bar(void* menu_bar) {
  if (menu_bar) DestroyMenu(static_cast<HMENU>(menu_bar));
}

}  // namespace kumiko
