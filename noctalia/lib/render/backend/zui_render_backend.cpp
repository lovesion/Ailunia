#include "render/backend/zui_render_backend.h"

#include "core/log.h"
#include "render/render_target.h"
#include "render/scene/custom_draw_node.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <functional>
#include <iterator>
#include <numbers>
#include <wayland-client.h>

namespace {

  constexpr Logger kLog("zui");
  constexpr Color kWhite = rgba(1.0F, 1.0F, 1.0F, 1.0F);
  constexpr float kTurn = 2.0F * std::numbers::pi_v<float>;
  constexpr int kPageSide = 1024;
  constexpr std::uint64_t kPictureBudget = 192ULL << 20U;
  constexpr std::uint64_t kTrimIntervalNs = 5'000'000'000ULL;

  // zui measures clockwise from up. Noctalia gradients run left to right
  // or top to bottom.
  constexpr float gradientAngle(GradientDirection direction) {
    return direction == GradientDirection::Horizontal ? 90.0F : 180.0F;
  }

  // Per-axis second moment of the normalized kernel in BlurProgram.
  // filter.frag uses the same weights at radius 12, stepping by reach / 12.
  double blurVariance(double radius) {
    double sum = 1.0;
    double moment = 0.0;
    for (int i = 1; i <= 40 && i <= radius; ++i) {
      const double weight = 2.0 * std::exp(-2.0 * i * i / (radius * radius));
      sum += weight;
      moment += i * i * weight;
    }
    return moment / sum;
  }

  bool traceLayers() {
    static const bool enabled = std::getenv("NOCTALIA_ZUI_LAYER_TRACE") != nullptr;
    return enabled;
  }

  void copyKey(char* destination, std::size_t size, const std::string& key) {
    const std::size_t length = std::min(key.size(), size - 1U);
    std::memcpy(destination, key.data(), length);
    destination[length] = '\0';
  }

  ailunia_zui_color toAbiColor(const Color& color) {
    return ailunia_zui_color{color.r, color.g, color.b, color.a};
  }

  bool validImageExtent(const RenderImageDraw& draw) {
    return draw.width > 0 && draw.height > 0 && std::isfinite(draw.width) && std::isfinite(draw.height);
  }

  void setImageFit(const RenderImageDraw& draw, ZuiPicture& picture, ailunia_zui_command& command) {
    if (draw.fitMode == RenderImageFitMode::Repeat && draw.textureWidth > 0 && draw.textureHeight > 0
        && std::isfinite(draw.textureWidth) && std::isfinite(draw.textureHeight)) {
      // The atlas may store fewer pixels than the original source. Keep
      // the logical period independent of that storage and of output scale.
      picture.key.insert(0, 1, 'r');
      picture.sampling = ZuiPicture::Sampling::Repeat;
      command.fit = AILUNIA_ZUI_FIT_REPEAT;
      command.clip.width = draw.textureWidth;
      command.clip.height = draw.textureHeight;
      return;
    }
    command.fit = draw.fitMode == RenderImageFitMode::Cover
        ? AILUNIA_ZUI_FIT_COVER
        : (draw.fitMode == RenderImageFitMode::Contain ? AILUNIA_ZUI_FIT_CONTAIN : AILUNIA_ZUI_FIT_FILL);
  }

  class ZuiFramebuffer final : public RenderFramebuffer {
  public:
    ZuiFramebuffer(
        std::uint32_t width, std::uint32_t height, TextureId texture, std::function<void()> destroy
    )
        : m_width(width), m_height(height), m_texture(texture), m_destroy(std::move(destroy)) {}

    ~ZuiFramebuffer() override { abandon(); }

    bool valid() const noexcept override { return m_valid; }
    TextureId colorTexture() const noexcept override { return m_valid ? m_texture : TextureId{}; }
    bool colorTextureYInverted() const noexcept override { return false; }
    std::uint32_t width() const noexcept override { return m_width; }
    std::uint32_t height() const noexcept override { return m_height; }

    void abandon() noexcept override {
      if (m_destroy) {
        m_destroy();
        m_destroy = nullptr;
      }
      m_valid = false;
    }

  private:
    std::uint32_t m_width = 0;
    std::uint32_t m_height = 0;
    TextureId m_texture;
    std::function<void()> m_destroy;
    bool m_valid = true;
  };

} // namespace

// ── ZuiSurfaceTarget ────────────────────────────────────────────────────────

ZuiSurfaceTarget::ZuiSurfaceTarget(wl_surface* surface) : m_wlSurface(surface) {}

ZuiSurfaceTarget::~ZuiSurfaceTarget() { destroy(); }

void ZuiSurfaceTarget::resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) {
  if (m_handle == nullptr) {
    m_width = bufferWidth;
    m_height = bufferHeight;
    return;
  }
  // Surface::resizeRenderTarget() calls this when the configure size changes;
  // the canvas must follow, or zui keeps presenting the old swapchain extent.
  (void)ensure(bufferWidth, bufferHeight, m_scale > 0.0F ? m_scale : 1.0F);
}

void ZuiSurfaceTarget::destroy() {
#ifdef AILUNIA_CPU_RENDERER
  decltype(m_frameCommands){}.swap(m_frameCommands);
  decltype(m_frameQuads){}.swap(m_frameQuads);
#endif
  if (m_handle != nullptr) {
    ailunia_zui_destroy(m_handle);
    m_handle = nullptr;
    m_atlasGeneration = 0;
  }
  m_wlSurface = nullptr;
  m_width = 0;
  m_height = 0;
}

bool ZuiSurfaceTarget::isReady() const noexcept { return m_wlSurface != nullptr; }

bool ZuiSurfaceTarget::ensure(std::uint32_t bufferWidth, std::uint32_t bufferHeight, float scale) {
  if (m_wlSurface == nullptr || bufferWidth == 0 || bufferHeight == 0) {
    return false;
  }
  if (!(scale > 0.0F) || !std::isfinite(scale)) {
    scale = 1.0F;
  }

  if (m_handle == nullptr) {
    const ailunia_zui_surface surface{
        .display = wl_proxy_get_display(reinterpret_cast<wl_proxy*>(m_wlSurface)),
        .surface = m_wlSurface,
    };
    int status = AILUNIA_ZUI_OK;
    m_handle = ailunia_zui_create(
        &surface, ailunia_zui_size{bufferWidth, bufferHeight, scale}, &status
    );
    if (m_handle == nullptr) {
      if (!m_createFailedLogged) {
        kLog.warn("zui: cannot create canvas for wl_surface (status {}); will retry", status);
        m_createFailedLogged = true;
      }
      return false;
    }
    m_createFailedLogged = false;
    m_atlasGeneration = ailunia_zui_atlas_generation(m_handle);
    m_width = bufferWidth;
    m_height = bufferHeight;
    m_scale = scale;
    return true;
  }

  if (m_width != bufferWidth || m_height != bufferHeight || m_scale != scale) {
    const int status =
        ailunia_zui_resize(m_handle, ailunia_zui_size{bufferWidth, bufferHeight, scale});
    if (status != AILUNIA_ZUI_OK) {
      kLog.warn("zui: canvas resize failed (status {})", status);
      return false;
    }
    m_width = bufferWidth;
    m_height = bufferHeight;
    m_scale = scale;
  }
  return true;
}

