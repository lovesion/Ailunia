#include "render/core/render_math.h"
#include "render/text/cairo_text_renderer.h"
#include "tests/test_check.h"

#include <array>
#include <cmath>
#include <cstring>
#include <pango/pango.h>
#include <string>
#include <string_view>
#include <vector>
#include <wayland-util.h>

// Use the real Pango and Cairo paths with a recording atlas. No GPU is needed.
class CairoTextRendererTestAccess final : public GlyphAtlasBackend {
public:
  std::uint64_t generation = 1;
  bool failUpload = false;
  unsigned uploads = 0;
  std::uint32_t page = 0;
  const GlyphAtlasQuad* submitted = nullptr;
  std::vector<GlyphAtlasQuad> quads;
  Color color;
  Mat3 transform;

  bool glyphAtlasReady() const override { return true; }
  std::uint64_t glyphAtlasGeneration() const noexcept override { return generation; }
  std::optional<GlyphAtlasSpot> uploadGlyphBitmap(int, int, const std::uint8_t*, int) override {
    ++uploads;
    if (failUpload) {
      return std::nullopt;
    }
    return GlyphAtlasSpot{.page = static_cast<std::uint32_t>(generation), .x = static_cast<int>(uploads)};
  }
  void drawGlyphAtlas(
      std::uint32_t id, const GlyphAtlasQuad* data, std::size_t count, const Color& ink, const Mat3& world
  ) override {
    page = id;
    submitted = data;
    quads.assign(data, data + count);
    color = ink;
    transform = world;
  }
  bool draw(
      CairoTextRenderer& renderer, std::string_view text, float scale = 1.0F, Color ink = {}, Mat3 world = {},
      bool markup = false, float width = 0.0F, const TextFont& font = {}
  ) {
    submitted = nullptr;
    quads.clear();
    return renderer.drawWithGlyphAtlas(
        *this, scale, 0.0F, 0.0F, text, 14.0F, ink, world, font, width, 1, TextAlign::Start, TextEllipsize::End, markup
    );
  }

  // Query the installed fonts independently. Missing glyphs are rendered by
  // Pango (including its fallback boxes), never by indexing the glyph atlas.
  static int inkGlyphs(CairoTextRenderer& renderer, std::string_view text, float scale, float size) {
    auto* layout = renderer.buildLayout(scale, text, size, {}, 0, 1, TextAlign::Start);
    int count = 0;
    for (auto* item = pango_layout_get_line_readonly(layout, 0)->runs; item; item = item->next) {
      auto* run = static_cast<PangoGlyphItem*>(item->data);
      for (int i = 0; i < run->glyphs->num_glyphs; ++i) {
        PangoRectangle ink{};
        pango_font_get_glyph_extents(run->item->analysis.font, run->glyphs->glyphs[i].glyph, &ink, nullptr);
        count += ink.width > 0 && ink.height > 0;
      }
    }
    if (pango_layout_get_unknown_glyphs_count(layout)) count = -1;
    g_object_unref(layout);
    return count;
  }

