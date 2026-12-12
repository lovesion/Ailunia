#pragma once

#include <cstdint>
#include <functional>
#include <span>

class LayerSurface;
struct wl_buffer;
struct wl_shm;

// One immutable ARGB8888 buffer per small layer. The layer owns the role,
// input region and scale protocol. An empty painter gives transparent pixels.
class StaticLayerBuffer {
public:
  using Painter = std::function<void(std::span<std::uint32_t>, std::uint32_t stride)>;

  StaticLayerBuffer() = default;
  ~StaticLayerBuffer();
  StaticLayerBuffer(const StaticLayerBuffer&) = delete;
  StaticLayerBuffer& operator=(const StaticLayerBuffer&) = delete;

  [[nodiscard]] bool present(LayerSurface& surface, wl_shm* shm, const Painter& paint = {});
  void reset();

private:
  wl_buffer* m_buffer = nullptr;
  std::uint32_t m_width = 0;
  std::uint32_t m_height = 0;
  float m_scale = 0.0F;
};
