#pragma once

#include <stdint.h>

// The width of one row of text on an Adafruit GFX display, whatever its text-wrap setting.
//
// Adafruit GFX's getTextBounds() follows the wrap flag (Adafruit_GFX.cpp, charBounds(): `if (wrap && ...) > _width`
// moves the next character to a new line). With wrap on, the library's default, a line wider than the screen is
// measured as several wrapped rows, each no wider than the screen, so DisplayDriver::drawTextEllipsized() took it to
// fit, printed it whole, and the tail wrapped over the next row. Here the width is measured with wrap off, and the
// flag is put back as it was, so a caller that prints a long text expecting it to wrap still gets the wrap.
//
// The library has a setter for the flag but no getter (Adafruit GFX 1.13.0), and the flag is a protected member. A
// class derived from the display type may name it, and a pointer to it then reads it on any object of that type.
// G is the GFX display type (Adafruit_SSD1306, Adafruit_SH1106G, ...); the native tests pass a model of the library.
template <class G>
struct GfxWrapFlag : G {
  static bool& of(G& gfx) { return gfx.*(&GfxWrapFlag::wrap); }
};

template <class G>
uint16_t gfxRowWidth(G& gfx, const char* str) {
  bool& wrap = GfxWrapFlag<G>::of(gfx);
  const bool was = wrap;
  wrap = false;   // measure one row (issue #696)
  int16_t x1, y1;
  uint16_t w, h;
  gfx.getTextBounds(str, 0, 0, &x1, &y1, &w, &h);
  wrap = was;
  return w;
}
