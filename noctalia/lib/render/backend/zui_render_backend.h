#pragma once

#include "render/backend/curve_backend.h"
#include "render/backend/render_backend.h"
#include "render/backend/zui_texture_manager.h"
#include "render/text/glyph_atlas.h"

#include "ailunia_zui.h"

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

struct wl_surface;

// One wl_surface -> one zui Canvas. The canvas is created lazily on the first
// frame, after the surface has a configured size.
class ZuiSurfaceTarget final : public RenderSurfaceTarget {
public:
  explicit ZuiSurfaceTarget(wl_surface* surface);
  ~ZuiSurfaceTarget() override;

  ZuiSurfaceTarget(const ZuiSurfaceTarget&) = delete;
  ZuiSurfaceTarget& operator=(const ZuiSurfaceTarget&) = delete;

  void resize(std::uint32_t bufferWidth, std::uint32_t bufferHeight) override;
  void destroy() override;
  bool isReady() const noexcept override;

  [[nodiscard]] bool ensure(std::uint32_t bufferWidth, std::uint32_t bufferHeight, float scale);
  [[nodiscard]] ailunia_zui* handle() const noexcept { return m_handle; }
  [[nodiscard]] std::uint64_t atlasGeneration() const noexcept { return m_atlasGeneration; }
  [[nodiscard]] wl_surface* wlSurface() const noexcept { return m_wlSurface; }
  [[nodiscard]] std::uint32_t width() const noexcept { return m_width; }
  [[nodiscard]] std::uint32_t height() const noexcept { return m_height; }
  [[nodiscard]] float scale() const noexcept { return m_scale; }

private:
  wl_surface* m_wlSurface = nullptr;
  ailunia_zui* m_handle = nullptr;
  std::uint64_t m_atlasGeneration = 0;
  std::uint32_t m_width = 0;
  std::uint32_t m_height = 0;
  float m_scale = 1.0F;
  bool m_createFailedLogged = false;
#ifdef AILUNIA_CPU_RENDERER
  // A large panel can outgrow the bar's entire recording buffer. Hold
  // that capacity only for the lifetime of the surface that requested it.
  friend class ZuiRenderBackend;
  std::vector<ailunia_zui_command> m_frameCommands;
  std::vector<ailunia_zui_quad> m_frameQuads;
#endif
};

// One command array per frame. Offscreen layers replay into the same stream
// with their own transforms, clips, opacity and blur.
class ZuiRenderBackend final : public RenderBackend, public GlyphAtlasBackend, public CurveBackend {
public:
  ZuiRenderBackend() = default;
  ~ZuiRenderBackend() override;

  ZuiRenderBackend(const ZuiRenderBackend&) = delete;
  ZuiRenderBackend& operator=(const ZuiRenderBackend&) = delete;

  void initialize(GlSharedContext& shared) override;
  void cleanup() override;

  bool makeCurrent(RenderTarget& target) override;
  bool makeCurrentNoSurface() override;
  bool beginFrame(RenderTarget& target) override;
  void endFrame(RenderTarget& target) override;
  RenderGraphicsResetStatus graphicsResetStatus() override;
  void invalidateGpuResources() override;
  void abandonAfterGraphicsReset() noexcept override;

  [[nodiscard]] std::unique_ptr<RenderSurfaceTarget> createSurfaceTarget(wl_surface* surface) override;
  [[nodiscard]] std::unique_ptr<RenderFramebuffer>
  createFramebuffer(std::uint32_t width, std::uint32_t height) override;
  void bindFramebuffer(const RenderFramebuffer& framebuffer) override;
  void bindDefaultFramebuffer() override;
  void setViewport(std::uint32_t width, std::uint32_t height) override;
  void clear(Color color) override;
  void setBlendMode(RenderBlendMode mode) override;
  int maxTextureSize() override;
  void setScissor(RenderScissor scissor) override;
  void disableScissor() override;
  void drawRect(
      float surfaceWidth, float surfaceHeight, float width, float height, const RoundedRectStyle& style,
      const Mat3& transform
  ) override;
  void drawImage(const RenderImageDraw& draw) override;
  void drawEraseImage(const RenderImageDraw& draw) override;
  void drawGlyph(const RenderGlyphDraw& draw) override;
  void drawCurve(const CustomDrawContext& context, const CurveDraw& curve) override;
  void drawRing(const CustomDrawContext& context, const RingStyle& style) override;
  void drawSpinner(
      float surfaceWidth, float surfaceHeight, float width, float height, const SpinnerStyle& style,
      const Mat3& transform
  ) override;
  void drawFullscreenTexture(TextureId texture, bool flipY) override;
  void drawFullscreenTint(Color color) override;
  bool blurFramebuffer(const RenderFramebuffer& target, float radius, int rounds) override;

