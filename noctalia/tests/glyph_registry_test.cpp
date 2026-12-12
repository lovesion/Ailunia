#include "core/files/resource_paths.h"
#include "render/text/glyph_registry.h"
#include "tests/test_check.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

int main() {
  namespace fs = std::filesystem;
  using GlyphRegistry::contains;
  using GlyphRegistry::lookup;

  std::string root = (fs::temp_directory_path() / "noctalia-glyph-registry-XXXXXX").string();
  TEST_CHECK(::mkdtemp(root.data()) != nullptr);
  const auto fonts = fs::path(root) / "fonts";
  TEST_CHECK(fs::create_directory(fonts));
  // Asset discovery requires a regular font file. Registry lookup uses only the catalog.
  TEST_CHECK(std::ofstream(fonts / "noctalia-tabler.ttf").good());
  const std::string prefix(256, 'g');
  constexpr unsigned count = 128;
  {
    auto catalog = nlohmann::json::parse(R"({
      "close": {"codepoint":"U+E001", "category":"native"},
      "x": {"codepoint":"0xE002", "category":"custom"},
      "add": {"codepoint":"U+E003", "category":"shadowed"},
      "U+0041": {"codepoint":"U+E004", "category":"literal"},
      "": {"codepoint":"U+E005", "category":""},
      "user": {"codepoint":"u+E006", "category":"people"},
      "zero": {"codepoint":"U+0000", "category":"invalid"},
      "overflow": {"codepoint":"0x110000", "category":"invalid"},
      "trailing": {"codepoint":"U+F123!", "category":"invalid"},
      "numeric": {"codepoint":123, "category":"invalid"},
      "no-category": {"codepoint":"U+E007"},
      "bad-category": {"codepoint":"U+E008", "category":false},
      "wrong-shape": ["U+E009"]
    })");
    for (unsigned i = 0; i < count; ++i) {
      catalog[prefix + std::to_string(i)] = {{"codepoint", std::format("U+{:X}", 0xE100U + i)}, {"category", "long"}};
    }
    std::ofstream out(fonts / "tabler.json");
    out << catalog;
    out.close();
    TEST_CHECK(out.good());
  }
  paths::setAssetRoots({.application = root, .library = root});

  const auto close = lookup("close");
  const auto& metadata = GlyphRegistry::tablerGlyphMetadata();
  fs::remove_all(root);

  // Literal and alias precedence do not rewrite the native picker metadata.
  TEST_CHECK(contains("close") && close == 0xE002);
  TEST_CHECK(metadata.at("close").codepoint == 0xE001 && metadata.at("close").category == "native");
  TEST_CHECK(lookup("x") == 0xE002 && metadata.at("x").category == "custom");
  TEST_CHECK(lookup("person") == 0xE006 && !metadata.contains("person"));
  TEST_CHECK(lookup("U+0041") == U'A' && metadata.at("U+0041").codepoint == 0xE004);
  TEST_CHECK(contains("0X10FFFF") && lookup("0X10FFFF") == 0x10FFFF);
  TEST_CHECK(contains(std::string_view{}) && lookup("") == 0xE005);

  // "add" aliases "plus". A missing target still hides the native "add".
  TEST_CHECK(metadata.at("add").codepoint == 0xE003 && !metadata.contains("plus"));
  TEST_CHECK(!contains("add") && lookup("add") == 0xF292);
  TEST_CHECK(!contains("unknown") && lookup("unknown") == 0xF292);
  for (const auto* name : {"U+", "0x", "U+0", "U+110000", "0xFF!", "zero", "overflow", "trailing",
                           "numeric", "no-category", "bad-category", "wrong-shape"}) {
    TEST_CHECK(!contains(name) && !metadata.contains(name));
  }

  // Exercise the index after both JSON trees have been destroyed. Long names
  // differ only at the end and need not be nul-terminated at the view boundary.
  TEST_CHECK(metadata.size() == count + 6U);
  for (unsigned i = 0; i < count; ++i) {
    const auto key = prefix + std::to_string(i);
    const auto extended = key + "!";
    const auto view = std::string_view(extended).substr(0, key.size());
    TEST_CHECK(contains(view) && lookup(view) == 0xE100U + i);
    TEST_CHECK(metadata.at(key).codepoint == 0xE100U + i && !contains(extended));
  }
  return 0;
}
