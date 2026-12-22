#include "image_impl.h"

#include <algorithm>

namespace kumiko {

namespace {

// Converts `src` to PRGB32 if needed; returns false on failure.
bool to_prgb32(BLImage* src) {
  if (src->format() == BL_FORMAT_PRGB32) return true;
  BLImage prgb;
  if (prgb.create(src->width(), src->height(), BL_FORMAT_PRGB32) !=
      BL_SUCCESS)
    return false;
  BLContext ctx(prgb);
  // A created image may reuse a freed buffer, so the conversion has to
  // replace every pixel instead of compositing onto whatever was there.
  ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
  ctx.blit_image(BLPoint(0, 0), *src);
  ctx.end();
  *src = std::move(prgb);
  return true;
}

}  // namespace

Image::Image() : impl_(new Impl()) {}
Image::~Image() { delete impl_; }

std::shared_ptr<Image> Image::decode(const void* bytes, size_t size) {
  auto img = std::shared_ptr<Image>(new Image());
  if (img->impl_->image.read_from_data(bytes, size) != BL_SUCCESS)
    return nullptr;
  if (!to_prgb32(&img->impl_->image)) return nullptr;
  return img;
}

std::shared_ptr<Image> Image::decode_file(const char* path) {
  auto img = std::shared_ptr<Image>(new Image());
  if (img->impl_->image.read_from_file(path) != BL_SUCCESS) return nullptr;
  if (!to_prgb32(&img->impl_->image)) return nullptr;
  return img;
}

std::shared_ptr<Image> Image::from_rgba(const uint8_t* rgba, int width,
                                        int height, int row_stride) {
  if (!rgba || width <= 0 || height <= 0) return nullptr;
  if (row_stride == 0) row_stride = width * 4;
  if (row_stride < width * 4) return nullptr;
  auto img = std::shared_ptr<Image>(new Image());
  if (img->impl_->image.create(width, height, BL_FORMAT_PRGB32) !=
      BL_SUCCESS)
    return nullptr;
  BLImageData data;
  if (bl_image_get_data(&img->impl_->image, &data) != BL_SUCCESS)
    return nullptr;
  for (int y = 0; y < height; ++y) {
    const uint8_t* src = rgba + static_cast<size_t>(y) * row_stride;
    uint8_t* dst = static_cast<uint8_t*>(data.pixel_data) +
                   static_cast<size_t>(y) * data.stride;
    for (int x = 0; x < width; ++x) {
      const uint32_t r = src[x * 4 + 0];
      const uint32_t g = src[x * 4 + 1];
      const uint32_t b = src[x * 4 + 2];
      const uint32_t a = src[x * 4 + 3];
      dst[x * 4 + 0] = static_cast<uint8_t>((b * a + 127) / 255);
      dst[x * 4 + 1] = static_cast<uint8_t>((g * a + 127) / 255);
      dst[x * 4 + 2] = static_cast<uint8_t>((r * a + 127) / 255);
      dst[x * 4 + 3] = static_cast<uint8_t>(a);
    }
  }
  return img;
}

Size Image::size() const {
  return Size{static_cast<float>(impl_->image.width()),
              static_cast<float>(impl_->image.height())};
}

bool Image::empty() const { return impl_->image.width() == 0; }

std::vector<uint8_t> Image::rgba() const {
  const int width = impl_->image.width();
  const int height = impl_->image.height();
  std::vector<uint8_t> out;
  if (width <= 0 || height <= 0) return out;
  out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
  BLImageData data;
  if (bl_image_get_data(&impl_->image, &data) != BL_SUCCESS) return {};

  for (int y = 0; y < height; ++y) {
    const uint8_t* src = static_cast<const uint8_t*>(data.pixel_data) +
                         static_cast<size_t>(y) * data.stride;
    uint8_t* dst = out.data() +
                   static_cast<size_t>(y) * static_cast<size_t>(width) * 4;
    for (int x = 0; x < width; ++x) {
      const uint32_t b = src[x * 4 + 0];
      const uint32_t g = src[x * 4 + 1];
      const uint32_t r = src[x * 4 + 2];
      const uint32_t a = src[x * 4 + 3];
      auto straight = [a](uint32_t c) -> uint8_t {
        if (!a) return 0;
        return static_cast<uint8_t>(
            std::min<uint32_t>(255, (c * 255 + a / 2) / a));
      };
      dst[x * 4 + 0] = straight(r);
      dst[x * 4 + 1] = straight(g);
      dst[x * 4 + 2] = straight(b);
      dst[x * 4 + 3] = static_cast<uint8_t>(a);
    }
  }
  return out;
}

}  // namespace kumiko
