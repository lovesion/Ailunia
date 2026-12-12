#include "render/codecs/codecs.h"
#include "render/codecs/svg_rasterizer.h"
#include "tests/test_check.h"

#include <cstdio>
#include <print>
#include <string>

int main() {
  // A 1x1 PNG deliberately declared as image/jpeg. The loader should trust the
  // decoded bytes, not the data URI media type.
  const std::string mismatchedDataUri =
      "data:image/jpeg;base64,"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+/p9sAAAAASUVORK5CYII=";

  auto image = codecs::loadImageFile(mismatchedDataUri);
  if (!image) {
    std::println(stderr, "load error: {}", image.error());
  }
  TEST_CHECK(image.has_value());
  TEST_CHECK(image->width == 1);
  TEST_CHECK(image->height == 1);
  TEST_CHECK(image->rgba.size() == 4);

  const std::string pngDeclaredJpegDataUri =
      "data:image/png;base64,"
      "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgICAgMCAgIDAwMDBAYEBAQEBAgGBgUGCQgKCgkICQkKDA8MCgsOCwkJDRENDg8Q"
      "EBEQCgwSExIQEw8QEBD/wAALCAABAAEBAREA/8QAFAABAAAAAAAAAAAAAAAAAAAACf/EABQQAQAAAAAAAAAAAAAAAAAAAAD/2gAIAQ"
      "EAAD8AVN//2Q==";

  image = codecs::loadImageFile(pngDeclaredJpegDataUri);
  if (!image) {
    std::println(stderr, "load error: {}", image.error());
  }
  TEST_CHECK(image.has_value());
  TEST_CHECK(image->width == 1);
  TEST_CHECK(image->height == 1);
  TEST_CHECK(image->rgba.size() == 4);

  image = codecs::loadImageFile("data:image/png;base64,not_base64!");
  TEST_CHECK(!image);
  const bool mentionsBase64 = image.error().contains("base64");
  TEST_CHECK(mentionsBase64);

  image = codecs::loadImageFile("data:image/png;base64");
  TEST_CHECK(!image);
  const bool mentionsSeparator = image.error().contains("separator");
  TEST_CHECK(mentionsSeparator);

  // First use after bitmap decoding. A bad input must not poison the
  // library binding or carry a stylesheet into a later rasterization.
  const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 4">)"
                          R"(<rect width="8" height="4" fill="#ff0000"/></svg>)";
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t*>(svg.data()), svg.size());
  TEST_CHECK(!codecs::rasterizeSvg(bytes.first(4), 16, {}));
  auto styled = codecs::rasterizeSvg(bytes, 16, "rect { fill: #00ff00 !important; }");
  TEST_CHECK(styled && styled->width == 16 && styled->height == 8);
  TEST_CHECK(styled->rgba.size() == 16 * 8 * 4);
  TEST_CHECK(styled->rgba[0] == 0 && styled->rgba[1] == 255 && styled->rgba[2] == 0 && styled->rgba[3] == 255);
  auto plain = codecs::rasterizeSvg(bytes, 8, {});
  TEST_CHECK(plain && plain->width == 8 && plain->height == 4);
  TEST_CHECK(plain->rgba[0] == 255 && plain->rgba[1] == 0 && plain->rgba[2] == 0 && plain->rgba[3] == 255);

  return 0;
}