  static void checkRuns(CairoTextRenderer& renderer) {
    CairoTextRendererTestAccess atlas;
    constexpr std::string_view label = "12:34";
    TEST_CHECK(atlas.draw(renderer, label, 1.25F));
    const auto original = atlas.quads;
    const auto uploads = atlas.uploads;
    TEST_CHECK(!original.empty() && uploads > 0 && renderer.m_glyphRuns.size() == 1);
    const auto* retained = renderer.m_glyphRuns.begin()->second.batches.at(atlas.page).data();
    const auto ink = rgba(0.25F, 1.0F, 0.5F, 0.4F);
    TEST_CHECK(atlas.draw(renderer, label, 1.25F, ink, Mat3::translation(1.2F, 4.9F)));
    TEST_CHECK(atlas.submitted == retained && atlas.quads.size() == original.size() && atlas.uploads == uploads);
    TEST_CHECK(std::memcmp(atlas.quads.data(), original.data(), original.size() * sizeof(GlyphAtlasQuad)) == 0);
    TEST_CHECK(atlas.color == ink && atlas.transform.m[6] == snapToBufferPixel(1.2F, 1.25F));
    TEST_CHECK(atlas.transform.m[7] == snapToBufferPixel(4.9F, 1.25F));

    TEST_CHECK(atlas.draw(renderer, label));
    TEST_CHECK(atlas.draw(renderer, label, 1.0F, {}, {}, false, 50.0F));
    TEST_CHECK(atlas.draw(renderer, label, 1.0F, {}, {}, false, 50.001F));
    TEST_CHECK(atlas.draw(renderer, label, 1.0F, {}, {}, false, 50.001F, {.features = "tnum"}));
    TEST_CHECK(renderer.m_glyphRuns.size() == 5);
    ++atlas.generation;
    TEST_CHECK(atlas.draw(renderer, label, 1.25F));
    TEST_CHECK(atlas.page == 2 && renderer.m_glyphRuns.size() == 1);
    renderer.setBaseDirection(true);
    TEST_CHECK(renderer.m_glyphRuns.empty());
    TEST_CHECK(atlas.draw(renderer, "ABC العربية") == (inkGlyphs(renderer, "ABC العربية", 1, 14) >= 0));
    renderer.setBaseDirection(false);
    TEST_CHECK(renderer.m_glyphRuns.empty());
    TEST_CHECK(atlas.draw(renderer, label));
    renderer.setFontFamily("monospace");
    TEST_CHECK(renderer.m_glyphRuns.empty());
    TEST_CHECK(atlas.draw(renderer, label));
    renderer.notifyFontConfigChanged();
    TEST_CHECK(renderer.m_glyphRuns.empty());

    constexpr std::string_view colored = "<span foreground='red'>A</span>";
    TEST_CHECK(!atlas.draw(renderer, colored, 1.0F, {}, {}, true));
    TEST_CHECK(!atlas.draw(renderer, colored, 1.0F, ink, {}, true));
    TEST_CHECK(!atlas.submitted && renderer.m_glyphRuns.size() == 1);
    TEST_CHECK(atlas.draw(renderer, colored)); // literal text uses a different key
    TEST_CHECK(!atlas.draw(renderer, "<u>underlined</u>", 1.0F, {}, {}, true));
    TEST_CHECK(!atlas.draw(renderer, "<s>strike</s>", 1.0F, {}, {}, true));
    // When the font shapes the accent separately its ink must survive
    // even with zero advance, both on first draw and on replay.
    const auto accents = inkGlyphs(renderer, "q\u0301", 1, 14);
    for (int pass = 0; pass < 2; ++pass) {
      TEST_CHECK(atlas.draw(renderer, "q\u0301") == (accents >= 0));
      if (accents >= 0) TEST_CHECK(atlas.quads.size() == static_cast<std::size_t>(accents));
    }
    renderer.invalidateGlyphTextures();
    TEST_CHECK(renderer.m_glyphRuns.empty());
    atlas.failUpload = true;
    TEST_CHECK(!atlas.draw(renderer, label) && renderer.m_glyphRuns.empty());
    atlas.failUpload = false;
    TEST_CHECK(atlas.draw(renderer, label) && atlas.submitted);
    renderer.abandonGlyphTextures();
    TEST_CHECK(renderer.m_glyphRuns.empty());

    TEST_CHECK(atlas.draw(renderer, std::string(CairoTextRenderer::kMaxRunQuads + 1, 'M')));
    TEST_CHECK(atlas.draw(renderer, std::string(CairoTextRenderer::kMaxRunKeyBytes + 1, 'M'), 1.0F, {}, {}, false, 48));
    TEST_CHECK(renderer.m_glyphRuns.empty());
    for (std::size_t i = 0; i < CairoTextRenderer::kMaxGlyphRuns; ++i) {
      TEST_CHECK(atlas.draw(renderer, std::to_string(i)));
    }
    TEST_CHECK(atlas.draw(renderer, "0") && atlas.draw(renderer, label));
    TEST_CHECK(renderer.m_runLru.size() == CairoTextRenderer::kMaxGlyphRuns);
    TEST_CHECK(renderer.m_glyphRuns.size() == renderer.m_runLru.size());
    TEST_CHECK(renderer.m_runLru.back()->text == "2"); // "0" refreshed, "1" evicted
    renderer.setFontFamily("sans-serif");

    // An equal raster size can reuse the same Cairo scaled font across two
    // outputs. Destination geometry must match a cold draw at the target scale.
    auto glyph = [&](float scale, float size) {
      atlas.quads.clear();
      TEST_CHECK(renderer.drawWithGlyphAtlas(
          atlas, scale, 0, 0, "M", size, {}, {}, {}, 0, 1, TextAlign::Start, TextEllipsize::End, false
      ));
      TEST_CHECK(atlas.quads.size() == 1);
      return atlas.quads.front();
    };
    for (const auto targetScale : {1.0F, 1.25F}) {
      const float other = targetScale == 1.0F ? 1.25F : 1.0F;
      renderer.invalidateGlyphTextures();
      const auto cold = glyph(targetScale, 20.0F / targetScale);
      renderer.invalidateGlyphTextures();
      glyph(other, 20.0F / other);
      const auto warm = glyph(targetScale, 20.0F / targetScale);
      for (std::size_t i = 0; i < 4; ++i) {
        TEST_CHECK(std::abs(warm.dest[i] - cold.dest[i]) < 0.0001F);
      }

      auto aligned = [&](std::string_view text, TextAlign align, float width) {
        atlas.quads.clear();
        TEST_CHECK(renderer.drawWithGlyphAtlas(
            atlas, targetScale, 0, 0, text, 16.0F, {}, {}, {}, width, 2, align, TextEllipsize::End, false
        ));
        TEST_CHECK(!atlas.quads.empty());
        return atlas.quads;
      };
      // Label positions the entire measured block. Wider wrap constraints
      // must not translate that block a second time, even after a cache hit.
      const auto tolerance = 1.0F / targetScale;
      for (bool rtl : {false, true}) {
        renderer.setBaseDirection(rtl);
        const auto content = rtl ? (inkGlyphs(renderer, "مرحبا", targetScale, 16) >= 0 ? "مرحبا" : "123") : "Power";
        const auto compact = aligned(content, TextAlign::Start, 0);
        for (const auto align : {TextAlign::Start, TextAlign::Center, TextAlign::End}) {
          // A fractional wrap width must not leave a subpixel alignment
          // remainder in a block that Label has already positioned.
          const auto wide = aligned(content, align, 400.75F);
          const auto hit = aligned(content, align, 400.75F);
          TEST_CHECK(wide.size() == compact.size() && hit.size() == wide.size());
          for (std::size_t i = 0; i < compact.size(); ++i) {
            TEST_CHECK(std::abs(compact[i].dest[0] - wide[i].dest[0]) < 0.001F);
            TEST_CHECK(hit[i].dest[0] == wide[i].dest[0]);
          }
        }
      }
      renderer.setBaseDirection(false);
      // Shorter lines retain their relative indentation within the block.
      for (const auto align : {TextAlign::Center, TextAlign::End}) {
        const auto lines = aligned("MMMM\nM", align, 400);
        TEST_CHECK(lines.size() == 5 && lines[4].dest[1] > lines[0].dest[1]);
        const float span = lines[3].dest[0] - lines[0].dest[0];
        const float indent = lines[4].dest[0] - lines[0].dest[0];
        TEST_CHECK(span > 0 && std::abs(indent - (align == TextAlign::End ? span : span * 0.5F)) <= tolerance);
      }
    }
    renderer.invalidateGlyphTextures();
  }
};

