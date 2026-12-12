#include "shell/render/cached_layer.h"

void CachedLayer::resize(RenderBackend& backend, std::uint32_t width, std::uint32_t height) {
  if (width == 0 || height == 0) {
    return;
  }

  if (m_width == width && m_height == height && valid()) {
    return;
  }

  m_width = width;
  m_height = height;
  m_framebuffer = backend.createFramebuffer(width, height);
  m_dirty = true;
}

TextureId CachedLayer::ensure(const RenderCallback& renderFn) {
  if (!m_dirty || !valid()) {
    return texture();
  }

  renderFn(*m_framebuffer);
  m_dirty = false;
  return texture();
}

TextureId CachedLayer::texture() const noexcept {
  if (m_framebuffer != nullptr && m_framebuffer->valid()) {
    return m_framebuffer->colorTexture();
  }
  return {};
}

void CachedLayer::destroy() {
  m_framebuffer.reset();
  m_width = 0;
  m_height = 0;
  m_dirty = true;
}

void CachedLayer::abandon() noexcept {
  if (m_framebuffer != nullptr) {
    m_framebuffer->abandon();
  }
  m_framebuffer.reset();
  m_width = 0;
  m_height = 0;
  m_dirty = true;
}
