#include "render/backend/zui_texture_manager.h"

#include "core/log.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>
#ifdef AILUNIA_HAVE_LZ4
#include <lz4.h>
#endif

namespace {

  constexpr Logger kLog("zui-tex");

  std::uint8_t toByte(float value) {
    const float scaled = std::clamp(value, 0.0F, 1.0F) * 255.0F;
    return static_cast<std::uint8_t>(std::lround(scaled));
  }

  void premultiplyInPlace(std::vector<std::uint8_t>& rgba) {
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
      const auto alpha = static_cast<std::uint32_t>(rgba[i + 3]);
      rgba[i] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(rgba[i]) * alpha + 127U) / 255U);
      rgba[i + 1] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(rgba[i + 1]) * alpha + 127U) / 255U);
      rgba[i + 2] = static_cast<std::uint8_t>((static_cast<std::uint32_t>(rgba[i + 2]) * alpha + 127U) / 255U);
    }
  }

  // Match zui Textures.store for single-level RGBA pictures. Unlike the
  // coverage mip step, each odd edge is repeated, including on a 1px axis.
  void fitAtlas(std::span<const std::uint8_t> src, ZuiTextureData& image) {
    while (std::max(image.width, image.height) > ZuiTextureData::kLargestAtlasSide) {
      const auto w = static_cast<std::size_t>(image.width);
      const auto h = static_cast<std::size_t>(image.height);
      const auto cols = (w + 1) / 2, rows = (h + 1) / 2;
      const auto bytes = cols * rows * 4;
      // After the first step every write precedes the next unread block.
      if (image.data.empty()) image.data.resize(bytes);
      for (std::size_t y = 0; y < rows; ++y) {
        const auto* top = src.data() + 2 * y * w * 4;
        const auto* bottom = 2 * y + 1 < h ? top + w * 4 : top;
        for (std::size_t x = 0; x < cols; ++x) {
          const auto left = 2 * x * 4, right = std::min(2 * x + 1, w - 1) * 4;
          for (std::size_t c = 0; c < 4; ++c) {
            const unsigned sum = top[left + c] + top[right + c] + bottom[left + c] + bottom[right + c];
            image.data[(y * cols + x) * 4 + c] = static_cast<std::uint8_t>((sum + 2) / 4);
          }
        }
      }
      image.data.resize(bytes);
      image.width = static_cast<int>(cols);
      image.height = static_cast<int>(rows);
      src = image.data;
    }
  }

} // namespace

ZuiTextureManager::ZuiTextureManager() = default;

std::shared_ptr<const ZuiTextureData>
ZuiTextureManager::prepareOpaque(std::span<const std::uint8_t> rgba, int width, int height) {
  if (width <= 0 || height <= 0 || rgba.size() != static_cast<std::uint64_t>(width) * height * 4) return {};
  ZuiTextureData backup{.width = width, .height = height};
  fitAtlas(rgba, backup);
#ifdef AILUNIA_HAVE_LZ4
  if (!backup.data.empty()) rgba = backup.data;
  // Skip small icons and keep the raw pixels if packing would save less than half.
  if (rgba.size() >= (1U << 20) && rgba.size() <= LZ4_MAX_INPUT_SIZE) {
    std::vector<std::uint8_t> packed(rgba.size() / 2);
    const int used = LZ4_compress_default(reinterpret_cast<const char*>(rgba.data()),
        reinterpret_cast<char*>(packed.data()), static_cast<int>(rgba.size()), static_cast<int>(packed.size()));
    if (used > 0) {
      packed.resize(used);
      backup.data = std::move(packed);
      backup.packed = true;
    }
  }
#endif
  if (backup.data.empty()) return {};
  return std::make_shared<ZuiTextureData>(std::move(backup));
}

