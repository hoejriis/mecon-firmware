// A line too long for the screen ends in "..." on one row (DisplayDriver::drawTextEllipsized, src/helpers/ui/GfxTextWidth.h).
// The OLED and e-ink drivers measure text with Adafruit GFX's getTextBounds(), which follows the text-wrap flag: with
// wrap on, its default, a long line was measured as wrapped rows no wider than the screen, so it "fitted", was printed
// whole and wrapped over the next row. FakeGfx models the library's measuring and printing of its built-in 6x8 font
// (Adafruit_GFX.cpp 1.13.0, charBounds() and write()) on a 128 px wide screen.
#include <gtest/gtest.h>
#include <cstring>
#include <string>
#include <vector>
#include "helpers/ui/DisplayDriver.h"
#include "helpers/ui/GfxTextWidth.h"

class FakeGfx {
public:
  explicit FakeGfx(int16_t width) : _width(width) {}
  void setTextWrap(bool w) { wrap = w; }
  bool wrapForTest() const { return wrap; }

  // As Adafruit_GFX::getTextBounds with the built-in font at text size 1.
  void getTextBounds(const char* str, int16_t x, int16_t y, int16_t* x1, int16_t* y1, uint16_t* w, uint16_t* h) {
    int16_t minx = 0x7FFF, miny = 0x7FFF, maxx = -1, maxy = -1;
    *x1 = x; *y1 = y; *w = *h = 0;
    for (const char* p = str; *p; p++) {
      if (*p == '\n') { x = 0; y += 8; continue; }
      if (*p == '\r') continue;
      if (wrap && (x + 6) > _width) { x = 0; y += 8; }
      int16_t x2 = x + 6 - 1, y2 = y + 8 - 1;
      if (x < minx) minx = x;
      if (y < miny) miny = y;
      if (x2 > maxx) maxx = x2;
      if (y2 > maxy) maxy = y2;
      x += 6;
    }
    if (maxx >= minx) { *x1 = minx; *w = maxx - minx + 1; }
    if (maxy >= miny) { *y1 = miny; *h = maxy - miny + 1; }
  }

  // The rows print() covers from column x, as Adafruit_GFX::write wraps (or clips, with wrap off).
  int rowsPrinted(int16_t x, const char* str) const {
    int rows = 1;
    for (const char* p = str; *p; p++) {
      if (*p == '\n') { x = 0; rows++; continue; }
      if (wrap && (x + 6) > _width) { x = 0; rows++; }
      x += 6;
    }
    return rows;
  }

protected:
  int16_t _width;
  bool wrap = true;   // the library's default
};

// A display driver over FakeGfx, as SSD1306Display is over Adafruit_SSD1306.
class FakeOled : public DisplayDriver {
public:
  FakeGfx gfx{128};
  struct Printed { int x; std::string text; int rows; };
  std::vector<Printed> printed;
  int cx = 0;

  FakeOled() : DisplayDriver(128, 64) {}
  bool isOn() override { return true; }
  void turnOn() override {}
  void turnOff() override {}
  void clear() override {}
  void startFrame(ColorVal) override {}
  void setTextSize(int) override {}
  void setColor(ColorVal) override {}
  void setCursor(int x, int) override { cx = x; }
  void print(const char* str) override { printed.push_back({cx, str, gfx.rowsPrinted((int16_t)cx, str)}); }
  void fillRect(int, int, int, int) override {}
  void drawRect(int, int, int, int) override {}
  void drawXbm(int, int, const uint8_t*, int, int) override {}
  uint16_t getTextWidth(const char* str) override { return gfxRowWidth(gfx, str); }
  void endFrame() override {}
};

TEST(DisplayEllipsis, ALineWiderThanTheScreenEndsInAnEllipsisOnOneRow) {
  FakeOled d;
  const char* line = "ExampleNetwork-Upstairs-5GHz-01";   // 31 characters, 186 px at 6 px each
  ASSERT_EQ(strlen(line), 31u);
  d.drawTextEllipsized(0, 0, d.width(), line);
  ASSERT_EQ(d.printed.size(), 1u);
  const std::string& t = d.printed[0].text;
  EXPECT_LE(t.size(), 21u) << t;                           // 21 columns of 6 px on 128 px
  ASSERT_GE(t.size(), 3u);
  EXPECT_EQ(t.substr(t.size() - 3), "...") << t;
  EXPECT_EQ(t, "ExampleNetwork-Ups...");
  EXPECT_EQ(d.printed[0].rows, 1) << t;                    // it does not wrap onto the next row
}

TEST(DisplayEllipsis, ALineThatFitsIsPrintedUnchanged) {
  FakeOled d;
  d.drawTextEllipsized(0, 0, d.width(), "IP: 10.0.0.7");
  ASSERT_EQ(d.printed.size(), 1u);
  EXPECT_EQ(d.printed[0].text, "IP: 10.0.0.7");
  d.printed.clear();
  d.drawTextEllipsized(0, 0, d.width(), "123456789012345678901");   // exactly 21 columns: 126 px
  EXPECT_EQ(d.printed[0].text, "123456789012345678901");
  d.printed.clear();
  d.drawTextEllipsized(0, 0, d.width(), "1234567890123456789012");  // one over
  EXPECT_EQ(d.printed[0].text, "123456789012345678...");
  EXPECT_EQ(d.printed[0].rows, 1);
}

TEST(DisplayEllipsis, MeasuringPutsTheWrapSettingBack) {
  // A caller that prints a long text expecting it to wrap (the message preview's printWordWrap falls back to print)
  // keeps the wrap: measuring turns it off only while it measures.
  FakeOled d;
  EXPECT_EQ(d.getTextWidth("a line much longer than the screen is wide, twice over"), 54 * 6);
  EXPECT_TRUE(d.gfx.wrapForTest());
  d.gfx.setTextWrap(false);
  EXPECT_EQ(d.getTextWidth("abc"), 18);
  EXPECT_FALSE(d.gfx.wrapForTest());
}

// A font whose glyph ink is narrower than its advance (as some GFX fonts are): a string measures less than the room it
// takes before the next character, so the cut text and the ellipsis measured apart add up to less than the two together.
class InkShortDriver : public FakeOled {
public:
  uint16_t getTextWidth(const char* str) override {
    size_t n = strlen(str);
    return n ? (uint16_t)(6 * n - 3) : 0;
  }
};

TEST(DisplayEllipsis, TheCutTextAndItsEllipsisAreMeasuredTogether) {
  InkShortDriver d;
  d.drawTextEllipsized(0, 0, d.width(), "a line that is far too long for the row");
  ASSERT_EQ(d.printed.size(), 1u);
  const std::string& t = d.printed[0].text;
  EXPECT_LE(d.getTextWidth(t.c_str()), (uint16_t)d.width()) << t;
  EXPECT_EQ(t.substr(t.size() - 3), "...") << t;
}

TEST(DisplayEllipsis, ANarrowRowStillGetsTheEllipsis) {
  FakeOled d;
  d.drawTextEllipsized(0, 0, 10, "abcdef");   // not even "..." fits: the ellipsis alone, never a crash or an overrun
  ASSERT_EQ(d.printed.size(), 1u);
  EXPECT_EQ(d.printed[0].text, "...");
}

TEST(DisplayEllipsis, AnOverlongInputIsCutWithoutOverrunningTheBuffer) {
  FakeOled d;
  std::string longest(400, 'x');
  d.drawTextEllipsized(0, 0, d.width(), longest.c_str());
  ASSERT_EQ(d.printed.size(), 1u);
  EXPECT_EQ(d.printed[0].text, std::string(18, 'x') + "...");
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
