#pragma once

#include "config/config_types.h"
#include "render/core/color.h"
#include "render/core/texture_handle.h"
#include "render/scene/custom_draw_node.h"
#include "shell/render/wallpaper_types.h"

#include <cstdint>

class WallpaperNode : public CustomDrawNode {
public:
  WallpaperFillMode fillMode() const noexcept { return m_fillMode; }

  void setTextures(
      TextureId texture1, TextureId texture2, float imageWidth1, float imageHeight1, float imageWidth2,
      float imageHeight2
  ) {
    setSources(
        WallpaperSourceKind::Image, texture1, rgba(0.0F, 0.0F, 0.0F, 1.0F), WallpaperSourceKind::Image, texture2,
        rgba(0.0F, 0.0F, 0.0F, 1.0F), imageWidth1, imageHeight1, imageWidth2, imageHeight2
    );
  }

  void setSources(
      WallpaperSourceKind sourceKind1, TextureId texture1, const Color& sourceColor1, WallpaperSourceKind sourceKind2,
      TextureId texture2, const Color& sourceColor2, float imageWidth1, float imageHeight1, float imageWidth2,
      float imageHeight2
  ) {
    setSources(
        {sourceKind1, texture1, sourceColor1, imageWidth1, imageHeight1},
        {sourceKind2, texture2, sourceColor2, imageWidth2, imageHeight2}
    );
  }

  void setSources(const WallpaperLayer& from, const WallpaperLayer& to) {
    if (m_from == from && m_to == to) {
      return;
    }
    m_from = from;
    m_to = to;
    markPaintDirty();
  }

  void setTransition(WallpaperTransition transition, float progress, const TransitionParams& params) {
    if (m_transition == transition
        && m_progress == progress
        && m_params.direction == params.direction
        && m_params.centerX == params.centerX
        && m_params.centerY == params.centerY
        && m_params.stripeCount == params.stripeCount
        && m_params.angle == params.angle
        && m_params.maxBlockSize == params.maxBlockSize
        && m_params.cellSize == params.cellSize
        && m_params.smoothness == params.smoothness
        && m_params.aspectRatio == params.aspectRatio) {
      return;
    }
    m_transition = transition;
    m_progress = progress;
    m_params = params;
    markPaintDirty();
  }

  void setFillMode(WallpaperFillMode fillMode) {
    if (m_fillMode == fillMode) {
      return;
    }
    m_fillMode = fillMode;
    markPaintDirty();
  }

  void setFillColor(const Color& fillColor) {
    if (m_fillColor == fillColor) {
      return;
    }
    m_fillColor = fillColor;
    markPaintDirty();
  }

  void setSpan(const WallpaperSpanParams& span) {
    if (m_span == span) {
      return;
    }
    m_span = span;
    markPaintDirty();
  }

  void draw(RenderBackend& backend, const CustomDrawContext& context) const override;

private:
  WallpaperLayer m_from;
  WallpaperLayer m_to;
  float m_progress = 0.0F;
  WallpaperTransition m_transition = WallpaperTransition::Fade;
  WallpaperFillMode m_fillMode = WallpaperFillMode::Crop;
  Color m_fillColor = rgba(0.0F, 0.0F, 0.0F, 1.0F);
  TransitionParams m_params;
  WallpaperSpanParams m_span;
};