const std::uint8_t* ZuiPicture::rgbaPixels(std::vector<std::uint8_t>& scratch) const {
  const auto& image = *source;
  const auto pixels = static_cast<std::size_t>(image.width) * image.height;
  const std::uint8_t* bytes = image.data.data();
  if (image.packed) {
#ifdef AILUNIA_HAVE_LZ4
    if (pixels > LZ4_MAX_INPUT_SIZE / 4 || image.data.size() > LZ4_MAX_INPUT_SIZE) return nullptr;
    const int size = static_cast<int>(pixels * 4);
    scratch.resize(size);
    if (LZ4_decompress_safe(reinterpret_cast<const char*>(bytes), reinterpret_cast<char*>(scratch.data()),
                            static_cast<int>(image.data.size()), size) != size) return nullptr;
    bytes = scratch.data();
#else
    return nullptr;
#endif
  }

  const bool alphaOnly = image.format == TextureDataFormat::Alpha;
  if (!alphaOnly && mode == ZuiTint::Multiply && tint == rgba(1, 1, 1, 1) && saturation == 1) return bytes;

  // For a packed image the decompressed scratch space doubles as the output.
  if (!image.packed) scratch.resize(pixels * 4);
  for (std::size_t i = 0; i < pixels; ++i) {
    const auto offset = i * 4;
    const float alpha = colorByte(bytes[alphaOnly ? i : offset + 3]);
    float r = alphaOnly ? alpha : colorByte(bytes[offset]);
    float g = alphaOnly ? alpha : colorByte(bytes[offset + 1]);
    float b = alphaOnly ? alpha : colorByte(bytes[offset + 2]);
    float coverage = alpha;
    if (mode != ZuiTint::Multiply) {
      // The source is already premultiplied. Multiplying by alpha again would darken soft edges.
      if (mode == ZuiTint::LuminanceMask) coverage = 0.299F * r + 0.587F * g + 0.114F * b;
      r = g = b = coverage;
    } else if (saturation != 1) {
      const float luma = 0.2126F * r + 0.7152F * g + 0.0722F * b;
      r = std::lerp(luma, r, saturation);
      g = std::lerp(luma, g, saturation);
      b = std::lerp(luma, b, saturation);
    }
    scratch[offset] = toByte(r * tint.r * tint.a);
    scratch[offset + 1] = toByte(g * tint.g * tint.a);
    scratch[offset + 2] = toByte(b * tint.b * tint.a);
    scratch[offset + 3] = toByte(coverage * tint.a);
  }
  return scratch.data();
}

TextureHandle ZuiTextureManager::loadOpaque(const ZuiTextureData& backup) {
  const std::scoped_lock lock(m_mutex);
  if (backup.data.empty() || backup.width <= 0 || backup.height <= 0) return {};
  if (!backup.packed && backup.data.size() != static_cast<std::uint64_t>(backup.width) * backup.height * 4) return {};
  return addRecord(backup);
}

ZuiTextureManager::~ZuiTextureManager() { cleanup(); }

TextureHandle ZuiTextureManager::addRecord(Record record) {
  rebuildBaseKey(record);
  auto source = std::make_shared<Record>(std::move(record));
  std::uint32_t index = 0;
  if (!m_free.empty()) {
    index = m_free.back();
    m_free.pop_back();
    m_records[index] = std::move(source);
  } else {
    index = static_cast<std::uint32_t>(m_records.size());
    m_records.push_back(std::move(source));
  }

  const Record& stored = *m_records[index];

  return TextureHandle{
      .id = TextureId{index + 1},
      .width = stored.width,
      .height = stored.height,
      .sourceWidth = stored.width,
      .sourceHeight = stored.height,
      .generation = m_generation,
  };
}

void ZuiTextureManager::rebuildBaseKey(Record& record) {
  // All texture managers on the same Wayland display share a zui atlas.
  static std::atomic<std::uint64_t> nextRevision{1};
  record.baseKey = std::format("t{:x}", nextRevision.fetch_add(1, std::memory_order_relaxed));
}

TextureHandle ZuiTextureManager::loadFromRgba(const std::uint8_t* data, int width, int height, bool mipmap) {
  const std::scoped_lock lock(m_mutex);
  (void)mipmap;
  if (data == nullptr || width <= 0 || height <= 0) {
    return {};
  }

  Record record;
  record.width = width;
  record.height = height;
  record.format = TextureDataFormat::Rgba;
  const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  record.data.assign(data, data + pixels * 4U);
  premultiplyInPlace(record.data);
  return addRecord(std::move(record));
}