// ── ZuiRenderBackend ────────────────────────────────────────────────────────

bool ZuiRenderBackend::usePicture(const ZuiPicture& picture) {
  if (Layer* layer = currentLayer()) {
    // Capture the revision, not the mutable slot. A nested replay copies this
    // reference to its parent and can repopulate the atlas after a trim.
    layer->pictures.push_back(picture);
    return true;
  }
  auto* handle = m_target->handle();
  if (ailunia_zui_picture_present(handle, picture.key.c_str()) == 1) return true;

  std::vector<std::uint8_t> scratch;
  const auto* pixels = picture.rgbaPixels(scratch);
  if (!pixels) return false;
  auto upload = ailunia_zui_picture;
  if (picture.sampling == ZuiPicture::Sampling::Exact) upload = ailunia_zui_picture_exact;
  if (picture.sampling == ZuiPicture::Sampling::Repeat) upload = ailunia_zui_picture_repeat;
  const int status = upload(
      handle, picture.key.c_str(), static_cast<std::uint32_t>(picture.source->width),
      static_cast<std::uint32_t>(picture.source->height), pixels
  );
  if (status != AILUNIA_ZUI_OK) {
    kLog.warn("zui: picture upload failed for {} (status {})", picture.key, status);
    return false;
  }
  m_uploaded.insert_or_assign(picture.key, picture.source);
  return true;
}

ZuiRenderBackend::~ZuiRenderBackend() { cleanup(); }

void ZuiRenderBackend::initialize(GlSharedContext& shared) {
  (void)shared;
#ifdef AILUNIA_CPU_RENDERER
  kLog.info("renderer: zui (Cairo CPU, Wayland SHM, C ABI {})", ailunia_zui_abi_version());
#else
  kLog.info("renderer: zui {} (Vulkan, C ABI {})", ailunia_zui_zui_version(), ailunia_zui_abi_version());
#endif
}

void ZuiRenderBackend::cleanup() {
  m_textures.cleanup();
  m_commands.clear();
  m_quads.clear();
  m_layers.clear();
  resetGlyphAtlas(0);
  m_uploaded.clear();
  m_recordingLayer = 0;
  m_target = nullptr;
  m_scissorOpen = false;
  if (m_lavapipe != nullptr) {
    dlclose(m_lavapipe);
    m_lavapipe = nullptr;
  }
}

bool ZuiRenderBackend::makeCurrent(RenderTarget& target) {
  auto* surface = dynamic_cast<ZuiSurfaceTarget*>(target.surfaceTarget());
  if (surface == nullptr) {
    return false;
  }
  if (!surface->ensure(target.bufferWidth(), target.bufferHeight(), target.contentScale())) {
    return false;
  }
  if (m_atlasGeneration != surface->atlasGeneration()) {
    resetGlyphAtlas(surface->atlasGeneration());
#ifdef RTLD_NOLOAD
    // Lavapipe can leave a fresh JIT mapping behind on every unload after
    // drawing. Keep only the already loaded module until renderer cleanup.
    // The last surface still releases its atlas, VkDevice and VkInstance.
    if (m_lavapipe == nullptr && ailunia_zui_uses_lavapipe(surface->handle())) {
      m_lavapipe = dlopen("libvulkan_lvp.so", RTLD_NOLOAD | RTLD_LAZY | RTLD_LOCAL);
    }
#endif
  }
  m_target = surface;
  return true;
}

bool ZuiRenderBackend::makeCurrentNoSurface() { return true; }

bool ZuiRenderBackend::beginFrame(RenderTarget& target) {
  if (!makeCurrent(target)) {
    return false;
  }

  m_canReleaseSwapchain = target.releaseSwapchainWhenIdle();
#ifdef AILUNIA_CPU_RENDERER
  if (m_target->m_frameCommands.capacity()) {
    m_commands.swap(m_target->m_frameCommands);
    m_quads.swap(m_target->m_frameQuads);
  }
#endif
  m_commands.clear();
  m_quads.clear();
  m_nextTag = 1;
  m_scissorOpen = false;
  m_recordingLayer = 0;
  for (auto& [id, layer] : m_layers) {
    (void)id;
    layer.recording = false;
  }
  m_background = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  return true;
}

void ZuiRenderBackend::endFrame(RenderTarget& target) {
  closeScissor();
  if (m_target == nullptr) {
    return;
  }

  target.beforePresent(target.bufferWidth(), target.bufferHeight());
  ailunia_zui_set_idle_release(m_target->handle(), m_canReleaseSwapchain);

  const std::uint64_t now = ailunia_zui_now_ns();
  bool presented = false;
  for (int attempt = 0; attempt < 4; ++attempt) {
    ailunia_zui_frame frame{};
    const int status = ailunia_zui_submit(
        m_target->handle(), now, m_commands.empty() ? nullptr : m_commands.data(), m_commands.size(),
        m_quads.empty() ? nullptr : m_quads.data(), m_quads.size(), toAbiColor(m_background), &frame
    );
    // A skipped command and a buffer commit are independent. Also honor
    // older shims which could report UNSUPPORTED after a successful present.
    presented = presented || frame.drawn != 0;
    if (status == AILUNIA_ZUI_SUBMIT_PARTIAL) {
      if (!m_partialFrameLogged) {
        kLog.warn("zui: skipped unsupported draw commands");
        m_partialFrameLogged = true;
      }
    } else if (status != AILUNIA_ZUI_OK) {
      if (!m_submitErrorLogged) {
        kLog.warn("zui: submit failed (status {})", status);
        m_submitErrorLogged = true;
      }
      break;
    }
    if (!frame.more) {
      break;
    }
  }

  // zui skips the swapchain present when a frame produced no damage, so no
  // wl_surface commit happens. Surface::render() requests a frame callback
  // before drawing and every animation tick waits for it; without a commit the
  // callback never arrives and the surface's frame loop stalls for good (the
  // lock-screen cover transition is one such case). Flush the callback state.
  if (!presented && m_target->wlSurface() != nullptr) {
    target.presentFailed();
    wl_surface_commit(m_target->wlSurface());
  }

  const bool trim = now - m_lastTrimNs >= kTrimIntervalNs;
  if (m_textures.takeReleases() || m_checkPictures || trim) {
    std::erase_if(m_iconMasks, [](const auto& entry) { return entry.second.source.expired(); });
    // All our surfaces share this atlas. Drop obsolete revisions after submission,
    // never from a decoder thread or through a previously destroyed surface.
    std::erase_if(m_uploaded, [&](const auto& entry) {
      if (!entry.second.expired()) return false;
      ailunia_zui_picture_drop(m_target->handle(), entry.first.c_str());
      return true;
    });
    m_checkPictures = false;
  }
  if (trim) {
    m_lastTrimNs = now;
    ailunia_zui_memory memory{};
    ailunia_zui_picture_trim(m_target->handle(), kPictureBudget);
    ailunia_zui_memory_info(m_target->handle(), &memory);
    kLog.debug(
        "atlas: pictures={} MiB glyphs={} MiB paths={} MiB layers={} MiB chunks={}",
        memory.pictures >> 20U, memory.glyphs >> 20U, memory.paths >> 20U, memory.layers >> 20U,
        memory.chunks
    );
  }

  m_commands.clear();
  m_quads.clear();
#ifdef AILUNIA_CPU_RENDERER
  // Keep small streams shared. Large scratch buffers are reused on every
  // animation tick, then released with their owner even if the bar stays up.
  if (m_commands.capacity() * sizeof(ailunia_zui_command)
      + m_quads.capacity() * sizeof(ailunia_zui_quad) > 64 * 1024) {
    m_commands.swap(m_target->m_frameCommands);
    m_quads.swap(m_target->m_frameQuads);
  }
#endif
  m_target = nullptr;
}

