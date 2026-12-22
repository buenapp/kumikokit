// Kumiko Kit Win32 clipboard: text via CF_UNICODETEXT. The clipboard is
// opened against the current task (nullptr hwnd); OLE IDataObject takes
// over when rich flavors / drag&drop land.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "kumikokit/clipboard.h"

namespace kumiko {
namespace {

class Win32Clipboard final : public Clipboard {
 public:
  void set_text(std::string_view utf8) override {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                                   static_cast<int>(utf8.size()), nullptr, 0);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (wlen + 1) * sizeof(wchar_t));
    if (mem) {
      void* dst = GlobalLock(mem);
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(),
                          static_cast<int>(utf8.size()),
                          static_cast<wchar_t*>(dst), wlen);
      static_cast<wchar_t*>(dst)[wlen] = 0;
      GlobalUnlock(mem);
      if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    CloseClipboard();
  }

  std::string get_text() override {
    std::string out;
    if (!OpenClipboard(nullptr)) return out;
    HGLOBAL mem = GetClipboardData(CF_UNICODETEXT);
    if (mem) {
      const wchar_t* src = static_cast<const wchar_t*>(GlobalLock(mem));
      if (src) {
        int len = WideCharToMultiByte(CP_UTF8, 0, src, -1, nullptr, 0,
                                      nullptr, nullptr);
        if (len > 1) {
          out.resize(len - 1);
          WideCharToMultiByte(CP_UTF8, 0, src, -1, out.data(), len, nullptr,
                              nullptr);
        }
        GlobalUnlock(mem);
      }
    }
    CloseClipboard();
    return out;
  }

  bool has_text() override {
    return IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
  }
};

}  // namespace

Clipboard& Clipboard::instance() {
  static Win32Clipboard clipboard;
  return clipboard;
}

}  // namespace kumiko
