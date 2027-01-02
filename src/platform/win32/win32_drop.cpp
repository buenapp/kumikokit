// Win32 drag-and-drop data helpers: CF_HDROP and CF_UNICODETEXT in global
// memory, independent of any window or shell target.

#include "win32_drop.h"

#include <shellapi.h>
#include <shlobj.h>

#include <climits>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "../../core/drop_utils.h"

namespace kumiko::win32_drop {
namespace {

std::string utf8_from_wide(const wchar_t* text, size_t length) {
  if (!text || length == 0 || length > static_cast<size_t>(INT_MAX))
    return {};
  const int count = WideCharToMultiByte(
      CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr,
      nullptr);
  if (count <= 0) return {};
  std::string out(static_cast<size_t>(count), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(),
                      count, nullptr, nullptr);
  return out;
}

std::string utf8_from_ansi(const char* text, size_t length) {
  if (!text || length == 0 || length > static_cast<size_t>(INT_MAX))
    return {};
  const int wide_count = MultiByteToWideChar(
      CP_ACP, 0, text, static_cast<int>(length), nullptr, 0);
  if (wide_count <= 0) return {};
  std::wstring wide(static_cast<size_t>(wide_count), L'\0');
  MultiByteToWideChar(CP_ACP, 0, text, static_cast<int>(length), wide.data(),
                      wide_count);
  return utf8_from_wide(wide.data(), wide.size());
}

}  // namespace

std::vector<std::string> files_from_hdrop(HGLOBAL block) {
  std::vector<std::string> files;
  if (!block) return files;
  const SIZE_T size = GlobalSize(block);
  if (size < sizeof(DROPFILES) || size > drop_detail::kMaxDropBytes)
    return files;
  const void* raw = GlobalLock(block);
  if (!raw) return files;
  const auto* bytes = static_cast<const unsigned char*>(raw);
  DROPFILES header{};
  std::memcpy(&header, bytes, sizeof(header));
  if (header.pFiles < sizeof(DROPFILES) || header.pFiles >= size) {
    GlobalUnlock(block);
    return files;
  }
  const size_t offset = header.pFiles;
  if (header.fWide) {
    if (size - offset >= sizeof(wchar_t)) {
      const size_t max_chars = (size - offset) / sizeof(wchar_t);
      const wchar_t* names =
          reinterpret_cast<const wchar_t*>(bytes + offset);
      size_t index = 0;
      while (index < max_chars) {
        size_t end = index;
        while (end < max_chars && names[end] != L'\0') ++end;
        if (end == index) break;
        std::string path = utf8_from_wide(names + index, end - index);
        if (!path.empty()) files.push_back(std::move(path));
        if (end >= max_chars) break;
        index = end + 1;
      }
    }
  } else {
    const size_t max_chars = size - offset;
    const char* names = reinterpret_cast<const char*>(bytes + offset);
    size_t index = 0;
    while (index < max_chars) {
      size_t end = index;
      while (end < max_chars && names[end] != '\0') ++end;
      if (end == index) break;
      std::string path = utf8_from_ansi(names + index, end - index);
      if (!path.empty()) files.push_back(std::move(path));
      if (end >= max_chars) break;
      index = end + 1;
    }
  }
  GlobalUnlock(block);
  return files;
}

bool text_from_hglobal(HGLOBAL block, std::string& out) {
  if (!block) return false;
  const SIZE_T size = GlobalSize(block);
  if (size < sizeof(wchar_t) || size > drop_detail::kMaxDropBytes)
    return false;
  const auto* text = static_cast<const wchar_t*>(GlobalLock(block));
  if (!text) return false;
  const size_t max_chars = size / sizeof(wchar_t);
  size_t length = 0;
  while (length < max_chars && text[length] != L'\0') ++length;
  const std::string utf8 = utf8_from_wide(text, length);
  GlobalUnlock(block);
  if (length > 0 && utf8.empty()) return false;
  return drop_detail::decode_text_drop(utf8, out);
}

}  // namespace kumiko::win32_drop
