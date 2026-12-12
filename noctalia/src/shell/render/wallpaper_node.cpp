#include "shell/render/wallpaper_node.h"

#include "shell/render/programs/wallpaper_program.h"

void WallpaperNode::draw(RenderBackend& backend, const CustomDrawContext& context) const {
  if (!m_from.valid()) {
    return;
  }
  const bool hasSource2 = m_to.valid();
  drawWallpaper(
      backend,
      WallpaperDrawParams{
          .transition = m_transition,
          .from = m_from,
          .to = hasSource2 ? m_to : m_from,
          .surfaceWidth = context.surfaceWidth,
          .surfaceHeight = context.surfaceHeight,
          .quadWidth = context.width,
          .quadHeight = context.height,
          .progress = hasSource2 ? m_progress : 0.0F,
          .fillMode = static_cast<float>(m_fillMode),
          .params = m_params,
          .fillColor = m_fillColor,
          .transform = context.transform,
          .span = m_span,
      }
  );
}
