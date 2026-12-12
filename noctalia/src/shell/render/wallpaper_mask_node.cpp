#include "shell/render/wallpaper_mask_node.h"

#include "render/backend/render_backend.h"
#include "shell/render/programs/wallpaper_mask_program.h"
#include "shell/wallpaper/wallpaper_geometry.h"

void WallpaperMaskNode::draw(RenderBackend& backend, const CustomDrawContext& /*context*/) const {
  if (!m_params.has_value() || m_params->texture == 0) {
    return;
  }
  if (!backend.supportsCustomPrograms()) {
    const WallpaperMaskDrawParams& params = *m_params;
    const float width = params.outputWidth > 0.0F ? params.outputWidth : params.surfaceWidth;
    const float height = params.outputHeight > 0.0F ? params.outputHeight : params.surfaceHeight;
    if (width <= 0.0F || height <= 0.0F) {
      return;
    }
    backend.drawEraseImage(projectWallpaperImage(
        RenderImageDraw{
            .texture = params.texture,
            .surfaceWidth = params.surfaceWidth,
            .surfaceHeight = params.surfaceHeight,
            .width = width,
            .height = height,
            .textureWidth = params.imageWidth,
            .textureHeight = params.imageHeight,
            .transform = Mat3::translation(-params.surfaceOffsetX, -params.surfaceOffsetY),
        },
        params.fillMode, params.span
    ));
    return;
  }
  auto& program = backend.extension<WallpaperMaskProgram>();
  program.ensureInitialized();
  backend.setBlendMode(RenderBlendMode::DestinationOut);
  program.draw(*m_params);
  backend.setBlendMode(RenderBlendMode::PremultipliedAlpha);
}