RenderGraphicsResetStatus ZuiRenderBackend::graphicsResetStatus() {
  return RenderGraphicsResetStatus::NoError;
}

void ZuiRenderBackend::invalidateGpuResources() {}

void ZuiRenderBackend::abandonAfterGraphicsReset() noexcept {
  m_textures.abandonGpuResources();
  resetGlyphAtlas(0);
}

void ZuiRenderBackend::resetGlyphAtlas(std::uint64_t generation) noexcept {
  m_atlasGeneration = generation;
  m_glyphPages.clear();
  m_iconMasks.clear();
  m_iconTexels = 0;
  m_shadowPatches.clear();
  m_shadowTexels = 0;

  // Glyph commands retain page coordinates. Pictures retain their source
  // and paths retain their curves, so layers containing only those can replay.
  for (auto it = m_layers.begin(); it != m_layers.end();) {
    auto& layer = (it++)->second; // abandon() erases this entry.
    if (std::ranges::any_of(layer.commands, [](const auto& cmd) { return cmd.kind == AILUNIA_ZUI_COMMAND_GLYPHS; })) {
      layer.framebuffer->abandon();
    }
  }
}

std::unique_ptr<RenderSurfaceTarget> ZuiRenderBackend::createSurfaceTarget(wl_surface* surface) {
  return std::make_unique<ZuiSurfaceTarget>(surface);
}

std::unique_ptr<RenderFramebuffer>
ZuiRenderBackend::createFramebuffer(std::uint32_t width, std::uint32_t height) {
  if (width == 0 || height == 0) {
    return std::make_unique<ZuiFramebuffer>(width, height, TextureId{}, [] {});
  }
  const std::uint32_t id = m_nextLayerId++;
  Layer layer;
  layer.id = id;
  layer.texture = TextureId{0x80000000U | id};
  layer.width = static_cast<int>(width);
  layer.height = static_cast<int>(height);
  auto framebuffer = std::make_unique<ZuiFramebuffer>(width, height, layer.texture, [this, id] {
    destroyLayer(id);
  });
  layer.framebuffer = framebuffer.get();
  m_layers.emplace(id, std::move(layer));
  return framebuffer;
}

void ZuiRenderBackend::bindFramebuffer(const RenderFramebuffer& framebuffer) {
  closeScissor();
  m_recordingLayer = 0;
  if (!framebuffer.valid()) {
    return;
  }
  const std::uint32_t id = framebuffer.colorTexture().value() & 0x7FFFFFFFU;
  auto found = m_layers.find(id);
  if (found == m_layers.end()) {
    return;
  }
  Layer& layer = found->second;
  if (!layer.recording) {
    layer.commands.clear();
    layer.quads.clear();
    m_checkPictures |= !layer.pictures.empty();
    layer.pictures.clear();
    layer.background = rgba(0.0F, 0.0F, 0.0F, 0.0F);
    layer.blur = 0.0F;
    layer.recording = true;
    if (traceLayers()) {
      kLog.info("layer {} record {}x{}", id, layer.width, layer.height);
    }
  }
  m_recordingLayer = id;
}

void ZuiRenderBackend::bindDefaultFramebuffer() {
  closeScissor();
  if (Layer* layer = currentLayer()) {
    layer->recording = false;
  }
  m_recordingLayer = 0;
}

void ZuiRenderBackend::setViewport(std::uint32_t width, std::uint32_t height) {
  (void)width;
  (void)height;
}

void ZuiRenderBackend::clear(Color color) {
  if (Layer* layer = currentLayer()) {
    if (traceLayers()) {
      kLog.info("layer {} clear a={:.2F}", layer->id, color.a);
    }
    layer->background = color;
    return;
  }
  m_background = color;
}

void ZuiRenderBackend::setBlendMode(RenderBlendMode mode) { (void)mode; }

int ZuiRenderBackend::maxTextureSize() { return 4096; }

ZuiRenderBackend::Layer* ZuiRenderBackend::currentLayer() {
  if (m_recordingLayer == 0) {
    return nullptr;
  }
  auto found = m_layers.find(m_recordingLayer);
  return found == m_layers.end() ? nullptr : &found->second;
}

ZuiRenderBackend::Layer* ZuiRenderBackend::layerForTexture(TextureId texture) {
  if ((texture.value() & 0x80000000U) == 0) {
    return nullptr;
  }
  auto found = m_layers.find(texture.value() & 0x7FFFFFFFU);
  return found == m_layers.end() ? nullptr : &found->second;
}

void ZuiRenderBackend::destroyLayer(std::uint32_t id) {
  if (m_recordingLayer == id) {
    m_recordingLayer = 0;
  }
  m_layers.erase(id);
  m_checkPictures = true;
}

void ZuiRenderBackend::append(const ailunia_zui_command& command) {
  if (Layer* layer = currentLayer()) {
    layer->commands.push_back(command);
    return;
  }
  m_commands.push_back(command);
}

void ZuiRenderBackend::appendQuad(const ailunia_zui_quad& quad) {
  if (Layer* layer = currentLayer()) {
    layer->quads.push_back(quad);
    return;
  }
  m_quads.push_back(quad);
}

