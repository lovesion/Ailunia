#include "shell/render/graph_node.h"

#include "render/backend/curve_backend.h"
#include "render/backend/render_backend.h"
#include "render/core/texture_manager.h"
#include "shell/render/programs/graph_program.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

  // Convert each Hermite interval in graph_program.cpp to its exact cubic
  // Bezier equivalent. Keep one lead interval beyond the viewport: scroll
  // changes the translation, not the cached curve or its data.
  void drawSeries(CurveBackend& backend, const CustomDrawContext& context, const GraphStyle& style,
                  const std::vector<std::uint8_t>& samples, std::size_t channel, float count, float scroll, Color color) {
    if (count < 4 || color.a <= 0 || samples.size() / 4 < 4) return;
    const int n = std::min(static_cast<int>(count), static_cast<int>(samples.size() / 4));
    const float h = context.height;
    const float linePad = (style.lineWidth * 0.5F + style.aaSize * 2 + 1) / std::max(1.0F, h);
    const float pad = std::clamp(linePad + 0.04F, 0.06F, 0.18F) * h;
    const auto y = [&](int i) {
      const auto idx = std::min(static_cast<std::size_t>(i), samples.size() / 4 - 1);
      return h - pad - colorByte(samples[4 * idx + channel]) * (h - 2 * pad);
    };
    const float step = context.width / static_cast<float>(n - 3);
    // Keep even a sparse series within a path tile at fractional scales.
    const int parts = std::clamp(static_cast<int>(std::ceil(step * context.pixelScaleX / 768.0F)), 1, 64);
    const float dt = 1.0F / static_cast<float>(parts);
    std::vector<CubicSegment> segments;
    segments.reserve(static_cast<std::size_t>(n - 2) * static_cast<std::size_t>(parts));
    for (int i = 2; i < n; ++i) {
      const float from = y(i), to = y(i + 1);
      const float m1 = (to - y(i - 1)) * 0.25F, m2 = (y(i + 2) - from) * 0.25F;
      const float a = 2 * (from - to) + m1 + m2, b = 3 * (to - from) - 2 * m1 - m2;
      const auto value = [&](float t) { return ((a * t + b) * t + m1) * t + from; };
      const auto slope = [&](float t) { return (3 * a * t + 2 * b) * t + m1; };
      for (int part = 0; part < parts; ++part) {
        const float t = static_cast<float>(part) * dt, u = t + dt;
        const float x = (static_cast<float>(i - 2) + t) * step, dx = step * dt;
        segments.push_back({x, value(t), x + dx / 3, value(t) + slope(t) * dt / 3,
                            x + dx * 2 / 3, value(u) - slope(u) * dt / 3, x + dx, value(u)});
      }
    }
    backend.drawCurve(context, {.segments = segments,
                                .scrollX = step * std::clamp(scroll, 0.0F, 1.0F),
                                .baseline = h - pad,
                                .lineWidth = style.lineWidth + 2 * style.aaSize,
                                .fillOpacity = style.graphFillOpacity,
                                .color = color});
  }

} // namespace

GraphNode::~GraphNode() {
  if (m_textureManager != nullptr) {
    m_textureManager->unload(m_texture);
  }
}

void GraphNode::setData(
    TextureManager& textures, const float* primary, int primaryCount, const float* secondary, int secondaryCount,
    const float* tertiary, int tertiaryCount
) {
  if (m_textureManager != nullptr && m_textureManager != &textures) {
    m_textureManager->unload(m_texture);
    m_texCapacity = 0;
  }
  m_textureManager = &textures;

  const int newWidth = std::max({primaryCount + 1, secondaryCount + 1, tertiaryCount + 1, 4});

  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(newWidth) * 4, 0);
  for (int i = 0; i < newWidth; ++i) {
    float r = (i < primaryCount) ? primary[i] : (primaryCount > 0 ? primary[primaryCount - 1] : 0.0F);
    float g = (i < secondaryCount) ? secondary[i] : (secondaryCount > 0 ? secondary[secondaryCount - 1] : 0.0F);
    float b = (i < tertiaryCount) ? tertiary[i] : (tertiaryCount > 0 ? tertiary[tertiaryCount - 1] : 0.0F);
    const auto base = static_cast<std::size_t>(i) * 4;
    pixels[base] = static_cast<std::uint8_t>(std::clamp(r, 0.0F, 1.0F) * 255.0F);
    pixels[base + 1] = static_cast<std::uint8_t>(std::clamp(g, 0.0F, 1.0F) * 255.0F);
    pixels[base + 2] = static_cast<std::uint8_t>(std::clamp(b, 0.0F, 1.0F) * 255.0F);
    pixels[base + 3] = 255;
  }
  m_pixels = pixels;

  if (m_texture.id == 0 || newWidth > m_texCapacity) {
    if (!textures.replace(m_texture, pixels.data(), newWidth, 1, TextureDataFormat::Rgba, TextureFilter::Nearest)) {
      return;
    }
    m_texCapacity = newWidth;
  } else if (!textures.updateSubImage(m_texture, pixels.data(), 0, 0, newWidth, 1, TextureDataFormat::Rgba)) {
    return;
  }

  m_texWidth = newWidth;
  markPaintDirty();
}

void GraphNode::draw(RenderBackend& backend, const CustomDrawContext& context) const {
  if (!backend.supportsCustomPrograms()) {
    auto* curves = dynamic_cast<CurveBackend*>(&backend);
    if (!curves || context.width <= 0 || context.height <= 0) return;
    drawSeries(*curves, context, m_style, m_pixels, 0, m_style.count1, m_style.scroll1, m_style.lineColor1);
    drawSeries(*curves, context, m_style, m_pixels, 1, m_style.count2, m_style.scroll2, m_style.lineColor2);
    drawSeries(*curves, context, m_style, m_pixels, 2, m_style.count3, m_style.scroll3, m_style.lineColor3);
    return;
  }
  if (m_texture.id == 0) {
    return;
  }
  auto style = m_style;
  style.lineColor1.a *= context.opacity;
  style.lineColor2.a *= context.opacity;
  style.lineColor3.a *= context.opacity;
  style.graphFillOpacity *= context.opacity;
  auto& program = backend.extension<GraphProgram>();
  program.ensureInitialized();
  program.draw(
      m_texture.id, m_texWidth, context.surfaceWidth, context.surfaceHeight, context.width, context.height, style,
      context.transform
  );
}

void GraphNode::doInvalidateGpuResources(Renderer& renderer) {
  (void)renderer;
  if (m_textureManager == nullptr) {
    m_texture = {};
    m_texCapacity = 0;
    return;
  }

  if (m_texture.id != 0) {
    m_textureManager->unload(m_texture);
  }
  m_texture = {};
  m_texCapacity = 0;

  if (m_pixels.empty() || m_texWidth <= 0) {
    markPaintDirty();
    return;
  }

  if (m_textureManager->replace(
          m_texture, m_pixels.data(), m_texWidth, 1, TextureDataFormat::Rgba, TextureFilter::Nearest
      )) {
    m_texCapacity = m_texWidth;
  }
  markPaintDirty();
}
