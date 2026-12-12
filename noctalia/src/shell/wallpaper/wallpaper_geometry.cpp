#include "shell/wallpaper/wallpaper_geometry.h"

#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

WallpaperSpanParams computeWallpaperSpanParams(const std::vector<WaylandOutput>& outputs, std::uint32_t outputName) {
  WallpaperSpanParams span;
  bool haveBounds = false;
  std::int32_t minX = 0;
  std::int32_t minY = 0;
  std::int32_t maxX = 0;
  std::int32_t maxY = 0;
  const WaylandOutput* self = nullptr;

  for (const auto& output : outputs) {
    if (!output.done || output.logicalWidth <= 0 || output.logicalHeight <= 0) {
      continue;
    }
    const std::int32_t left = output.logicalX;
    const std::int32_t top = output.logicalY;
    const std::int32_t right = output.logicalX + output.logicalWidth;
    const std::int32_t bottom = output.logicalY + output.logicalHeight;
    if (!haveBounds) {
      minX = left;
      minY = top;
      maxX = right;
      maxY = bottom;
      haveBounds = true;
    } else {
      minX = std::min(minX, left);
      minY = std::min(minY, top);
      maxX = std::max(maxX, right);
      maxY = std::max(maxY, bottom);
    }
    if (output.name == outputName) {
      self = &output;
    }
  }

  if (!haveBounds || self == nullptr) {
    return span;
  }

  span.offsetX = static_cast<float>(self->logicalX - minX);
  span.offsetY = static_cast<float>(self->logicalY - minY);
  span.monitorWidth = static_cast<float>(self->logicalWidth);
  span.monitorHeight = static_cast<float>(self->logicalHeight);
  span.totalWidth = static_cast<float>(maxX - minX);
  span.totalHeight = static_cast<float>(maxY - minY);
  return span;
}

Vec2 wallpaperImageSize(const TextureHandle& texture, WallpaperFillMode mode) {
  // A coverage change can leave the reduced image on screen until the
  // full-resolution replacement arrives. Keep the native tile pitch stable.
  if ((mode == WallpaperFillMode::Center || mode == WallpaperFillMode::Repeat)
      && texture.sourceWidth > 0 && texture.sourceHeight > 0) {
    return {static_cast<float>(texture.sourceWidth), static_cast<float>(texture.sourceHeight)};
  }
  return {static_cast<float>(texture.width), static_cast<float>(texture.height)};
}

bool wallpaperCoversOpaquely(const WallpaperLayer& layer, WallpaperFillMode mode) {
  if (layer.kind == WallpaperSourceKind::Color) {
    return layer.color.a >= 1.0F;
  }
  // Center and Fit may leave margins even for a fully opaque image.
  return layer.texture.valid() && layer.opaque
      && (mode == WallpaperFillMode::Crop || mode == WallpaperFillMode::Stretch
          || mode == WallpaperFillMode::Repeat || mode == WallpaperFillMode::Span);
}

RenderImageDraw projectWallpaperImage(RenderImageDraw draw, float fillMode, const WallpaperSpanParams& span) {
  // Match calculateWallpaperUV for both the wallpaper and the erase mask.
  // An unavailable source size or desktop geometry falls back to Crop.
  draw.fitMode = RenderImageFitMode::Cover;
  const bool sized = draw.textureWidth > 0.0F && draw.textureHeight > 0.0F
      && std::isfinite(draw.textureWidth) && std::isfinite(draw.textureHeight);
  switch (static_cast<WallpaperFillMode>(std::lround(fillMode))) {
  case WallpaperFillMode::Center:
    if (sized) {
      draw.transform = draw.transform
          * Mat3::translation((draw.width - draw.textureWidth) * 0.5F, (draw.height - draw.textureHeight) * 0.5F);
      draw.width = draw.textureWidth;
      draw.height = draw.textureHeight;
      draw.fitMode = RenderImageFitMode::Stretch;
    }
    break;
  case WallpaperFillMode::Repeat:
    if (sized) {
      draw.fitMode = RenderImageFitMode::Repeat;
    }
    break;
  case WallpaperFillMode::Span:
    if (span.totalWidth > 0.0F && span.totalHeight > 0.0F && span.monitorWidth > 0.0F && span.monitorHeight > 0.0F) {
      draw.transform = draw.transform * Mat3::scale(draw.width / span.monitorWidth, draw.height / span.monitorHeight)
          * Mat3::translation(-span.offsetX, -span.offsetY);
      draw.width = span.totalWidth;
      draw.height = span.totalHeight;
    }
    break;
  case WallpaperFillMode::Fit:
    draw.fitMode = RenderImageFitMode::Contain;
    break;
  case WallpaperFillMode::Stretch:
    draw.fitMode = RenderImageFitMode::Stretch;
    break;
  case WallpaperFillMode::Crop:
    break;
  }
  return draw;
}

TextureCoverage wallpaperTextureCoverage(
    const std::vector<WaylandOutput>& outputs, std::uint32_t outputName, WallpaperFillMode fillMode
) {
  const auto output = std::ranges::find(outputs, outputName, &WaylandOutput::name);
  if (output == outputs.end() || !output->hasUsableGeometry()) {
    return {};
  }

  auto width = static_cast<float>(output->effectiveLogicalWidth());
  auto height = static_cast<float>(output->effectiveLogicalHeight());
  switch (fillMode) {
  case WallpaperFillMode::Center:
  case WallpaperFillMode::Repeat:
    return {};
  case WallpaperFillMode::Span: {
    // Without span geometry the shader falls back to crop on this output.
    const WallpaperSpanParams span = computeWallpaperSpanParams(outputs, outputName);
    if (span.totalWidth > 0.0F && span.totalHeight > 0.0F) {
      width = span.totalWidth;
      height = span.totalHeight;
    }
    break;
  }
  case WallpaperFillMode::Crop:
  case WallpaperFillMode::Fit:
  case WallpaperFillMode::Stretch:
    break;
  }

  return {.width = output->toPixels(width), .height = output->toPixels(height)};
}
