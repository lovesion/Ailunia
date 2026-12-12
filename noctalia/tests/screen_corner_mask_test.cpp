#include "shell/render/screen_corner_node.h"
#include "tests/test_check.h"

#include <array>
#include <cstdint>

int main() {
  using enum ScreenCornerPosition;

  // Fixed samples of the original 4x4 logical alpha ramp. The other
  // three corners must mirror it, with zero RGB even in transparent texels.
  constexpr std::array<std::uint32_t, 16> alpha{
      174, 34, 0, 0,
       34,  0, 0, 0,
        0,  0, 0, 0,
        0,  0, 0, 0,
  };
  for (const auto position : {TopLeft, TopRight, BottomRight, BottomLeft}) {
    std::array<std::uint32_t, 16> pixels;
    pixels.fill(0xFFFFFFFFU);
    paintScreenCornerMask(pixels, 4, 4, 4, 1.0F, position);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
      const auto x = (position == TopRight || position == BottomRight) ? 3 - i % 4 : i % 4;
      const auto y = (position == BottomLeft || position == BottomRight) ? 3 - i / 4 : i / 4;
      TEST_CHECK(pixels[i] == (alpha[y * 4 + x] << 24U));
    }
  }

  std::array<std::uint32_t, 64> doubled{};
  paintScreenCornerMask(doubled, 8, 4, 4, 2.0F, TopLeft);
  TEST_CHECK((doubled[1] >> 24U) == 139U);
  TEST_CHECK((doubled[9] >> 24U) == 111U);

  // 5 * 1.25 occupies 6.25 of 7 pixels. Sample at the exact output scale
  // to avoid fitting the mask to the rounded buffer width.
  std::array<std::uint32_t, 49> fractional{};
  paintScreenCornerMask(fractional, 7, 5, 5, 1.25F, TopLeft);
  TEST_CHECK((fractional[1] >> 24U) == 127U);
  TEST_CHECK((fractional[8] >> 24U) == 56U);
  paintScreenCornerMask(fractional, 7, 5, 5, 1.25F, TopRight);
  TEST_CHECK((fractional[5] >> 24U) == 210U);
  TEST_CHECK((fractional[6] >> 24U) == 224U);
  return 0;
}