namespace {

  bool sameMetrics(const CairoTextRenderer::TextMetrics& lhs, const CairoTextRenderer::TextMetrics& rhs) {
    constexpr float epsilon = 0.0001F;
    return std::abs(lhs.width - rhs.width) < epsilon
        && std::abs(lhs.top - rhs.top) < epsilon
        && std::abs(lhs.bottom - rhs.bottom) < epsilon
        && lhs.lineCount == rhs.lineCount;
  }

  // Wrapping-boundary cache correctness: a cached measurement at one width must
  // not reuse metrics computed for a different width.
  void wrappingBoundaryCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text =
        "Error: Error while parsing table header: expected a comment or whitespace, saw 't'";
    constexpr float fontSize = 14.0F;
    const float naturalWidth = renderer.measure(1.0F, text, fontSize).width;
    constexpr std::array deltas{0.0005F, 0.001F, 0.002F, 0.003F, 0.004F, 0.006F};

    bool boundaryFound = false;
    for (const float delta : deltas) {
      renderer.notifyFontConfigChanged();
      const auto above = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth + delta, 3);
      renderer.notifyFontConfigChanged();
      const auto expectedBelow = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth - delta, 3);
      if (above.lineCount == expectedBelow.lineCount) {
        continue;
      }

      renderer.notifyFontConfigChanged();
      [[maybe_unused]] const auto cachedAbove =
          renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth + delta, 3);
      const auto cachedBelow = renderer.measure(1.0F, text, fontSize, {FontWeight::Normal}, naturalWidth - delta, 3);
      // The cached measurement below the boundary must not reuse metrics from above it.
      TEST_CHECK(cachedBelow.lineCount == expectedBelow.lineCount);
      boundaryFound = true;
      break;
    }

    TEST_CHECK(boundaryFound);
  }

  // The metrics cache is keyed by content scale: interleaving 1.0x and 1.25x
  // measurements of the same text must return per-scale-repeatable results, and
  // an intervening call at the other scale must not corrupt the cached result.
  void scaleKeyedCacheCase(CairoTextRenderer& renderer) {
    constexpr std::string_view text = "The quick brown fox";
    constexpr float fontSize = 16.0F;

    const auto oneA = renderer.measure(1.0F, text, fontSize);
    const auto hiA = renderer.measure(1.25F, text, fontSize);
    const auto oneB = renderer.measure(1.0F, text, fontSize); // cache hit at 1.0x
    const auto hiB = renderer.measure(1.25F, text, fontSize); // cache hit at 1.25x

    TEST_CHECK(sameMetrics(oneA, oneB));
    TEST_CHECK(sameMetrics(hiA, hiB));
  }

  void middleEllipsisSpacingCase(CairoTextRenderer& renderer) {
    // The literal and Pango's inserted ellipsis must come from the same
    // fixed-pitch face for the six-letter reference to be meaningful.
    const TextFont font{.family = "DejaVu Sans Mono,Noto Sans Mono,Liberation Mono,monospace"};
    for (const float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
      const auto retained = renderer.measure(scale, "MMM…MMM", 14.0F, font);
      const auto glyph = renderer.measure(scale, "M", 14.0F, font);
      const float budget = retained.width + glyph.width * 0.5F;
      const auto text = std::string(40, 'M');
      const auto compact =
          renderer.measure(scale, text, 14.0F, font, budget, 1, TextAlign::Start, TextEllipsize::Middle);
      TEST_CHECK(std::abs(compact.width - retained.width) < 0.01F);
      TEST_CHECK(compact.lineCount == 1);
      TEST_CHECK(sameMetrics(
          compact, renderer.measure(scale, text, 14.0F, font, budget, 1, TextAlign::Start, TextEllipsize::Middle)
      ));
      for (const auto mode : {TextEllipsize::Start, TextEllipsize::End}) {
        const auto normal = renderer.measure(scale, text, 14.0F, font, budget, 1, TextAlign::Start, mode);
        TEST_CHECK(std::abs(normal.width - budget) < 0.01F);
      }
      const auto spaces = renderer.measure(scale, "MMM MMM", 14.0F, font);
      const auto unchanged = renderer.measure(
          scale, "MMM MMM", 14.0F, font, spaces.width + 20.0F, 1, TextAlign::Start, TextEllipsize::Middle
      );
      TEST_CHECK(sameMetrics(spaces, unchanged));
    }
  }

  // In a CJK locale "monospace" can select different faces for M and
  // Pango's ellipsis. A small increase in the width budget should not
  // stretch the gap when the number of retained letters stays constant.
  void fallbackEllipsisSpacingCase(CairoTextRenderer& renderer) {
    const TextFont font{.family = "monospace"};
    const std::string text(40, 'M');
    for (const float scale : {1.0F, 1.25F, 1.5F, 2.0F}) {
      const auto cell = renderer.measure(scale, "M", 14.0F, font).width;
      TEST_CHECK(cell > 0.0F);
      const auto width = [&](float cells) {
        const auto result = renderer.measure(
            scale, text, 14.0F, font, cells * cell, 1, TextAlign::Start, TextEllipsize::Middle
        );
        TEST_CHECK(result.lineCount == 1 && result.width > cell && result.width <= cells * cell + 0.01F);
        return result.width;
      };
      // This interval fits at most one additional M, wherever a font
      // fallback puts the boundary. At least one pair must be unchanged.
      const float low = width(7.125F);
      const float mid = width(7.375F);
      const float high = width(7.625F);
      TEST_CHECK(std::abs(low - mid) < 0.01F || std::abs(mid - high) < 0.01F);
    }
  }

  // Ceiled buffer extents paired with uniform renderScale projection keep
  // fixed logical positions on identical buffer pixels across resize steps.
  void fractionalScaleResizeStabilityCase() {
    constexpr std::uint32_t kDenom = 120U;
    constexpr std::array<std::uint32_t, 4> kNumerators{140U, 150U, 160U, 180U};
    constexpr float kFixedY = 24.3F;

    for (const std::uint32_t num : kNumerators) {
      const float scale = static_cast<float>(num) / static_cast<float>(kDenom);
      const double exactScale = static_cast<double>(num) / static_cast<double>(kDenom);
      float expectedBufferY = -1.0F;
      for (std::uint32_t logicalH = 500U; logicalH <= 520U; ++logicalH) {
        const auto bh = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(logicalH) * static_cast<std::uint64_t>(num) + (kDenom - 1U)) / kDenom
        );
        TEST_CHECK(static_cast<double>(bh) >= static_cast<double>(logicalH) * exactScale);
        const wl_fixed_t srcH = wl_fixed_from_double(static_cast<double>(logicalH) * exactScale);
        TEST_CHECK(srcH <= wl_fixed_from_int(static_cast<int>(bh)));

        const float projH = static_cast<float>(bh) / scale;
        const float snappedLogicalY = snapToBufferPixel(kFixedY, scale);
        const float bufferY = (snappedLogicalY / projH) * static_cast<float>(bh);
        if (expectedBufferY < 0.0F) {
          expectedBufferY = bufferY;
        } else {
          TEST_CHECK(std::abs(bufferY - expectedBufferY) < 0.001F);
        }
      }
    }
  }

} // namespace

int main() {
  CairoTextRenderer renderer;
  renderer.initialize(nullptr, nullptr);

  scaleKeyedCacheCase(renderer);
  wrappingBoundaryCase(renderer);
  middleEllipsisSpacingCase(renderer);
  fallbackEllipsisSpacingCase(renderer);
  fractionalScaleResizeStabilityCase();
  CairoTextRendererTestAccess::checkRuns(renderer);
  return 0;
}
