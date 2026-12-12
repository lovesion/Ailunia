#pragma once

#include "config/config_types.h"
#include "render/backend/render_backend.h"
#include "render/core/shared_texture_cache.h"
#include "shell/render/wallpaper_types.h"

#include <cstdint>
#include <vector>

struct WaylandOutput;

WallpaperSpanParams computeWallpaperSpanParams(const std::vector<WaylandOutput>& outputs, std::uint32_t outputName);

Vec2 wallpaperImageSize(const TextureHandle& texture, WallpaperFillMode mode);
bool wallpaperCoversOpaquely(const WallpaperLayer& layer, WallpaperFillMode mode);

// The input quad covers one output in logical coordinates. Its transform
// maps that output into the destination surface or offscreen framebuffer.
RenderImageDraw projectWallpaperImage(RenderImageDraw draw, float fillMode, const WallpaperSpanParams& span);

// Physical pixels a wallpaper drawn on `outputName` with `fillMode` must keep. Crop, fit and stretch sample the image
// at no finer than the output's size, span at the desktop's. Center and repeat map each source pixel to one logical
// pixel and keep the full resolution.
TextureCoverage wallpaperTextureCoverage(
    const std::vector<WaylandOutput>& outputs, std::uint32_t outputName, WallpaperFillMode fillMode
);
