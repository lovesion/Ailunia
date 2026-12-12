#include "shell/render/screen_corner_node.h"

#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "shell/render/programs/screen_corner_program.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

  float superellipseCoverage(float x, float y, float width, float height, ScreenCornerPosition position, float exponent) {
    float centerX = 0.0F;
    float centerY = 0.0F;
    switch (position) {
    case ScreenCornerPosition::TopLeft:
      centerX = width;
      centerY = height;
      break;
    case ScreenCornerPosition::TopRight:
      centerX = 0.0F;
      centerY = height;
      break;
    case ScreenCornerPosition::BottomRight:
      centerX = 0.0F;
      centerY = 0.0F;
      break;
    case ScreenCornerPosition::BottomLeft:
      centerX = width;
      centerY = 0.0F;
      break;
    }

    const float nx = std::abs(x - centerX) / std::max(width, 1.0F);
    const float ny = std::abs(y - centerY) / std::max(height, 1.0F);
    const float power = std::max(exponent, 0.5F);
    const float shape = std::pow(nx, power) + std::pow(ny, power) - 1.0F;

    // Normalize the implicit-function gradient to roughly one pixel so the
    // edge gets a short linear coverage ramp (the GLSL version uses dFdx/dFdy).
    const float gx = power * std::pow(std::max(nx, 1e-6F), power - 1.0F) / std::max(width, 1.0F);
    const float gy = power * std::pow(std::max(ny, 1e-6F), power - 1.0F) / std::max(height, 1.0F);
    const float gradient = std::max(std::sqrt(gx * gx + gy * gy), 1e-6F);
    return std::clamp(0.5F + shape / gradient, 0.0F, 1.0F);
  }

  std::vector<std::uint8_t> cornerPixels(int width, int height, const ScreenCornerStyle& style) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U);
    for (int y = 0; y < height; ++y) {
      for (int x = 0; x < width; ++x) {
        const float coverage = superellipseCoverage(
            static_cast<float>(x) + 0.5F, static_cast<float>(y) + 0.5F, static_cast<float>(width),
            static_cast<float>(height), style.position, style.exponent
        );
        const float alpha = std::clamp(style.color.a * coverage, 0.0F, 1.0F);
        const auto at = (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x))
            * 4U;
        rgba[at] = static_cast<std::uint8_t>(std::lround(style.color.r * alpha * 255.0F));
        rgba[at + 1U] = static_cast<std::uint8_t>(std::lround(style.color.g * alpha * 255.0F));
        rgba[at + 2U] = static_cast<std::uint8_t>(std::lround(style.color.b * alpha * 255.0F));
        rgba[at + 3U] = static_cast<std::uint8_t>(std::lround(alpha * 255.0F));
      }
    }
    return rgba;
  }

} // namespace

void paintScreenCornerMask(
    std::span<std::uint32_t> pixels, std::uint32_t stride, std::uint32_t width, std::uint32_t height, float scale,
    ScreenCornerPosition position
) {
  if (width == 0 || height == 0 || stride < width || pixels.size() / stride < height || !(scale >= 1.0F)) {
    return;
  }
  // Sample the node's logical-pixel texture with linear filtering. Clamp the
  // outer texels even when a fractional viewport crops the last buffer pixel.
  const auto rgba = cornerPixels(static_cast<int>(width), static_cast<int>(height), {.position = position});
  const auto alpha = [&](std::size_t x, std::size_t y) { return static_cast<float>(rgba[(y * width + x) * 4 + 3]); };
  const auto coord = [scale](std::size_t i, std::uint32_t extent) {
    return std::clamp((static_cast<float>(i) + 0.5F) / scale - 0.5F, 0.0F, static_cast<float>(extent - 1U));
  };
  for (std::size_t y = 0; y < pixels.size() / stride; ++y) {
    const auto sy = coord(y, height);
    const auto y0 = static_cast<std::uint32_t>(sy);
    const auto y1 = std::min(y0 + 1U, height - 1U);
    for (std::uint32_t x = 0; x < stride; ++x) {
      const auto sx = coord(x, width);
      const auto x0 = static_cast<std::uint32_t>(sx);
      const auto x1 = std::min(x0 + 1U, width - 1U);
      const float fx = sx - static_cast<float>(x0);
      const float a = std::lerp(
          std::lerp(alpha(x0, y0), alpha(x1, y0), fx), std::lerp(alpha(x0, y1), alpha(x1, y1), fx),
          sy - static_cast<float>(y0)
      );
      pixels[y * stride + x] = static_cast<std::uint32_t>(std::lround(a)) << 24U;
    }
  }
}

void ScreenCornerNode::ensureFallback(RenderBackend& backend, const CustomDrawContext& context) const {
  const int width = static_cast<int>(std::ceil(std::max(context.width, 0.0F)));
  const int height = static_cast<int>(std::ceil(std::max(context.height, 0.0F)));
  if (width <= 0 || height <= 0) {
    return;
  }

  ScreenCornerStyle style = m_style;
  style.color.a *= context.opacity;
  if (m_fallbackTexture.valid() && m_fallbackBackend == &backend && m_fallbackWidth == width
      && m_fallbackHeight == height && m_fallbackStyle == style) {
    return;
  }

  if (m_fallbackTexture.valid()) {
    backend.textureManager().unload(m_fallbackTexture);
  }

  const auto rgba = cornerPixels(width, height, style);
  m_fallbackTexture = backend.textureManager().loadFromRgba(rgba.data(), width, height);
  m_fallbackBackend = &backend;
  m_fallbackWidth = width;
  m_fallbackHeight = height;
  m_fallbackStyle = style;
}

void ScreenCornerNode::draw(RenderBackend& backend, const CustomDrawContext& context) const {
  if (!backend.supportsCustomPrograms()) {
    ensureFallback(backend, context);
    if (!m_fallbackTexture.valid() || context.width <= 0.0F || context.height <= 0.0F) {
      return;
    }
    backend.drawImage(
        RenderImageDraw{
            .texture = m_fallbackTexture.id,
            .surfaceWidth = context.surfaceWidth,
            .surfaceHeight = context.surfaceHeight,
            .width = context.width,
            .height = context.height,
            .fitMode = RenderImageFitMode::Stretch,
            .textureWidth = static_cast<float>(m_fallbackWidth),
            .textureHeight = static_cast<float>(m_fallbackHeight),
            .transform = context.transform,
        }
    );
    return;
  }

  auto style = m_style;
  style.color.a *= context.opacity;
  auto& program = backend.extension<ScreenCornerProgram>();
  program.ensureInitialized();
  program.draw(context.surfaceWidth, context.surfaceHeight, context.width, context.height, style, context.transform);
}