TextureHandle ZuiTextureManager::loadFromRaw(
    const std::uint8_t* data, std::size_t size, int width, int height, int stride, PixmapFormat format,
    bool mipmap
) {
  const std::scoped_lock lock(m_mutex);
  (void)mipmap;
  if (data == nullptr || size == 0 || width <= 0 || height <= 0) {
    return {};
  }

  const std::size_t channels = (format == PixmapFormat::RGB || format == PixmapFormat::BGR) ? 3U : 4U;
  const auto widthSize = static_cast<std::size_t>(width);
  const auto heightSize = static_cast<std::size_t>(height);
  const std::size_t minStride = widthSize * channels;
  const std::size_t actualStride = stride > 0 ? static_cast<std::size_t>(stride) : minStride;
  if (actualStride < minStride) {
    kLog.warn("zui texture: raw pixmap stride too small: width={} channels={} stride={}", width, channels, stride);
    return {};
  }
  const std::size_t required = (heightSize - 1U) * actualStride + minStride;
  if (size < required) {
    kLog.warn("zui texture: raw pixmap buffer too small: width={} height={} stride={}", width, height, stride);
    return {};
  }

  Record record;
  record.width = width;
  record.height = height;
  record.format = TextureDataFormat::Rgba;
  record.data.resize(widthSize * heightSize * 4U);

  for (int y = 0; y < height; ++y) {
    const std::uint8_t* row = data + static_cast<std::size_t>(y) * actualStride;
    std::uint8_t* out = record.data.data() + static_cast<std::size_t>(y) * widthSize * 4U;
    for (int x = 0; x < width; ++x) {
      const std::uint8_t* src = row + static_cast<std::size_t>(x) * channels;
      std::uint8_t* dst = out + static_cast<std::size_t>(x) * 4U;
      switch (format) {
      case PixmapFormat::RGBA:
        dst[0] = src[0];
        dst[1] = src[1];
        dst[2] = src[2];
        dst[3] = src[3];
        break;
      case PixmapFormat::BGRA:
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = src[3];
        break;
      case PixmapFormat::ARGB:
        dst[0] = src[1];
        dst[1] = src[2];
        dst[2] = src[3];
        dst[3] = src[0];
        break;
      case PixmapFormat::RGB:
        dst[0] = src[0];
        dst[1] = src[1];
        dst[2] = src[2];
        dst[3] = 255;
        break;
      case PixmapFormat::BGR:
        dst[0] = src[2];
        dst[1] = src[1];
        dst[2] = src[0];
        dst[3] = 255;
        break;
      }
    }
  }

  premultiplyInPlace(record.data);
  return addRecord(std::move(record));
}

TextureHandle ZuiTextureManager::loadFromPixels(
    const std::uint8_t* data, int width, int height, TextureDataFormat format, TextureFilter filter, bool mipmap
) {
  const std::scoped_lock lock(m_mutex);
  (void)filter;
  (void)mipmap;
  if (data == nullptr || width <= 0 || height <= 0) {
    return {};
  }

  const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  Record record;
  record.width = width;
  record.height = height;
  record.format = format;

  switch (format) {
  case TextureDataFormat::Rgba:
    // Cairo text and the text/glyph renderers hand us premultiplied RGBA.
    record.data.assign(data, data + pixels * 4U);
    break;
  case TextureDataFormat::Alpha:
    record.data.assign(data, data + pixels);
    break;
  case TextureDataFormat::LuminanceAlpha:
    record.format = TextureDataFormat::Rgba;
    record.data.resize(pixels * 4U);
    for (std::size_t i = 0; i < pixels; ++i) {
      const std::uint8_t luminance = data[i * 2U];
      const std::uint8_t alpha = data[i * 2U + 1U];
      record.data[i * 4U] = luminance;
      record.data[i * 4U + 1U] = luminance;
      record.data[i * 4U + 2U] = luminance;
      record.data[i * 4U + 3U] = alpha;
    }
    premultiplyInPlace(record.data);
    break;
  }

  return addRecord(std::move(record));
}

TextureHandle ZuiTextureManager::createEmpty(int width, int height, TextureDataFormat format, TextureFilter filter) {
  const std::scoped_lock lock(m_mutex);
  (void)filter;
  if (width <= 0 || height <= 0) {
    return {};
  }

  Record record;
  record.width = width;
  record.height = height;
  record.format = format;
  const auto pixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  record.data.assign(pixels * (format == TextureDataFormat::Alpha ? 1U : 4U), 0U);
  return addRecord(std::move(record));
}

