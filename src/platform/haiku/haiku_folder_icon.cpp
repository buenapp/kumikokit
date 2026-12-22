#include <Bitmap.h>
#include <Entry.h>
#include <NodeInfo.h>

#include <cstdint>
#include <vector>

#include "kumikokit/image.h"
#include "../folder_icon.h"

namespace kumiko::platform {

std::shared_ptr<Image> load_folder_icon(int pixel_size, bool expanded) {
  (void)expanded;
  if (pixel_size <= 0 || pixel_size > 32) return nullptr;
  const icon_size size = pixel_size <= 16 ? B_MINI_ICON : B_LARGE_ICON;
  const int dimension = static_cast<int>(size);
  entry_ref ref;
  if (get_ref_for_path("/boot/home", &ref) != B_OK &&
      get_ref_for_path("/boot/system", &ref) != B_OK)
    return nullptr;
  BBitmap bitmap(BRect(0, 0, dimension - 1, dimension - 1),
                 B_BITMAP_NO_SERVER_LINK, B_RGBA32);
  if (!bitmap.IsValid() || !bitmap.Bits()) return nullptr;
  if (BNodeInfo::GetTrackerIcon(&ref, &bitmap, size) != B_OK) return nullptr;
  const uint8_t* source = static_cast<const uint8_t*>(bitmap.Bits());
  const int stride = bitmap.BytesPerRow();
  std::vector<uint8_t> rgba(static_cast<size_t>(dimension) *
                            static_cast<size_t>(dimension) * 4);
  for (int y = 0; y < dimension; ++y) {
    const uint32_t* row =
        reinterpret_cast<const uint32_t*>(source + y * stride);
    for (int x = 0; x < dimension; ++x) {
      const uint32_t pixel = row[x];
      uint8_t* dst = rgba.data() +
                     (static_cast<size_t>(y) * dimension + x) * 4;
      dst[0] = static_cast<uint8_t>((pixel >> 16) & 0xFF);
      dst[1] = static_cast<uint8_t>((pixel >> 8) & 0xFF);
      dst[2] = static_cast<uint8_t>(pixel & 0xFF);
      dst[3] = static_cast<uint8_t>((pixel >> 24) & 0xFF);
    }
  }
  return Image::from_rgba(rgba.data(), dimension, dimension);
}

}  // namespace kumiko::platform
