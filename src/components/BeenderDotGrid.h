#pragma once

#include <GfxRenderer.h>

#include <cstdint>

namespace beender {

// Ultra-fast 1-bit dot-grid wallpaper for Portrait 480x800 (zero per-pixel
// clip/rotate/bounds overhead on the hot path).
inline void drawDotGrid(const GfxRenderer& renderer, const int screenW, const int screenH, const int step = 12,
                        const int offset = 6) {
  uint8_t* fb = renderer.getFrameBuffer();
  if (!fb) return;

  const int panelW = renderer.getScreenWidth();
  const int panelH = renderer.getScreenHeight();
  const bool portrait800x480 = (panelW == 480 && panelH == 800 && screenW == 480 && screenH == 800 &&
                                renderer.getOrientation() == GfxRenderer::Portrait);

  if (portrait800x480) {
    // Physical framebuffer is 800x480 (100 bytes/row, MSB first, 0 = black).
    // Portrait(x, y) maps to phyX = y, phyY = 479 - x.
    constexpr int kRowBytes = 800 / 8;
    for (int x = offset; x < 480; x += step) {
      uint8_t* row = fb + static_cast<size_t>(479 - x) * kRowBytes;
      for (int y = offset; y < 800; y += step) {
        row[y >> 3] &= static_cast<uint8_t>(~(0x80u >> (y & 7)));
      }
    }
    return;
  }

  for (int y = offset; y < screenH; y += step) {
    for (int x = offset; x < screenW; x += step) {
      renderer.drawPixel(x, y, true);
    }
  }
}

}  // namespace beender