  TextureManager& textureManager() override { return m_textures; }
  [[nodiscard]] bool supportsCustomPrograms() const override { return false; }

  // GlyphAtlasBackend
  [[nodiscard]] bool glyphAtlasReady() const override;
  [[nodiscard]] std::uint64_t glyphAtlasGeneration() const noexcept override { return m_atlasGeneration; }
  [[nodiscard]] std::optional<GlyphAtlasSpot>
  uploadGlyphBitmap(int width, int height, const std::uint8_t* rgba, int row) override;
  void drawGlyphAtlas(
      std::uint32_t page, const GlyphAtlasQuad* quads, std::size_t count, const Color& color,
      const Mat3& transform
  ) override;

private:
  struct Layer {
    std::uint32_t id = 0;
    TextureId texture;
    int width = 0;
    int height = 0;
    std::vector<ailunia_zui_command> commands;
    std::vector<ailunia_zui_quad> quads;
    std::vector<ZuiPicture> pictures;
    Color background = rgba(0.0F, 0.0F, 0.0F, 0.0F);
    float blur = 0.0F;
    RenderFramebuffer* framebuffer = nullptr; // Its destruction removes this layer.
    bool recording = false;
  };

  struct GlyphPage {
    std::uint32_t id = 0;
    int x = 0;
    int y = 0;
    int row = 0;
  };

  struct ShadowShape {
    Radii radii;
    float blur;
    float offsetX;
    float offsetY;
    float scale;
    bool operator==(const ShadowShape&) const = default;
  };

  struct ShadowPatch {
    ShadowShape shape;
    GlyphAtlasSpot spot;
  };

  struct IconMask {
    std::weak_ptr<const ZuiTextureData> source;
    GlyphAtlasSpot spot;
  };

  void resetGlyphAtlas(std::uint64_t generation) noexcept;
  [[nodiscard]] std::optional<GlyphAtlasSpot> uploadCoverage(int width, int height, const std::uint8_t* data);
  bool drawOuterShadow(ailunia_zui_rect body, const RoundedRectStyle& style, const Mat3& transform);

  void append(const ailunia_zui_command& command);
  [[nodiscard]] bool usePicture(const ZuiPicture& picture);
  void appendArc(float width, float height, float thickness, Color color, float start, float sweep, bool roundCap);
  void appendQuad(const ailunia_zui_quad& quad);
  [[nodiscard]] std::uint32_t currentQuadCount() const;
  [[nodiscard]] Layer* currentLayer();
  [[nodiscard]] Layer* layerForTexture(TextureId texture);
  void destroyLayer(std::uint32_t id);
  void replayLayer(const Layer& layer, const Mat3& transform, float alpha, bool flipY);
  void pushTransform(const Mat3& transform);
  void popGroup();
  void closeScissor();
  [[nodiscard]] std::uint32_t nextTag() noexcept { return m_nextTag++; }
  [[nodiscard]] float logicalWidth() const noexcept;
  [[nodiscard]] float logicalHeight() const noexcept;

  ZuiTextureManager m_textures;
  ZuiSurfaceTarget* m_target = nullptr;
  bool m_canReleaseSwapchain = false;
  std::vector<ailunia_zui_command> m_commands;
  std::vector<ailunia_zui_quad> m_quads;
  std::uint64_t m_atlasGeneration = 0;
  void* m_lavapipe = nullptr;
  std::vector<GlyphPage> m_glyphPages;
  std::unordered_map<std::uint32_t, IconMask> m_iconMasks;
  std::size_t m_iconTexels = 0;
  std::vector<ShadowPatch> m_shadowPatches;
  std::size_t m_shadowTexels = 0;
  std::unordered_map<std::uint32_t, Layer> m_layers;
  std::unordered_map<std::string, std::weak_ptr<const ZuiTextureData>> m_uploaded;
  bool m_checkPictures = false;
  std::uint32_t m_nextLayerId = 1;
  std::uint32_t m_recordingLayer = 0;
  std::uint32_t m_nextTag = 1;
  bool m_scissorOpen = false;
  Color m_background = rgba(0.0F, 0.0F, 0.0F, 0.0F);
  std::uint64_t m_lastTrimNs = 0;
  bool m_submitErrorLogged = false;
  bool m_partialFrameLogged = false;
};
