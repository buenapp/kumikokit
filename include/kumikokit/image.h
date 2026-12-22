#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "kumikokit/geometry.h"

namespace kumiko {

// A decoded raster image (PNG/JPEG/... via Blend2D's built-in codecs).
// Immutable once decoded; share freely between views. Decoding happens
// on the calling thread — decode on a worker and hand over with
// post_to_ui when the bytes come from the network.
class Image {
 public:
  // Decodes `bytes` (any codec Blend2D supports: PNG, JPEG, BMP, ...).
  // Returns nullptr on undecodable input.
  static std::shared_ptr<Image> decode(const void* bytes, size_t size);
  static std::shared_ptr<Image> decode_file(const char* path);

  // Wraps straight-alpha RGBA pixels (row-major, top-to-bottom) in an
  // immutable image. `row_stride` is bytes per row; 0 means width * 4.
  // Returns nullptr on invalid dimensions or stride.
  static std::shared_ptr<Image> from_rgba(const uint8_t* rgba, int width,
                                          int height, int row_stride = 0);

  ~Image();

  Size size() const;
  bool empty() const;

  // Copies pixels as straight-alpha RGBA, row-major top-to-bottom. Useful
  // for handing decoded artwork to platform APIs (window icons, tray).
  std::vector<uint8_t> rgba() const;

  Image(const Image&) = delete;
  Image& operator=(const Image&) = delete;

 private:
  Image();
  struct Impl;
  Impl* impl_;  // owned; opaque to keep Blend2D out of the public header

  friend class Blend2DCanvas;
  friend class D2DCanvas;
  friend class CGCanvas;
  friend class HaikuCanvas;
};

}  // namespace kumiko
