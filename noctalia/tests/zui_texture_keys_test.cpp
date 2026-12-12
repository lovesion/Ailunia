#include "render/backend/zui_texture_manager.h"
#include "tests/test_check.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace {
  void checkAtlasEdges() {
    // Two passes on the long axis. At the right edge both passes must
    // duplicate the last column. The last row is repeated on the first pass.
    constexpr int w = 2049, h = 3;
    std::vector<std::uint8_t> src(w * h * 4, 255);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        src[(y * w + x) * 4] = x == w - 1 ? 127 : static_cast<std::uint8_t>(x % 4);
        src[(y * w + x) * 4 + 1] = static_cast<std::uint8_t>(y * 4);
      }
    }
    const auto backup = ZuiTextureManager::prepareOpaque(src, w, h);
    TEST_CHECK(backup && backup->width == 513 && backup->height == 1 && !backup->packed);
    TEST_CHECK(backup->data.size() == 513 * 4 && src.size() == w * h * 4 && src[0] == 0);
    ZuiTextureManager manager;
    auto texture = manager.loadOpaque(*backup);
    const auto replay = manager.picture(texture.id, rgba(1, 1, 1, 1));
    manager.unload(texture);
    std::vector<std::uint8_t> scratch;
    TEST_CHECK(replay);
    const auto* data = replay->rgbaPixels(scratch);
    TEST_CHECK(data && data[0] == 2 && data[1] == 5 && data[3] == 255);
    TEST_CHECK(data[512 * 4] == 127 && data[512 * 4 + 1] == 5);

    std::vector<std::uint8_t> column(1025 * 4, 255);
    column[1024 * 4] = 33;
    const auto narrow = ZuiTextureManager::prepareOpaque(column, 1, 1025);
    TEST_CHECK(narrow && narrow->width == 1 && narrow->height == 513 && narrow->data[512 * 4] == 33);
    column.resize(1024 * 4);
    TEST_CHECK(!ZuiTextureManager::prepareOpaque(column, 1, 1024));
    TEST_CHECK(!ZuiTextureManager::prepareOpaque(column, 1, 1025));
  }

  void checkTint() {
    ZuiTextureManager manager;
    const std::uint8_t red[]{255, 0, 0, 128};
    auto image = manager.loadFromRgba(red, 1, 1);
    const auto white = rgba(1, 1, 1, 1);
    const auto green = rgba(0, 1, 0, 1);
    const auto plain = manager.picture(image.id, white);
    const auto alpha = manager.picture(image.id, green, ZuiTint::AlphaMask);
    const auto luminance = manager.picture(image.id, green, ZuiTint::LuminanceMask);
    const auto grey = manager.picture(image.id, white, ZuiTint::Multiply, 0);
    TEST_CHECK(plain && alpha && luminance && grey);
    TEST_CHECK(plain->source == alpha->source && plain->source == grey->source);
    TEST_CHECK(plain->key != grey->key && alpha->key != luminance->key);
    std::vector<std::uint8_t> scratch;
    auto check = [&](const ZuiPicture& picture, std::array<std::uint8_t, 4> expected) {
      const auto* bytes = picture.rgbaPixels(scratch);
      TEST_CHECK(bytes && std::equal(expected.begin(), expected.end(), bytes));
    };
    check(*alpha, {0, 128, 0, 128});
    check(*luminance, {0, 38, 0, 38});
    check(*grey, {27, 27, 27, 128});
    const std::uint8_t mask[]{128};
    auto glyph = manager.loadFromPixels(mask, 1, 1, TextureDataFormat::Alpha);
    check(*manager.picture(glyph.id, rgba(0, 1, 1, 0.5F)), {0, 64, 64, 64});

    // Changing and unloading the slot must not change a recorded layer's source.
    const std::uint8_t blue[]{0, 0, 255, 255};
    TEST_CHECK(manager.updateSubImage(image, blue, 0, 0, 1, 1, TextureDataFormat::Rgba));
    check(*manager.picture(image.id, white), {0, 0, 255, 255});
    manager.unload(image);
    check(*plain, {128, 0, 0, 128});
  }
}

