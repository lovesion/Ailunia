#pragma once

#include "render/core/color.h"
#include "render/core/texture_manager.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

// A layer may replay this revision after the texture slot has been updated or reused.
struct ZuiTextureData {
  static constexpr int kLargestAtlasSide = 1024;
  int width = 0;
  int height = 0;
  TextureDataFormat format = TextureDataFormat::Rgba;
  std::vector<std::uint8_t> data;
  bool packed = false;
  std::string baseKey;
};

enum class ZuiTint { Multiply, LuminanceMask, AlphaMask };

// No extra pixel buffer per tint. Materialize only on an atlas miss.
struct ZuiPicture {
  enum class Sampling { Atlas, Exact, Repeat };
  std::string key;
  std::shared_ptr<const ZuiTextureData> source;
  Color tint = rgba(1, 1, 1, 1);
  ZuiTint mode = ZuiTint::Multiply;
  float saturation = 1;
  Sampling sampling = Sampling::Atlas;
  [[nodiscard]] const std::uint8_t* rgbaPixels(std::vector<std::uint8_t>& scratch) const;
};

// Texture manager for the zui backend. It never talks to OpenGL: pixels stay
// on the CPU until a draw call uploads them through the C ABI. That is enough
// for the M1 path (text is still rasterized by Cairo, then submitted as a
// picture) and removes the GLES texture dependency from the renderer.
class ZuiTextureManager final : public TextureManager {
public:
  ZuiTextureManager();
  ~ZuiTextureManager() override;

  ZuiTextureManager(const ZuiTextureManager&) = delete;
  ZuiTextureManager& operator=(const ZuiTextureManager&) = delete;

  [[nodiscard]] TextureHandle
  loadFromRgba(const std::uint8_t* data, int width, int height, bool mipmap = false) override;
  [[nodiscard]] TextureHandle loadFromRaw(
      const std::uint8_t* data, std::size_t size, int width, int height, int stride, PixmapFormat format,
      bool mipmap = false
  ) override;
  [[nodiscard]] TextureHandle loadFromPixels(
      const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) override;
  [[nodiscard]] TextureHandle
  createEmpty(int width, int height, TextureDataFormat format, TextureFilter filter = TextureFilter::Linear) override;
  bool replace(
      TextureHandle& handle, const std::uint8_t* data, int width, int height, TextureDataFormat format,
      TextureFilter filter = TextureFilter::Linear, bool mipmap = false
  ) override;
  bool updateSubImage(
      TextureHandle& handle, const std::uint8_t* data, int x, int y, int width, int height, TextureDataFormat format
  ) override;
  void unload(TextureHandle& handle) override;
  void cleanup() override;
  void abandonGpuResources() noexcept override;
  void probeExtensions() override {}

  [[nodiscard]] std::optional<ZuiPicture> picture(
      TextureId id, Color tint, ZuiTint mode = ZuiTint::Multiply, float saturation = 1.0F
  ) const;
  // The file decoder prepares an optional, smaller replay copy for opaque wallpapers.
  [[nodiscard]] static std::shared_ptr<const ZuiTextureData>
  prepareOpaque(std::span<const std::uint8_t> rgba, int width, int height);
  [[nodiscard]] TextureHandle loadOpaque(const ZuiTextureData& backup);
  // Defer atlas work to the render thread and a live target, even when the last unload is followed by no upload.
  bool takeReleases() noexcept { return m_released.exchange(false, std::memory_order_relaxed); }

private:
  using Record = ZuiTextureData;
  [[nodiscard]] TextureHandle addRecord(Record record);
  static void rebuildBaseKey(Record& record);

  std::vector<std::shared_ptr<Record>> m_records;
  std::vector<std::uint32_t> m_free;
  std::uint64_t m_generation = 1;
  std::atomic_bool m_released = false;
  mutable std::recursive_mutex m_mutex;
};
