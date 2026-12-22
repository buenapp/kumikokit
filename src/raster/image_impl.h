#pragma once

// Shared between image.cpp and blend2d_canvas.cpp; not installed.

#include <blend2d/blend2d.h>

#include "kumikokit/image.h"

namespace kumiko {

struct Image::Impl {
  BLImage image;  // always BL_FORMAT_PRGB32
};

}  // namespace kumiko
