#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <vector>

#include "kumikokit/image.h"
#include "../folder_icon.h"

namespace kumiko::platform {

namespace {

std::shared_ptr<Image> icon_to_image(HICON icon) {
  if (!icon) return nullptr;
  ICONINFO info{};
  if (!GetIconInfo(icon, &info)) return nullptr;
  auto cleanup = [&] {
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
  };
  if (!info.hbmColor) {
    cleanup();
    return nullptr;
  }
  BITMAP bitmap{};
  if (!GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap) ||
      bitmap.bmWidth <= 0 || bitmap.bmHeight <= 0) {
    cleanup();
    return nullptr;
  }
  const int width = bitmap.bmWidth;
  const int height = bitmap.bmHeight;
  BITMAPINFO bmi{};
  bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bmi.bmiHeader.biWidth = width;
  bmi.bmiHeader.biHeight = -height;  // top-down rows
  bmi.bmiHeader.biPlanes = 1;
  bmi.bmiHeader.biBitCount = 32;
  bmi.bmiHeader.biCompression = BI_RGB;
  std::vector<uint8_t> bgra(
      static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  HDC dc = GetDC(nullptr);
  const int lines = dc ? GetDIBits(dc, info.hbmColor, 0, height, bgra.data(),
                                   &bmi, DIB_RGB_COLORS)
                       : 0;
  if (dc) ReleaseDC(nullptr, dc);
  cleanup();
  if (lines <= 0) return nullptr;

  bool has_alpha = false;
  for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
    if (bgra[i + 3] != 0) {
      has_alpha = true;
      break;
    }
  }
  std::vector<uint8_t> rgba(bgra.size());
  for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
    rgba[i + 0] = bgra[i + 2];
    rgba[i + 1] = bgra[i + 1];
    rgba[i + 2] = bgra[i + 0];
    rgba[i + 3] = has_alpha ? bgra[i + 3] : 255;
  }
  return Image::from_rgba(rgba.data(), width, height);
}

}  // namespace

std::shared_ptr<Image> load_folder_icon(int pixel_size, bool expanded) {
  if (pixel_size <= 0) return nullptr;
  UINT base = SHGFI_ICON | SHGFI_USEFILEATTRIBUTES;
  if (expanded) base |= SHGFI_OPENICON;
  base |= (pixel_size <= 16) ? SHGFI_SMALLICON : SHGFI_LARGEICON;

  SHFILEINFOW info{};
  if (!SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &info,
                      sizeof(info), base) ||
      !info.hIcon) {
    if (expanded) {
      base &= ~SHGFI_OPENICON;
      info = {};
      if (!SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &info,
                          sizeof(info), base) ||
          !info.hIcon)
        return nullptr;
    } else {
      return nullptr;
    }
  }
  std::shared_ptr<Image> image = icon_to_image(info.hIcon);
  DestroyIcon(info.hIcon);
  return image;
}

}  // namespace kumiko::platform