int main(int argc, char** argv) {
  checkTint();
  checkAtlasEdges();
  ZuiTextureManager shell;
  ZuiTextureManager wallpaper;
  const std::uint8_t red[]{255, 0, 0, 255};
  const std::uint8_t blue[]{0, 0, 255, 255};
  const Color white = rgba(1, 1, 1, 1);
  auto original = shell.loadFromRgba(red, 1, 1);
  auto other = wallpaper.loadFromRgba(blue, 1, 1);
  const auto key = shell.picture(original.id, white)->key;
  TEST_CHECK(original.id == other.id);
  TEST_CHECK(key != wallpaper.picture(other.id, white)->key);
  TEST_CHECK(key == shell.picture(original.id, white)->key);

  TEST_CHECK(shell.updateSubImage(original, blue, 0, 0, 1, 1, TextureDataFormat::Rgba));
  const auto updated = shell.picture(original.id, white)->key;
  TEST_CHECK(updated != key);
  const auto slot = original.id;
  shell.unload(original);
  auto replacement = shell.loadFromRgba(red, 1, 1);
  TEST_CHECK(replacement.id == slot);
  TEST_CHECK(shell.picture(replacement.id, white)->key != updated);

  constexpr int side = 512;
  TEST_CHECK(!ZuiTextureManager::prepareOpaque(red, 1, 1));
  std::vector<std::uint8_t> source(side * side * 4, 255);
  for (std::size_t i = 0; i < source.size(); i += 4) {
    source[i] = static_cast<std::uint8_t>((i / 4) % 251);
    source[i + 1] = 73;
  }
  const auto backup = ZuiTextureManager::prepareOpaque(source, side, side);
  if (!backup) {
    TEST_CHECK(argc == 1 || std::string_view(argv[1]) != "--require-packed");
    return 0;
  }
  TEST_CHECK(backup->packed);
  const auto& packed = backup->data;
  auto loaded = shell.loadOpaque(*backup);
  const auto picture = shell.picture(loaded.id, white);
  TEST_CHECK(picture && picture->source->packed && picture->source->data.size() == packed.size());
  for (int replay = 0; replay < 2; ++replay) {
    std::vector<std::uint8_t> restored;
    const auto* rgbaBytes = picture->rgbaPixels(restored);
    TEST_CHECK(rgbaBytes == restored.data() && restored == source);
  }
  const auto tinted = shell.picture(loaded.id, rgba(1, 0, 0, 1));
  TEST_CHECK(tinted && tinted->source == picture->source);
  std::vector<std::uint8_t> scratch;
  const auto* pixels = tinted->rgbaPixels(scratch);
  TEST_CHECK(pixels && pixels[4] == source[4] && pixels[5] == 0 && pixels[7] == 255);
  TEST_CHECK(picture->source->packed && picture->source->data == packed);
  TEST_CHECK(picture->rgbaPixels(scratch) == scratch.data() && scratch == source);
  TEST_CHECK(shell.updateSubImage(loaded, red, 1, 1, 1, 1, TextureDataFormat::Rgba));
  std::copy_n(red, 4, source.begin() + (side + 1) * 4);
  const auto modified = shell.picture(loaded.id, white);
  TEST_CHECK(modified && modified->key != picture->key && !modified->source->packed);
  TEST_CHECK(source == modified->source->data && picture->source->data == packed);

  // A high-entropy opaque image stays on the ordinary upload path.
  std::uint32_t random = 0x12345678;
  for (std::size_t i = 0; i < source.size(); i += 4) {
    for (std::size_t channel = 0; channel < 3; ++channel) {
      random = random * 1664525U + 1013904223U;
      source[i + channel] = static_cast<std::uint8_t>(random >> 24U);
    }
  }
  TEST_CHECK(!ZuiTextureManager::prepareOpaque(source, side, side));
}
