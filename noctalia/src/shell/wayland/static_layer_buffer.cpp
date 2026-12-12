#include "shell/wayland/static_layer_buffer.h"

#include "core/log.h"
#include "shell/wayland/layer_surface.h"

#include <new>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace {

  constexpr Logger kLog("static-layer");

  wl_buffer* createBuffer(
      wl_shm* shm, std::uint32_t width, std::uint32_t height, const StaticLayerBuffer::Painter& paint
  ) {
    // Keep this fast path small, including when a compositor suggests an
    // unexpected size. Larger layers use the regular renderer.
    constexpr std::uint32_t kMaxExtent = 1024;
    if (shm == nullptr || width == 0 || height == 0 || width > kMaxExtent || height > kMaxExtent) {
      return nullptr;
    }

    const auto stride = static_cast<std::int32_t>(width * 4U);
    const auto bytes = stride * static_cast<std::int32_t>(height);
    std::vector<std::uint32_t> pixels;
    if (paint) {
      try {
        pixels.resize(static_cast<std::size_t>(width) * height);
        paint(pixels, width);
      } catch (const std::bad_alloc&) {
        return nullptr;
      }
    }

    const int fd = memfd_create("noctalia-static-layer", MFD_CLOEXEC);
    if (fd < 0) {
      return nullptr;
    }
    // A fresh, truncated memfd is already transparent. A short write is a
    // failed allocation: never publish an incomplete buffer to the compositor.
    const bool ready = pixels.empty() ? ftruncate(fd, bytes) == 0
                                     : write(fd, pixels.data(), static_cast<std::size_t>(bytes)) == bytes;
    wl_shm_pool* pool = ready ? wl_shm_create_pool(shm, fd, bytes) : nullptr;
    close(fd);
    if (pool == nullptr) {
      return nullptr;
    }
    auto* buffer = wl_shm_pool_create_buffer(
        pool, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height), stride, WL_SHM_FORMAT_ARGB8888
    );
    wl_shm_pool_destroy(pool);
    return buffer;
  }
} // namespace

StaticLayerBuffer::~StaticLayerBuffer() { reset(); }

void StaticLayerBuffer::reset() {
  if (m_buffer != nullptr) {
    wl_buffer_destroy(m_buffer);
    m_buffer = nullptr;
  }
}

bool StaticLayerBuffer::present(LayerSurface& surface, wl_shm* shm, const Painter& paint) {
  auto* target = surface.wlSurface();
  const auto width = surface.width();
  const auto height = surface.height();
  const auto scale = surface.effectiveBufferScale();
  if (!surface.isRunning() || target == nullptr || width == 0 || height == 0) {
    return true;
  }
  if (m_buffer != nullptr && width == m_width && height == m_height && scale == m_scale) {
    // Apply the acknowledged configure without reattaching an in-use buffer.
    wl_surface_commit(target);
    return true;
  }

  const auto bw = surface.bufferWidthFor(width);
  const auto bh = surface.bufferHeightFor(height);
  auto* next = createBuffer(shm, bw, bh, paint);
  if (next == nullptr) {
    reset();
    kLog.warn("{}: cannot create {}x{} SHM buffer, using renderer", surface.debugName(), bw, bh);
    return false;
  }

  // The existing viewport belongs to Surface. Crop against the actual new
  // buffer only once it is ready, so a failure keeps the old viewport intact.
  surface.renderTarget().beforePresent(bw, bh);
  wl_surface_attach(target, next, 0, 0);
  wl_surface_damage(target, 0, 0, static_cast<std::int32_t>(width), static_cast<std::int32_t>(height));
  wl_surface_commit(target);

  // The compositor may still read the previous storage. Its fd is never
  // written again, so destroying our old proxy needs no release round trip.
  reset();
  m_buffer = next;
  m_width = width;
  m_height = height;
  m_scale = scale;
  return true;
}