bool ZuiTextureManager::replace(
    TextureHandle& handle, const std::uint8_t* data, int width, int height, TextureDataFormat format,
    TextureFilter filter, bool mipmap
) {
  const std::scoped_lock lock(m_mutex);
  TextureHandle next = loadFromPixels(data, width, height, format, filter, mipmap);
  if (!next.valid()) {
    return false;
  }
  unload(handle);
  handle = next;
  return true;
}

bool ZuiTextureManager::updateSubImage(
    TextureHandle& handle, const std::uint8_t* data, int x, int y, int width, int height, TextureDataFormat format
) {
  const std::scoped_lock lock(m_mutex);
  if (!handle.valid() || handle.generation != m_generation || data == nullptr || x < 0 || y < 0 || width <= 0
      || height <= 0 || width > handle.width - x || height > handle.height - y) {
    return false;
  }

  const auto index = handle.id.value() - 1U;
  if (index >= m_records.size() || !m_records[index]) return false;
  auto& record = m_records[index];
  if (format != record->format || width > record->width - x || height > record->height - y) return false;
  const int channels = format == TextureDataFormat::Alpha ? 1 : 4;
  if (record->packed) {
    std::vector<std::uint8_t> expanded;
    if (!ZuiPicture{.key = {}, .source = record}.rgbaPixels(expanded)) return false;
    auto fresh = std::make_shared<Record>();
    fresh->width = record->width;
    fresh->height = record->height;
    fresh->data = std::move(expanded);
    record = std::move(fresh);
  } else if (record.use_count() > 1) {
    // A recorded layer still needs the previous pixels if its atlas entry is evicted.
    record = std::make_shared<Record>(*record);
  } else {
    // Retire the previous atlas key even for in-place streams. Move the buffer,
    // so only the revision identity changes when no layer needs a snapshot.
    record = std::make_shared<Record>(std::move(*record));
  }

  for (int row = 0; row < height; ++row) {
    std::uint8_t* dst = record->data.data()
        + ((static_cast<std::size_t>(y + row) * static_cast<std::size_t>(record->width)
            + static_cast<std::size_t>(x))
           * static_cast<std::size_t>(channels));
    const std::uint8_t* src = data + static_cast<std::size_t>(row) * static_cast<std::size_t>(width) * channels;
    std::memcpy(dst, src, static_cast<std::size_t>(width) * channels);
  }

  rebuildBaseKey(*record);
  m_released.store(true, std::memory_order_relaxed);
  return true;
}

void ZuiTextureManager::unload(TextureHandle& handle) {
  const std::scoped_lock lock(m_mutex);
  if (handle.id.valid() && handle.generation == m_generation) {
    const auto index = static_cast<std::size_t>(handle.id.value() - 1U);
    if (index < m_records.size() && m_records[index]) {
      m_records[index].reset();
      m_released.store(true, std::memory_order_relaxed);
      m_free.push_back(static_cast<std::uint32_t>(index));
    }
  }
  handle = {};
}

void ZuiTextureManager::cleanup() {
  const std::scoped_lock lock(m_mutex);
  m_records.clear();
  m_free.clear();
  m_released.store(true, std::memory_order_relaxed);
}

void ZuiTextureManager::abandonGpuResources() noexcept {
  const std::scoped_lock lock(m_mutex);
  ++m_generation;
  m_records.clear();
  m_free.clear();
}

std::optional<ZuiPicture> ZuiTextureManager::picture(TextureId id, Color tint, ZuiTint mode, float saturation) const {
  const std::scoped_lock lock(m_mutex);
  const auto index = id.value() - 1U;
  if (!id.valid() || index >= m_records.size() || !m_records[index]) return std::nullopt;
  const auto& record = m_records[index];
  ZuiPicture picture{.key = record->baseKey, .source = record};
  if (mode == ZuiTint::Multiply && tint == rgba(1, 1, 1, 1) && saturation == 1) return picture;

  const auto r = toByte(tint.r), g = toByte(tint.g), b = toByte(tint.b), a = toByte(tint.a);
  const auto sat = toByte(saturation);
  picture.key = std::format("{}.{:x}{:02x}{:02x}{:02x}{:02x}{:02x}",
                            record->baseKey, static_cast<int>(mode), r, g, b, a, sat);
  picture.tint = rgba(colorByte(r), colorByte(g), colorByte(b), colorByte(a));
  picture.mode = mode;
  picture.saturation = colorByte(sat);
  return picture;
}