std::uint32_t ZuiRenderBackend::currentQuadCount() const {
  if (m_recordingLayer == 0) {
    return static_cast<std::uint32_t>(m_quads.size());
  }
  auto found = m_layers.find(m_recordingLayer);
  return found == m_layers.end() ? 0 : static_cast<std::uint32_t>(found->second.quads.size());
}

void ZuiRenderBackend::pushTransform(const Mat3& transform) {
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_PUSH;
  command.opacity = 1.0F;
  command.transform[0] = transform.m[0];
  command.transform[1] = transform.m[1];
  command.transform[2] = transform.m[3];
  command.transform[3] = transform.m[4];
  command.transform[4] = transform.m[6];
  command.transform[5] = transform.m[7];
  append(command);
}

void ZuiRenderBackend::popGroup() {
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_POP;
  append(command);
}

void ZuiRenderBackend::closeScissor() {
  if (!m_scissorOpen) {
    return;
  }
  popGroup();
  m_scissorOpen = false;
}

void ZuiRenderBackend::setScissor(RenderScissor scissor) {
  closeScissor();
  if (m_target == nullptr) {
    return;
  }

  const float scale = m_recordingLayer != 0 ? 1.0F : (m_target->scale() > 0.0F ? m_target->scale() : 1.0F);
  // RenderScissor uses GL's bottom-left origin in buffer pixels; zui clips use
  // top-left logical coordinates.
  const float bufferHeight = m_recordingLayer != 0 && currentLayer() != nullptr
      ? static_cast<float>(currentLayer()->height)
      : static_cast<float>(m_target->height());
  const float left = static_cast<float>(scissor.x) / scale;
  const float right = (static_cast<float>(scissor.x) + static_cast<float>(scissor.width)) / scale;
  const float top = (bufferHeight - static_cast<float>(scissor.y) - static_cast<float>(scissor.height)) / scale;
  const float bottom = (bufferHeight - static_cast<float>(scissor.y)) / scale;

  const float x0 = std::clamp(left, 0.0F, logicalWidth());
  const float y0 = std::clamp(top, 0.0F, logicalHeight());
  const float x1 = std::clamp(right, x0, logicalWidth());
  const float y1 = std::clamp(bottom, y0, logicalHeight());
  if (x0 <= 0.0F && y0 <= 0.0F && x1 >= logicalWidth() && y1 >= logicalHeight()) {
    return;
  }

  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_PUSH;
  command.opacity = 1.0F;
  command.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
  command.transform[0] = 1.0F;
  command.transform[3] = 1.0F;
  command.clip = ailunia_zui_rect{x0, y0, x1 - x0, y1 - y0};
  append(command);
  m_scissorOpen = true;
}

void ZuiRenderBackend::disableScissor() { closeScissor(); }

bool ZuiRenderBackend::drawOuterShadow(ailunia_zui_rect body, const RoundedRectStyle& style, const Mat3& transform) {
  // The native shadow also paints under translucent content. Match the GLES
  // cutout with eight slices of a small alpha mask, independent of panel size.
  if (style.shadowExclusion || style.corners != CornerShapes{} || !glyphAtlasReady()) return false;
  const auto& r = style.radius;
  const float scale = m_target->scale();
  const float dx = style.shadowCutoutOffsetX, dy = style.shadowCutoutOffsetY;
  const float blur = std::max(style.softness, 0.85F);
  const float radius = std::max({r.tl, r.tr, r.br, r.bl, 0.0F});
  const float edge = std::ceil((radius + std::max(std::abs(dx), std::abs(dy)) + 1) * scale);
  const float pad = std::ceil(blur * scale) + 1;
  const float corner = edge + pad;
  if (!(corner * 2 + 2 <= kPageSide && std::min(body.width, body.height) * scale >= 2 * edge)) return false;
  const int side = static_cast<int>(corner * 2 + 2);
  const ShadowShape shape{r, blur, dx, dy, scale};
  auto patch = std::ranges::find(m_shadowPatches, shape, &ShadowPatch::shape);
  if (patch == m_shadowPatches.end()) {
    // Never reserve more than one page worth of texels for all shadow styles.
    if (m_shadowTexels + side * side > kPageSide * kPageSide) return false;
    const float half = (edge + 1) / scale;
    const auto distance = [&](float x, float y) {
      const float rad = x < 0 ? (y < 0 ? r.tl : r.bl) : (y < 0 ? r.tr : r.br);
      const float u = std::abs(x) - half + rad, v = std::abs(y) - half + rad;
      return std::hypot(std::max(u, 0.0F), std::max(v, 0.0F)) + std::min(std::max(u, v), 0.0F) - rad;
    };
    const auto outside = [](float d, float softness) {
      const float t = std::clamp(0.5F + d / (2 * softness), 0.0F, 1.0F);
      return t * t * (3 - 2 * t);
    };
    std::vector<std::uint8_t> mask(side * side);
    for (int y = 0; y < side; ++y) {
      for (int x = 0; x < side; ++x) {
        const float u = (static_cast<float>(x) - corner - 0.5F) / scale;
        const float v = (static_cast<float>(y) - corner - 0.5F) / scale;
        // The caller already positions the shadow. Only the cutout moves.
        const float alpha = (1 - outside(distance(u, v), blur)) * outside(distance(u + dx, v + dy), 0.85F);
        mask[y * side + x] = static_cast<std::uint8_t>(std::lround(alpha * 255));
      }
    }
    const auto spot = uploadCoverage(side, side, mask.data());
    if (!spot) return false;
    m_shadowPatches.push_back({shape, *spot});
    patch = std::prev(m_shadowPatches.end());
    m_shadowTexels += side * side;
  }

  const auto cuts = [&](float length) {
    return std::array{-pad / scale, edge / scale, length - edge / scale, length + pad / scale};
  };
  const auto xs = cuts(body.width), ys = cuts(body.height);
  const auto sourceX = static_cast<float>(patch->spot.x);
  const auto sourceY = static_cast<float>(patch->spot.y);
  const float uv[]{0, corner, corner + 2, static_cast<float>(side)};
  GlyphAtlasQuad quads[8];
  std::size_t count = 0;
  for (int y = 0; y < 3; ++y) {
    for (int x = 0; x < 3; ++x) {
      if ((x == 1 && y == 1) || xs[x] >= xs[x + 1] || ys[y] >= ys[y + 1]) continue;
      quads[count++] = {
          {body.x + xs[x], body.y + ys[y], xs[x + 1] - xs[x], ys[y + 1] - ys[y]},
          {sourceX + uv[x], sourceY + uv[y], uv[x + 1] - uv[x], uv[y + 1] - uv[y]},
      };
    }
  }
  drawGlyphAtlas(patch->spot.page, quads, count, style.fill, transform);
  return true;
}

