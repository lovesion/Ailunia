#pragma once

#include "render/core/color.h"
#include "render/core/mat3.h"

#include <cstddef>
#include <cstdint>
#include <optional>

// A backend that owns a zui-style glyph atlas. The text renderer rasterizes
// individual glyphs, asks the backend for a page spot, then submits quads.
// Keeping this separate from RenderBackend avoids growing the GLES interface.
struct GlyphAtlasSpot {
  std::uint32_t page = 0;
  int x = 0;
  int y = 0;
};

// Layout-compatible with ailunia_zui_quad: dest x/y/w/h, source x/y/w/h.
struct GlyphAtlasQuad {
  float dest[4] = {0, 0, 0, 0};
  float source[4] = {0, 0, 0, 0};
};

static_assert(sizeof(GlyphAtlasQuad) == 32);

class GlyphAtlasBackend {
public:
  virtual ~GlyphAtlasBackend() = default;

  GlyphAtlasBackend(const GlyphAtlasBackend&) = delete;
  GlyphAtlasBackend& operator=(const GlyphAtlasBackend&) = delete;

  // True while a surface/frame is current and the atlas can accept uploads.
  [[nodiscard]] virtual bool glyphAtlasReady() const = 0;

  // Cached page coordinates are valid only for this atlas lifetime.
  [[nodiscard]] virtual std::uint64_t glyphAtlasGeneration() const noexcept = 0;

  // Uploads premultiplied RGBA8 pixels. Returns the page and top-left spot.
  [[nodiscard]] virtual std::optional<GlyphAtlasSpot>
  uploadGlyphBitmap(int width, int height, const std::uint8_t* rgba, int row) = 0;

  // Appends one glyph batch to the current frame.
  virtual void drawGlyphAtlas(
      std::uint32_t page, const GlyphAtlasQuad* quads, std::size_t count, const Color& color,
      const Mat3& transform
  ) = 0;

protected:
  GlyphAtlasBackend() = default;
};
