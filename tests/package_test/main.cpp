#include <cstdio>

#include "kumikokit/theme.h"

int main() {
  const kumiko::ThemeColors palette = kumiko::classic_modern_theme();
  std::printf("package test ok %u\n",
              static_cast<unsigned>(palette.text.r));
  return palette.text.a == 0 ? 1 : 0;
}