void ZuiRenderBackend::drawRect(
    float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
    const Mat3& transform
) {
  (void)surfaceWidth;
  (void)surfaceHeight;
  if (m_target == nullptr) {
    return;
  }

  const bool hasFill = style.fillMode == FillMode::LinearGradient
      || (style.fillMode == FillMode::Solid && style.fill.a > 0.0F);
  const bool hasEdge = style.borderWidth > 0.0F && style.border.a > 0.0F;
  if (!hasFill && !hasEdge) {
    return;
  }

  const float insetLeft = std::max(0.0F, style.logicalInset.left);
  const float insetTop = std::max(0.0F, style.logicalInset.top);
  const float insetRight = std::max(0.0F, style.logicalInset.right);
  const float insetBottom = std::max(0.0F, style.logicalInset.bottom);
  const float bodyWidth = width - insetLeft - insetRight;
  const float bodyHeight = height - insetTop - insetBottom;
  if (bodyWidth <= 0.0F || bodyHeight <= 0.0F) {
    return;
  }

  if (style.outerShadow) {
    if (drawOuterShadow({insetLeft, insetTop, bodyWidth, bodyHeight}, style, transform)) return;
    ailunia_zui_command shadow{};
    shadow.kind = AILUNIA_ZUI_COMMAND_SHADOW;
    shadow.tag = nextTag();
    shadow.rect = ailunia_zui_rect{insetLeft, insetTop, bodyWidth, bodyHeight};
    shadow.radii = ailunia_zui_radii{style.radius.tl, style.radius.tr, style.radius.br, style.radius.bl};
    shadow.fill = toAbiColor(style.fill);
    shadow.opacity = 1.0F;
    shadow.clip = ailunia_zui_rect{
        style.shadowCutoutOffsetX, style.shadowCutoutOffsetY, std::max(0.0F, style.softness), 0.0F,
    };
    pushTransform(transform);
    append(shadow);
    popGroup();
    return;
  }

  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_BOX;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{insetLeft, insetTop, bodyWidth, bodyHeight};
  command.radii = ailunia_zui_radii{style.radius.tl, style.radius.tr, style.radius.br, style.radius.bl};
  command.fill = toAbiColor(style.fill);
  command.opacity = 1.0F;

  if (style.fillMode == FillMode::LinearGradient) {
    command.fill_kind = AILUNIA_ZUI_FILL_LINEAR;
    command.stop_count = static_cast<std::uint32_t>(std::min<std::size_t>(4, style.gradientStops.size()));
    command.gradient_angle = gradientAngle(style.gradientDirection);
    for (std::size_t i = 0; i < command.stop_count; ++i) {
      command.stop_position[i] = style.gradientStops[i].position;
      command.stop_color[i] = toAbiColor(style.gradientStops[i].color);
    }
  } else {
    command.fill_kind = AILUNIA_ZUI_FILL_SOLID;
  }

  if (hasEdge) {
    command.flags |= AILUNIA_ZUI_FLAG_HAS_EDGE;
    command.edge = toAbiColor(style.border);
    command.edge_width = style.borderWidth;
  }

  pushTransform(transform);
  append(command);
  popGroup();
}

void ZuiRenderBackend::drawImage(const RenderImageDraw& draw) {
  if (m_target == nullptr || !draw.texture.valid() || !validImageExtent(draw)) {
    if (traceLayers() && m_recordingLayer != 0) {
      kLog.info("layer drawImage early tex={} target={}", draw.texture.value(), m_target != nullptr);
    }
    return;
  }
  if (Layer* layer = layerForTexture(draw.texture); layer != nullptr && layer->id != m_recordingLayer) {
    if (traceLayers()) {
      kLog.info("drawImage layer texture={} id={} recording={}", draw.texture.value(), layer->id, m_recordingLayer);
    }
    const Mat3 scale = Mat3::scale(
        draw.width / static_cast<float>(std::max(1, layer->width)),
        draw.height / static_cast<float>(std::max(1, layer->height))
    );
    replayLayer(*layer, draw.transform * scale, draw.opacity, false);
    return;
  }

  // Neutral fades and desaturation are GPU group properties. They need just
  // one atlas key across the animation. For coloured tints, apply saturation
  // before multiplication, in the same order as the GLES image shader.
  const auto mode = !draw.monochromeTint ? ZuiTint::Multiply
      : (draw.alphaMaskTint ? ZuiTint::AlphaMask : ZuiTint::LuminanceMask);
  const bool neutral = !draw.monochromeTint && draw.tint.r == draw.tint.g && draw.tint.g == draw.tint.b;
  const auto tint = neutral ? kWhite : rgba(draw.tint.r, draw.tint.g, draw.tint.b);
  auto picture = m_textures.picture(draw.texture, tint, mode, neutral || draw.monochromeTint ? 1 : draw.saturation);
  if (!picture) return;
  ailunia_zui_command command{};
  setImageFit(draw, *picture, command);
  // At magnification a bucket's unused texels can bleed across the right
  // and bottom edges. A wallpaper that fits needs no mipmaps. Give that
  // revision its own extent, separate from minified previews of the image.
  if (m_canReleaseSwapchain && picture->sampling == ZuiPicture::Sampling::Atlas
      && std::max(picture->source->width, picture->source->height) <= ZuiTextureData::kLargestAtlasSide
      && static_cast<unsigned>(picture->source->width) <= m_target->width()
      && static_cast<unsigned>(picture->source->height) <= m_target->height()) {
    picture->key.insert(0, 1, 'w');
    picture->sampling = ZuiPicture::Sampling::Exact;
  }
  if (!usePicture(*picture)) {
    if (traceLayers() && m_recordingLayer != 0) {
      kLog.info("layer drawImage picture missing tex={}", draw.texture.value());
    }
    return;
  }

  pushTransform(draw.transform);

  command.kind = AILUNIA_ZUI_COMMAND_PICTURE;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{0.0F, 0.0F, draw.width, draw.height};
  command.radii = ailunia_zui_radii{draw.radius, draw.radius, draw.radius, draw.radius};
  command.opacity = draw.opacity * draw.tint.a;
  if (neutral && (draw.saturation != 1 || draw.tint.r != 1)) {
    command.flags |= AILUNIA_ZUI_FLAG_HAS_TONE;
    command.tone[0] = draw.saturation;
    command.tone[1] = draw.tint.r;
  }
  if (draw.scrim.enabled && draw.width > 0 && draw.height > 0) {
    command.flags |= AILUNIA_ZUI_FLAG_HAS_SCRIM;
    command.gradient_angle = gradientAngle(draw.scrim.direction);
    command.stop_count = static_cast<std::uint32_t>(draw.scrim.stops.size());
    // GLES uses coordinates in the original box. zui centers a smaller
    // rectangle for contain, so move the stops into that fitted space.
    float span = 1.0F;
    if (draw.fitMode == RenderImageFitMode::Contain) {
      const auto wide = draw.width / static_cast<float>(picture->source->width);
      const auto high = draw.height / static_cast<float>(picture->source->height);
      span = std::min(wide, high) / (draw.scrim.direction == GradientDirection::Horizontal ? wide : high);
    }
    float position = 0.0F;
    for (std::size_t i = 0; i < draw.scrim.stops.size(); ++i) {
      const auto& stop = draw.scrim.stops[i];
      position = std::clamp(stop.position, position, 1.0F);
      command.scrim_position[i] = (position - 0.5F) / std::max(span, 1.0e-6F) + 0.5F;
      command.stop_color[i] = toAbiColor(stop.color);
    }
  }
  copyKey(command.key, sizeof(command.key), picture->key);
  append(command);

  if (draw.borderWidth > 0.0F && draw.borderColor.a > 0.0F) {
    ailunia_zui_command border{};
    border.kind = AILUNIA_ZUI_COMMAND_BOX;
    border.tag = nextTag();
    border.rect = command.rect;
    border.radii = command.radii;
    border.opacity = draw.opacity;
    border.flags = AILUNIA_ZUI_FLAG_HAS_EDGE;
    border.edge = toAbiColor(draw.borderColor);
    border.edge_width = draw.borderWidth;
    append(border);
  }

  popGroup();
}

