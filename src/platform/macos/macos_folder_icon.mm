#import <Cocoa/Cocoa.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <algorithm>
#include <vector>

#include "kumikokit/image.h"
#include "../folder_icon.h"

namespace kumiko::platform {

std::shared_ptr<Image> load_folder_icon(int pixel_size, bool expanded) {
  (void)expanded;
  if (pixel_size <= 0) return nullptr;
  @autoreleasepool {
    NSImage* icon = nil;
    if (@available(macOS 11.0, *)) {
      icon = [[NSWorkspace sharedWorkspace] iconForContentType:UTTypeFolder];
    }
    if (!icon) {
      icon = [[NSWorkspace sharedWorkspace]
          iconForFileType:NSFileTypeDirectory];
    }
    if (!icon) return nullptr;
    CGImageRef cg = [icon CGImageForProposedRect:NULL context:nil hints:nil];
    if (!cg) return nullptr;
    std::vector<uint8_t> pixels(
        static_cast<size_t>(pixel_size) * static_cast<size_t>(pixel_size) * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    if (!space) return nullptr;
    CGContextRef context = CGBitmapContextCreate(
        pixels.data(), pixel_size, pixel_size, 8, pixel_size * 4, space,
        kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(space);
    if (!context) return nullptr;
    CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
    CGContextDrawImage(context,
                       CGRectMake(0, 0, pixel_size, pixel_size), cg);
    CGContextRelease(context);
    std::vector<uint8_t> rgba(pixels.size());
    for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
      const uint32_t r = pixels[i + 0];
      const uint32_t g = pixels[i + 1];
      const uint32_t b = pixels[i + 2];
      const uint32_t a = pixels[i + 3];
      auto straight = [a](uint32_t c) -> uint8_t {
        if (!a) return 0;
        return static_cast<uint8_t>(
            std::min<uint32_t>(255, (c * 255 + a / 2) / a));
      };
      rgba[i + 0] = straight(r);
      rgba[i + 1] = straight(g);
      rgba[i + 2] = straight(b);
      rgba[i + 3] = static_cast<uint8_t>(a);
    }
    return Image::from_rgba(rgba.data(), pixel_size, pixel_size);
  }
}

}  // namespace kumiko::platform