void ZuiRenderBackend::drawEraseImage(const RenderImageDraw& draw) {
  if (m_target == nullptr || !draw.texture.valid() || !validImageExtent(draw)) {
    return;
  }
  if (layerForTexture(draw.texture) != nullptr) {
    // Offscreen layer textures cannot be sampled by an erase draw.
    return;
  }
  auto picture = m_textures.picture(draw.texture, draw.tint);
  if (!picture) return;
  ailunia_zui_command command{};
  setImageFit(draw, *picture, command);
  if (!usePicture(*picture)) {
    return;
  }

  pushTransform(draw.transform);

  command.kind = AILUNIA_ZUI_COMMAND_ERASE;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{0.0F, 0.0F, draw.width, draw.height};
  command.radii = ailunia_zui_radii{draw.radius, draw.radius, draw.radius, draw.radius};
  command.opacity = draw.opacity;
  copyKey(command.key, sizeof(command.key), picture->key);
  append(command);

  popGroup();
}

void ZuiRenderBackend::drawCurve(const CustomDrawContext& context, const CurveDraw& curve) {
  if (m_target == nullptr || curve.segments.empty() || curve.color.a <= 0 || context.opacity <= 0) return;

  pushTransform(context.transform);
  ailunia_zui_command clip{};
  clip.kind = AILUNIA_ZUI_COMMAND_PUSH;
  clip.transform[0] = clip.transform[3] = 1;
  clip.opacity = 1;
  clip.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
  clip.clip = {0, 0, context.width, context.height};
  append(clip);
  pushTransform(Mat3::translation(-curve.scrollX, 0));

  // Path masks must fit a zui atlas page, including stroke and AA padding.
  // Splits are between adjacent cubics and independent of the scroll offset.
  const float limit = kPageSide - 4.0F - std::max(2.0F, curve.lineWidth) * context.pixelScaleX;
  auto remaining = curve.segments;
  while (!remaining.empty()) {
    ailunia_zui_command path{};
    path.kind = AILUNIA_ZUI_COMMAND_PATH;
    path.tag = nextTag();
    path.reserved = nextTag();
    path.rect.y = curve.baseline;
    path.edge = toAbiColor(curve.color);
    path.edge.a *= context.opacity;
    path.edge_width = curve.lineWidth;
    path.quad_offset = currentQuadCount();
    const float left = remaining.front().x0;
    float top = curve.baseline;
    while (!remaining.empty() && path.quad_count < AILUNIA_ZUI_PATH_SEGMENTS) {
      const auto& p = remaining.front();
      if (path.quad_count && (p.x3 - left) * context.pixelScaleX > limit) break;
      appendQuad({{p.x0, p.y0, p.x1, p.y1}, {p.x2, p.y2, p.x3, p.y3}});
      top = std::min({top, p.y0, p.y1, p.y2, p.y3});
      ++path.quad_count;
      remaining = remaining.subspan(1);
    }
    path.fill = path.edge;
    // Overlapping round caps cover pinholes on opaque strokes. On translucent
    // strokes a second source-over operation would create a bright dot.
    if (path.edge.a >= 1.0F && (left != curve.segments.front().x0 || !remaining.empty())) {
      path.flags |= AILUNIA_ZUI_FLAG_ROUND_CAP;
    }
    const float plotHeight = std::max(2 * curve.baseline - context.height, 0.0001F);
    path.fill.a *= curve.fillOpacity * context.opacity * std::clamp((curve.baseline - top) / plotHeight, 0.0F, 1.0F);
    append(path);
  }
  popGroup();
  popGroup();
  popGroup();
}

void ZuiRenderBackend::drawGlyph(const RenderGlyphDraw& draw) {
  if (m_target == nullptr || !draw.texture.valid()) {
    return;
  }

  const Color tint = draw.tinted ? draw.tint : kWhite;
  // Sysmon and other icons change colour without changing their coverage.
  // Use the text atlas for A8 masks, so a tint change is just a draw command.
  if (glyphAtlasReady()) {
    const auto icon = m_textures.picture(draw.texture, kWhite);
    if (icon && icon->source->format == TextureDataFormat::Alpha) {
      const auto& image = *icon->source;
      const auto id = draw.texture.value();
      std::optional<GlyphAtlasSpot> spot;
      if (auto it = m_iconMasks.find(id); it != m_iconMasks.end() && it->second.source.lock() == icon->source) {
        spot = it->second.spot;
      } else if (image.width <= kPageSide && image.height <= kPageSide) {
        // Recorded layers can still reference old spots after an eviction.
        // Never overwrite them. Bound total icon coverage and fall back to
        // ordinary pictures on a full atlas or on an unsupported format.
        const auto area = static_cast<std::size_t>(image.width + 1) * (image.height + 1);
        if (m_iconTexels + area <= kPageSide * kPageSide) {
          spot = uploadCoverage(image.width, image.height, image.data.data());
          if (spot) {
            m_iconMasks.insert_or_assign(id, IconMask{icon->source, *spot});
            m_iconTexels += area;
          }
        }
      }
      if (spot) {
        const GlyphAtlasQuad quad{
            {0, 0, draw.width, draw.height},
            {static_cast<float>(spot->x), static_cast<float>(spot->y),
             static_cast<float>(image.width), static_cast<float>(image.height)},
        };
        drawGlyphAtlas(spot->page, &quad, 1, rgba(tint.r, tint.g, tint.b, tint.a * draw.opacity), draw.transform);
        return;
      }
    }
  }
  const auto picture = m_textures.picture(draw.texture, rgba(tint.r, tint.g, tint.b));
  if (!picture.has_value() || !usePicture(*picture)) {
    return;
  }

  pushTransform(draw.transform);
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_PICTURE;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{0.0F, 0.0F, draw.width, draw.height};
  command.opacity = draw.opacity * tint.a;
  command.fit = AILUNIA_ZUI_FIT_FILL;
  copyKey(command.key, sizeof(command.key), picture->key);
  append(command);
  popGroup();
}

void ZuiRenderBackend::appendArc(
    float width, float height, float thickness, Color color, float start, float sweep, bool roundCap
) {
  if (color.a <= 0.0F || sweep <= 0.0F) {
    return;
  }
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_ARC;
  command.tag = nextTag();
  command.rect = {0.0F, 0.0F, width, height};
  command.edge = toAbiColor(color);
  command.edge_width = thickness;
  command.opacity = 1.0F;
  command.arc_angles[0] = start;
  command.arc_angles[1] = sweep;
  command.flags = roundCap ? AILUNIA_ZUI_FLAG_ROUND_CAP : 0;
  append(command);
}

void ZuiRenderBackend::drawRing(const CustomDrawContext& context, const RingStyle& style) {
  if (m_target == nullptr || context.width <= 0 || context.height <= 0 || style.thickness <= 0) {
    return;
  }
  pushTransform(context.transform);
  appendArc(context.width, context.height, style.thickness, style.track, 0.0F, kTurn, false);
  appendArc(context.width, context.height, style.thickness, style.fill, -kTurn * 0.25F, kTurn * style.progress, true);
  popGroup();
}

void ZuiRenderBackend::drawSpinner(
    float, float, float width, float height, const SpinnerStyle& style,
    const Mat3& transform
) {
  if (m_target == nullptr || width <= 0 || height <= 0 || style.color.a <= 0) {
    return;
  }
  // The node rotates the whole group. The path masks only depend on the spinner's geometry.
  constexpr int segments = 20;
  constexpr float step = kTurn * 0.74F / segments;
  const float thickness = std::max(0.5F, style.thickness);
  pushTransform(transform);
  Color color = style.color;
  color.a *= 0.12F;
  appendArc(width, height, thickness, color, 0.0F, kTurn, false);
  for (int i = 0; i < segments; ++i) {
    const float position = (static_cast<float>(i) + 0.5F) / segments;
    color.a = style.color.a * (0.08F + 0.80F * std::pow(1.0F - position, 0.72F));
    appendArc(width, height, thickness, color, -static_cast<float>(i + 1) * step, step, i == 0);
  }
  popGroup();
}

void ZuiRenderBackend::drawFullscreenTexture(TextureId texture, bool flipY) {
  if (m_target == nullptr || !texture.valid()) {
    return;
  }
  if (Layer* layer = layerForTexture(texture); layer != nullptr && layer->id != m_recordingLayer) {
    const float width = logicalWidth() > 0.0F ? logicalWidth() : static_cast<float>(layer->width);
    const float height = logicalHeight() > 0.0F ? logicalHeight() : static_cast<float>(layer->height);
    replayLayer(
        *layer, Mat3::scale(width / static_cast<float>(std::max(1, layer->width)),
                            height / static_cast<float>(std::max(1, layer->height))),
        1.0F, flipY
    );
    return;
  }
  const auto picture = m_textures.picture(texture, kWhite);
  if (!picture.has_value() || !usePicture(*picture)) {
    return;
  }

  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_PICTURE;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{0.0F, 0.0F, logicalWidth(), logicalHeight()};
  command.opacity = 1.0F;
  command.fit = AILUNIA_ZUI_FIT_FILL;
  if (flipY) {
    command.flags |= AILUNIA_ZUI_FLAG_FLIP_Y;
  }
  copyKey(command.key, sizeof(command.key), picture->key);
  append(command);
}

void ZuiRenderBackend::drawFullscreenTint(Color color) {
  if (m_target == nullptr || color.a <= 0.0F) {
    return;
  }
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_BOX;
  command.tag = nextTag();
  command.rect = ailunia_zui_rect{0.0F, 0.0F, logicalWidth(), logicalHeight()};
  command.fill = toAbiColor(color);
  command.opacity = 1.0F;
  append(command);
}

bool ZuiRenderBackend::blurFramebuffer(const RenderFramebuffer& target, float radius, int rounds) {
  auto* layer = currentLayer();
  if (!layer || layer->framebuffer != &target || !target.valid()) {
    return false;
  }
  if (radius >= 1.0F && rounds > 0) {
    // Convolution adds variances. Record one equivalent filter and avoid
    // allocating an empty scratch layer or replaying the image per pass.
    static const double unitVariance = blurVariance(12) / (12 * 12);
    const double variance = blurVariance(radius) * rounds / unitVariance;
    layer->blur = static_cast<float>(std::sqrt(layer->blur * layer->blur + variance));
  }
  return true;
}

bool ZuiRenderBackend::glyphAtlasReady() const {
  if (m_target == nullptr) {
    return false;
  }
  const char* enabled = std::getenv("NOCTALIA_ZUI_GLYPH_ATLAS");
  return enabled == nullptr || std::strcmp(enabled, "0") != 0;
}

std::optional<GlyphAtlasSpot>
ZuiRenderBackend::uploadGlyphBitmap(int width, int height, const std::uint8_t* rgba, int row) {
  if (m_target == nullptr || width <= 0 || height <= 0 || width > kPageSide || height > kPageSide
      || rgba == nullptr || row < width * 4) {
    return std::nullopt;
  }

  // White Cairo glyphs contain their coverage in the red channel.
  std::vector<std::uint8_t> coverage(static_cast<std::size_t>(width) * height);
  for (int y = 0; y < height; ++y) {
    const auto* src = rgba + static_cast<std::size_t>(y) * row;
    for (int x = 0; x < width; ++x) coverage[y * width + x] = src[x * 4];
  }
  return uploadCoverage(width, height, coverage.data());
}

std::optional<GlyphAtlasSpot> ZuiRenderBackend::uploadCoverage(int width, int height, const std::uint8_t* data) {
  GlyphPage* page = nullptr;
  for (auto& candidate : m_glyphPages) {
    if (candidate.x + width <= kPageSide && candidate.y + height <= kPageSide) {
      page = &candidate;
      break;
    }
    const int nextRow = candidate.y + candidate.row + 1;
    if (nextRow + height <= kPageSide) {
      candidate.x = 0;
      candidate.y = nextRow;
      candidate.row = 0;
      page = &candidate;
      break;
    }
  }

  if (page == nullptr) {
    std::uint32_t id = 0;
    if (ailunia_zui_glyph_page(m_target->handle(), 0, &id) != AILUNIA_ZUI_OK) {
      return std::nullopt;
    }
    m_glyphPages.push_back(GlyphPage{.id = id});
    page = &m_glyphPages.back();
  }

  ailunia_zui_glyph_update(
      m_target->handle(), page->id, static_cast<std::uint32_t>(page->x), static_cast<std::uint32_t>(page->y),
      static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), data,
      static_cast<std::uint32_t>(width)
  );

  const GlyphAtlasSpot spot{
      .page = page->id,
      .x = page->x,
      .y = page->y,
  };
  page->x += width + 1;
  page->row = std::max(page->row, height);
  return spot;
}

void ZuiRenderBackend::drawGlyphAtlas(
    std::uint32_t page, const GlyphAtlasQuad* quads, std::size_t count, const Color& color, const Mat3& transform
) {
  if (m_target == nullptr || quads == nullptr || count == 0) {
    return;
  }

  auto* layer = currentLayer();
  auto& destination = layer != nullptr ? layer->quads : m_quads;
  const auto offset = destination.size();
  for (std::size_t i = 0; i < count; ++i) {
    destination.push_back(std::bit_cast<ailunia_zui_quad>(quads[i]));
  }

  pushTransform(transform);
  ailunia_zui_command command{};
  command.kind = AILUNIA_ZUI_COMMAND_GLYPHS;
  command.tag = nextTag();
  command.fill = toAbiColor(color);
  command.glyph_page = page;
  command.quad_offset = static_cast<std::uint32_t>(offset);
  command.quad_count = static_cast<std::uint32_t>(count);
  command.opacity = 1.0F;
  append(command);
  popGroup();
}

float ZuiRenderBackend::logicalWidth() const noexcept {
  if (m_target == nullptr) {
    return 0.0F;
  }
  if (m_recordingLayer != 0) {
    auto found = m_layers.find(m_recordingLayer);
    return found == m_layers.end() ? 0.0F : static_cast<float>(found->second.width);
  }
  const float scale = m_target->scale() > 0.0F ? m_target->scale() : 1.0F;
  return static_cast<float>(m_target->width()) / scale;
}

float ZuiRenderBackend::logicalHeight() const noexcept {
  if (m_target == nullptr) {
    return 0.0F;
  }
  if (m_recordingLayer != 0) {
    auto found = m_layers.find(m_recordingLayer);
    return found == m_layers.end() ? 0.0F : static_cast<float>(found->second.height);
  }
  const float scale = m_target->scale() > 0.0F ? m_target->scale() : 1.0F;
  return static_cast<float>(m_target->height()) / scale;
}

void ZuiRenderBackend::replayLayer(const Layer& layer, const Mat3& transform, float alpha, bool flipY) {
  if (layer.commands.empty() && layer.background.a <= 0.0F) {
    return;
  }
  if (traceLayers()) {
    kLog.info(
        "layer {} replay commands={} quads={} blur={:.1F} alpha={:.2F}", layer.id, layer.commands.size(),
        layer.quads.size(), layer.blur, alpha
    );
  }
  bool missingRepeat = false;
  for (const auto& picture : layer.pictures) {
    if (!usePicture(picture) && picture.sampling == ZuiPicture::Sampling::Repeat) {
      missingRepeat = true;
    }
  }
  Mat3 world = transform;
  if (flipY) {
    world = world * Mat3::translation(0.0F, static_cast<float>(layer.height)) * Mat3::scale(1.0F, -1.0F);
  }
  pushTransform(world);
  if (alpha < 1.0F) {
    ailunia_zui_command opacity{};
    opacity.kind = AILUNIA_ZUI_COMMAND_PUSH;
    opacity.opacity = std::clamp(alpha, 0.0F, 1.0F);
    opacity.transform[0] = 1.0F;
    opacity.transform[3] = 1.0F;
    append(opacity);
  }
  if (layer.blur > 0.0F) {
    ailunia_zui_command blur{};
    blur.kind = AILUNIA_ZUI_COMMAND_PUSH;
    blur.opacity = 1.0F;
    blur.transform[0] = 1.0F;
    blur.transform[3] = 1.0F;
    blur.clip = ailunia_zui_rect{0.0F, 0.0F, static_cast<float>(layer.width), static_cast<float>(layer.height)};
    blur.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
    // Recorded radii are in layer pixels. zui applies the output scale to
    // logical units at submission. Account for the replay transform once.
    const float scale = std::sqrt(std::abs(world.m[0] * world.m[4] - world.m[1] * world.m[3]));
    blur.reserved = static_cast<std::uint32_t>(std::round(layer.blur * scale * 1000.0F));
    append(blur);
  }
  if (layer.background.a > 0.0F) {
    ailunia_zui_command background{};
    background.kind = AILUNIA_ZUI_COMMAND_BOX;
    background.tag = nextTag();
    background.rect = ailunia_zui_rect{0.0F, 0.0F, static_cast<float>(layer.width), static_cast<float>(layer.height)};
    background.fill = toAbiColor(layer.background);
    background.opacity = 1.0F;
    append(background);
  }

  std::uint32_t quadBase = currentQuadCount();
  for (ailunia_zui_command command : layer.commands) {
    // A repeat command requires a matching sampler. Keep the rest of the
    // layer visible under slot pressure and retry missing keys on replay.
    if (missingRepeat && command.fit == AILUNIA_ZUI_FIT_REPEAT
        && (command.kind == AILUNIA_ZUI_COMMAND_PICTURE || command.kind == AILUNIA_ZUI_COMMAND_ERASE)
        && ailunia_zui_picture_present(m_target->handle(), command.key) != 1) {
      continue;
    }
    if (command.kind == AILUNIA_ZUI_COMMAND_GLYPHS || command.kind == AILUNIA_ZUI_COMMAND_PATH) {
      const std::uint32_t count = command.quad_count;
      const std::uint32_t start = command.quad_offset;
      for (std::uint32_t i = 0; i < count && start + i < layer.quads.size(); ++i) {
        appendQuad(layer.quads[start + i]);
      }
      command.quad_offset = quadBase;
      quadBase += count;
    }
    append(command);
  }

  if (layer.blur > 0.0F) {
    popGroup();
  }
  if (alpha < 1.0F) {
    popGroup();
  }
  popGroup();
}
