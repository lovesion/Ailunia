#include "render/backend/zui_render_backend.h"
#include "render/render_target.h"
#include "render/scene/image_node.h"
#include "render/scene/ring_node.h"
#include "render/text/cairo_text_renderer.h"
#include "shell/render/graph_node.h"
#include "shell/render/programs/wallpaper_program.h"
#include "shell/render/wallpaper_mask_node.h"
#include "tests/test_check.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "viewporter-client-protocol.h"
#include "wayland/surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <initializer_list>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <utility>
#include <vector>
#include <wayland-client-protocol.h>

namespace {
  std::vector<ailunia_zui_command> commands;
  std::vector<ailunia_zui_quad> submittedQuads;
  using Pixel = std::array<uint8_t, 4>;
  std::unordered_map<std::string, Pixel> atlas;
  unsigned uploads = 0;
  unsigned exactUploads = 0;
  unsigned repeatUploads = 0;
  bool rejectUpload = false;
  unsigned liveCanvases = 0;
  uint64_t atlasGeneration = 0;
  uint32_t allocatedPages = 0;
  unsigned glyphUpdates = 0;
  struct SubmitResult {
    int32_t status = AILUNIA_ZUI_OK;
    bool drawn = true;
    bool more = false;
  };
  std::vector<SubmitResult> submitResults;
  std::size_t nextResult = 0;
  bool releaseWhenIdle = false;
  unsigned callbackCommits = 0;
  using Crop = std::pair<wl_fixed_t, wl_fixed_t>;
  const Crop unsetCrop{wl_fixed_from_int(-1), wl_fixed_from_int(-1)};
  Crop pendingCrop = unsetCrop;
  Crop committedCrop = unsetCrop;

  // Each advertised interface has one object in this test compositor.
  wl_proxy* proxyFor(const wl_interface& interface) {
    return reinterpret_cast<wl_proxy*>(const_cast<wl_interface*>(&interface));
  }

  class TestSurface final : public Surface {
  public:
    using Surface::Surface;
    using Surface::onConfigure;
    bool initialize() override {
      setConfiguredScaleNumerator(150);
      return createWlSurface();
    }
  };

  void checkBlur(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto layer = renderer.createFramebuffer(target.bufferWidth(), target.bufferHeight());
    TEST_CHECK(layer && layer->valid() && !layer->colorTextureYInverted());
    const float scale = target.contentScale();
    auto record = [&](float radius, int rounds) {
      TEST_CHECK(renderer.beginFrame(target));
      TEST_CHECK(!renderer.blurFramebuffer(*layer, radius, rounds));
      renderer.bindFramebuffer(*layer);
      renderer.clear(rgba(0.2F, 0.4F, 0.6F, 1.0F));
      TEST_CHECK(renderer.blurFramebuffer(*layer, radius, rounds));
      renderer.bindDefaultFramebuffer();
      renderer.drawFullscreenTexture(layer->colorTexture(), layer->colorTextureYInverted());
      renderer.endFrame(target);
      float reach = 0;
      for (const auto& command : commands) {
        if (command.kind == AILUNIA_ZUI_COMMAND_PUSH && command.reserved != 0) {
          TEST_CHECK(reach == 0);
          reach = static_cast<float>(command.reserved) * scale / 1000.0F;
        }
      }
      return reach;
    };
    // Both kernels have exactly the same tap positions at radius 12.
    // Four independent rounds double the standard deviation, not the radius per pass.
    TEST_CHECK(std::abs(record(12, 1) - 12) < 0.002F);
    TEST_CHECK(std::abs(record(12, 4) - 24) < 0.002F);
    TEST_CHECK(record(12, 0) == 0);
    TEST_CHECK(record(0.9F, 3) == 0);
    // R=20, three rounds of the GLES shader have per-axis variance 237.498.
    TEST_CHECK(std::abs(record(20, 3) - 34.3902F) < 0.002F);
  }

  void checkProgress(ZuiRenderBackend& renderer, RenderTarget& target) {
    constexpr float pi = std::numbers::pi_v<float>;
    RingNode ring;
    RingStyle style{.fill = rgba(1, 0, 0, 1), .track = rgba(0, 1, 0, 0.5F), .thickness = 4, .progress = 0.25F};
    ring.setStyle(style);
    const CustomDrawContext context{
        .transform = Mat3::translation(6, 9), .opacity = 0.5F, .width = 40, .height = 32,
    };
    TEST_CHECK(renderer.beginFrame(target));
    ring.draw(renderer, context);
    renderer.endFrame(target);
    TEST_CHECK(commands.size() == 4 && commands.front().kind == AILUNIA_ZUI_COMMAND_PUSH);
    TEST_CHECK(commands[0].transform[4] == 6 && commands[0].transform[5] == 9);
    const auto& track = commands[1];
    const auto& fill = commands[2];
    TEST_CHECK(track.kind == AILUNIA_ZUI_COMMAND_ARC && track.arc_angles[1] == 2 * pi);
    TEST_CHECK(track.edge.g == 1 && track.edge.a == 0.25F && track.edge_width == 4);
    TEST_CHECK(fill.kind == AILUNIA_ZUI_COMMAND_ARC && fill.flags & AILUNIA_ZUI_FLAG_ROUND_CAP);
    TEST_CHECK(fill.arc_angles[0] == -pi / 2 && fill.arc_angles[1] == pi / 2);
    TEST_CHECK(fill.rect.width == 40 && fill.rect.height == 32 && fill.edge.a == 0.5F);
    style.progress = 0;
    ring.setStyle(style);
    TEST_CHECK(renderer.beginFrame(target));
    ring.draw(renderer, context);
    renderer.endFrame(target);
    TEST_CHECK(commands.size() == 3 && commands[1].edge.g == 1);

    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawSpinner(60, 40, 24, 24, {.color = rgba(0, 0, 1, 1)}, context.transform);
    renderer.endFrame(target);
    TEST_CHECK(commands.size() > 4 && commands[0].transform[5] == 9);
    TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_ARC && commands[1].arc_angles[1] == 2 * pi);
    TEST_CHECK(commands[2].edge.a > commands[commands.size() - 2].edge.a);
    TEST_CHECK(commands.back().kind == AILUNIA_ZUI_COMMAND_POP);
  }

  void checkPictureLifetime(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto& textures = renderer.textureManager();
    constexpr Pixel red{255, 0, 0, 255};
    constexpr Pixel blue{0, 0, 255, 255};
    auto image = textures.loadFromRgba(red.data(), 1, 1);
    RenderImageDraw draw{.texture = image.id, .width = 20, .height = 18};
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(draw);
    draw.tint = rgba(0.5F, 0.5F, 0.5F, 0.25F);
    draw.saturation = 0;
    draw.opacity = 0.5F;
    draw.borderWidth = 1;
    draw.borderColor = rgba(1, 1, 1);
    renderer.drawImage(draw);
    renderer.endFrame(target);
    TEST_CHECK(atlas.size() == 1 && uploads == 1 && atlas.begin()->second == red);
    const auto key = atlas.begin()->first;
    TEST_CHECK(commands.size() == 7 && commands[4].kind == AILUNIA_ZUI_COMMAND_PICTURE);
    TEST_CHECK(commands[4].key == key && commands[4].flags & AILUNIA_ZUI_FLAG_HAS_TONE);
    TEST_CHECK(commands[4].tone[0] == 0 && commands[4].tone[1] == 0.5F);
    TEST_CHECK(commands[4].opacity == 0.125F && commands[5].opacity == 0.5F);

    // The overlay belongs to this draw, not the atlas image. A picture can
    // carry both a neutral tone and a four-stop scrim without aliasing them.
    auto shaded = draw;
    shaded.scrim = {
        .direction = GradientDirection::Horizontal,
        .stops = {{{0, rgba(0, 0, 0, 0.9F)}, {0.25F, rgba(0, 0, 0, 0.9F)},
                   {0.9F, rgba(1, 1, 1, 0)}, {1, rgba(1, 1, 1, 0)}}},
        .enabled = true,
    };
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(shaded);
    renderer.endFrame(target);
    TEST_CHECK(commands.size() == 4 && commands[1].key == key && uploads == 1);
    const auto& pic = commands[1];
    TEST_CHECK((pic.flags & AILUNIA_ZUI_FLAG_HAS_SCRIM) && (pic.flags & AILUNIA_ZUI_FLAG_HAS_TONE));
    TEST_CHECK(pic.tone[0] == 0 && pic.tone[1] == 0.5F && pic.opacity == 0.125F);
    TEST_CHECK(pic.gradient_angle == 90 && pic.stop_count == 4 && pic.scrim_position[1] == 0.25F);
    TEST_CHECK(pic.stop_color[1].a == 0.9F && pic.stop_color[2].a == 0);
    shaded.fitMode = RenderImageFitMode::Contain;
    shaded.width = 36;
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(shaded);
    renderer.endFrame(target);
    TEST_CHECK(commands[1].scrim_position[1] == 0 && commands[1].scrim_position[3] == 1.5F);
    shaded.scrim.direction = GradientDirection::Vertical;
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(shaded);
    renderer.endFrame(target);
    TEST_CHECK(commands[1].gradient_angle == 180 && commands[1].scrim_position[1] == 0.25F);
    TEST_CHECK(atlas.size() == 1 && uploads == 1 && atlas.begin()->second == red);

    // Save the red revision in a nested layer, then reuse its slot for blue.
    auto inner = renderer.createFramebuffer(20, 18);
    auto outer = renderer.createFramebuffer(20, 18);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.bindFramebuffer(*inner);
    renderer.drawImage(draw);
    renderer.bindDefaultFramebuffer();
    renderer.bindFramebuffer(*outer);
    renderer.drawFullscreenTint(rgba(0, 1, 0));
    renderer.drawFullscreenTexture(inner->colorTexture(), false);
    renderer.bindDefaultFramebuffer();
    inner.reset();
    TEST_CHECK(textures.updateSubImage(image, blue.data(), 0, 0, 1, 1, TextureDataFormat::Rgba));
    renderer.drawImage(draw);
    renderer.endFrame(target);
    TEST_CHECK(atlas.size() == 2 && atlas.at(key) == red);
    atlas.erase(key); // Simulate an eviction by the shared atlas.
    // A failed re-upload must not hide the rest of the panel or poison the next frame.
    rejectUpload = true;
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawFullscreenTint(rgba(0, 0, 0));
    renderer.drawFullscreenTexture(outer->colorTexture(), false);
    renderer.endFrame(target);
    TEST_CHECK(!atlas.contains(key));
    TEST_CHECK(std::ranges::any_of(commands, [](const auto& command) {
      return command.kind == AILUNIA_ZUI_COMMAND_BOX && command.fill.g == 1;
    }));
    rejectUpload = false;
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawFullscreenTexture(outer->colorTexture(), false);
    renderer.endFrame(target);
    TEST_CHECK(atlas.at(key) == red && uploads == 3);
    outer.reset();
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(draw);
    renderer.endFrame(target);
    TEST_CHECK(atlas.size() == 1 && atlas.begin()->second == blue);

    textures.unload(image);
    image = textures.loadFromRgba(red.data(), 1, 1);
    TEST_CHECK(image.id == draw.texture);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(draw);
    renderer.endFrame(target);
    TEST_CHECK(atlas.size() == 1 && atlas.begin()->second == red && atlas.begin()->first != key);
    // A streaming texture changes in place without a layer retaining the previous revision.
    TEST_CHECK(textures.updateSubImage(image, blue.data(), 0, 0, 1, 1, TextureDataFormat::Rgba));
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(draw);
    renderer.endFrame(target);
    TEST_CHECK(atlas.size() == 1 && atlas.begin()->second == blue);
    textures.unload(image);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawFullscreenTint(rgba(0, 0, 0));
    renderer.endFrame(target);
    TEST_CHECK(atlas.empty());
  }

  void checkWallpaperProjection(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto& textures = renderer.textureManager();
    constexpr Pixel pixel{72, 36, 18, 128};
    auto image = textures.loadFromRgba(pixel.data(), 1, 1);
    // The one-pixel copy represents a larger image in logical coordinates.
    WallpaperDrawParams wallpaper{
        .from = {.texture = image.id, .imageWidth = 17, .imageHeight = 13},
        .surfaceWidth = 60, .surfaceHeight = 40, .quadWidth = 60, .quadHeight = 40,
        .fillColor = rgba(0, 0, 0, 0),
    };
    WallpaperMaskDrawParams mask{
        .texture = image.id, .surfaceWidth = 24, .surfaceHeight = 14,
        .surfaceOffsetX = 9, .surfaceOffsetY = 7, .outputWidth = 60, .outputHeight = 40,
        .imageWidth = 17, .imageHeight = 13,
    };
    WallpaperMaskNode node;
    auto project = [&](WallpaperFillMode mode) {
      wallpaper.fillMode = mask.fillMode = static_cast<float>(mode);
      node.setParams(mask);
      TEST_CHECK(renderer.beginFrame(target));
      drawWallpaper(renderer, wallpaper);
      node.draw(renderer, {});
      renderer.endFrame(target);
      TEST_CHECK(commands.size() == 6);
      TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_PICTURE && commands[4].kind == AILUNIA_ZUI_COMMAND_ERASE);
      TEST_CHECK(commands[1].fit == commands[4].fit);
      TEST_CHECK(commands[0].transform[4] - commands[3].transform[4] == mask.surfaceOffsetX);
      TEST_CHECK(commands[0].transform[5] - commands[3].transform[5] == mask.surfaceOffsetY);
      TEST_CHECK(commands[1].rect.width == commands[4].rect.width);
      TEST_CHECK(commands[1].rect.height == commands[4].rect.height);
    };
    project(WallpaperFillMode::Center);
    TEST_CHECK(commands[0].transform[4] == 21.5F && commands[0].transform[5] == 13.5F);
    TEST_CHECK(commands[1].rect.width == 17 && commands[1].rect.height == 13);
    const std::string regularKey = commands[1].key;
    project(WallpaperFillMode::Repeat);
    TEST_CHECK(repeatUploads == 1 && commands[1].fit == AILUNIA_ZUI_FIT_REPEAT);
    TEST_CHECK(commands[1].key != regularKey && std::string_view(commands[4].key) == commands[1].key);
    TEST_CHECK(commands[1].clip.width == 17 && commands[4].clip.height == 13);
    TEST_CHECK(commands[1].rect.width == 60 && commands[1].rect.height == 40);
    // Neither the number of tiles nor the period is part of the upload key.
    wallpaper.from.imageWidth = mask.imageWidth = 1;
    wallpaper.from.imageHeight = mask.imageHeight = 1;
    project(WallpaperFillMode::Repeat);
    TEST_CHECK(repeatUploads == 1 && commands[1].clip.width == 1 && commands[4].clip.height == 1);
    project(WallpaperFillMode::Span);
    TEST_CHECK(commands[1].fit == AILUNIA_ZUI_FIT_COVER && commands[1].rect.width == 60);
    wallpaper.span = mask.span = {.offsetX = 60, .offsetY = 8, .monitorWidth = 60, .monitorHeight = 40,
                                  .totalWidth = 120, .totalHeight = 48};
    project(WallpaperFillMode::Span);
    TEST_CHECK(commands[1].rect.width == 120 && commands[1].rect.height == 48);
    TEST_CHECK(commands[0].transform[4] == -60 && commands[0].transform[5] == -8);
    // At mid-fade the upper opaque layer already attenuates the lower one.
    // If one image is translucent it must be composited below the opaque one.
    auto fade = wallpaper;
    fade.fillMode = static_cast<float>(WallpaperFillMode::Crop);
    fade.to = {.kind = WallpaperSourceKind::Color, .color = rgba(0, 1, 0, 1)};
    auto renderFade = [&](float progress) {
      TEST_CHECK(renderer.beginFrame(target));
      fade.progress = progress;
      drawWallpaper(renderer, fade);
      renderer.endFrame(target);
    };
    renderFade(0);
    TEST_CHECK(commands.size() == 3 && commands[1].opacity == 1);
    renderFade(0.5F);
    TEST_CHECK(commands.size() == 4 && commands[1].opacity == 1 && commands[3].fill.a == 0.5F);
    std::swap(fade.from, fade.to);
    renderFade(0.25F);
    TEST_CHECK(commands.size() == 4 && commands[1].opacity == 1 && commands[3].fill.a == 0.75F);
    renderFade(1);
    TEST_CHECK(commands.size() == 3 && commands[1].opacity == 1);
    fade.from = fade.to;
    fade.fillMode = static_cast<float>(WallpaperFillMode::Center);
    renderFade(0.25F);
    TEST_CHECK(commands.size() == 6 && commands[1].opacity == 0.75F && commands[4].opacity == 0.25F);
    auto layer = renderer.createFramebuffer(60, 40);
    wallpaper.fillMode = static_cast<float>(WallpaperFillMode::Repeat);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.bindFramebuffer(*layer);
    drawWallpaper(renderer, wallpaper);
    renderer.drawFullscreenTint(rgba(0, 1, 0));
    renderer.bindDefaultFramebuffer();
    renderer.endFrame(target);
    atlas.clear();
    for (bool reject : {true, false}) {
      rejectUpload = reject;
      TEST_CHECK(renderer.beginFrame(target));
      renderer.drawFullscreenTexture(layer->colorTexture(), false);
      renderer.endFrame(target);
      TEST_CHECK(std::ranges::count(commands, AILUNIA_ZUI_COMMAND_PICTURE, &ailunia_zui_command::kind) == !reject);
      TEST_CHECK(std::ranges::count(commands, AILUNIA_ZUI_COMMAND_BOX, &ailunia_zui_command::kind) == 1);
    }
    layer.reset();
    textures.unload(image);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawFullscreenTint(rgba(0, 0, 0));
    renderer.endFrame(target);
    TEST_CHECK(atlas.empty());
  }

  void checkInvalidRepeat(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto& textures = renderer.textureManager();
    constexpr Pixel pixel{64, 32, 16, 255};
    auto image = textures.loadFromRgba(pixel.data(), 1, 1);
    const RenderImageDraw valid{
        .texture = image.id, .width = 60, .height = 40,
        .fitMode = RenderImageFitMode::Repeat, .textureWidth = 17, .textureHeight = 13,
    };
    const auto before = uploads, beforeRepeat = repeatUploads;
    TEST_CHECK(atlas.empty());
    // The period is valid. Either destination extent alone must suppress
    // both the visible image and its erase mask before any upload.
    constexpr auto inf = std::numeric_limits<float>::infinity();
    for (float value : {0.0F, -1.0F, inf, -inf, std::numeric_limits<float>::quiet_NaN()}) {
      for (bool width : {true, false}) {
        auto invalid = valid;
        (width ? invalid.width : invalid.height) = value;
        TEST_CHECK(renderer.beginFrame(target));
        renderer.drawImage(invalid);
        renderer.drawEraseImage(invalid);
        renderer.endFrame(target);
        TEST_CHECK(commands.empty() && submittedQuads.empty());
        TEST_CHECK(uploads == before && repeatUploads == beforeRepeat && atlas.empty());
      }
    }
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawImage(valid);
    renderer.drawEraseImage(valid);
    renderer.endFrame(target);
    TEST_CHECK(uploads == before + 1 && repeatUploads == beforeRepeat + 1 && atlas.size() == 1);
    TEST_CHECK(commands.size() == 6);
    TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_PICTURE && commands[4].kind == AILUNIA_ZUI_COMMAND_ERASE);
    TEST_CHECK(commands[1].fit == AILUNIA_ZUI_FIT_REPEAT && commands[4].fit == AILUNIA_ZUI_FIT_REPEAT);
    textures.unload(image);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.endFrame(target);
    TEST_CHECK(atlas.empty());
  }

  void checkIconMasks(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto& textures = renderer.textureManager();
    const std::uint8_t mask[]{0, 255, 50, 128, 255, 0};
    auto icon = textures.loadFromPixels(mask, 3, 2, TextureDataFormat::Alpha);
    const auto oldPictures = uploads, oldGlyphs = glyphUpdates;
    RenderGlyphDraw draw{.texture = icon.id, .width = 2.4F, .height = 1.6F, .opacity = 0.5F, .tinted = true};
    TEST_CHECK(renderer.beginFrame(target));
    draw.tint = rgba(1, 0, 0);
    renderer.drawGlyph(draw);
    draw.tint = rgba(0, 1, 0, 0.5F);
    renderer.drawGlyph(draw);
    renderer.endFrame(target);
    TEST_CHECK(uploads == oldPictures && glyphUpdates == oldGlyphs + 1);
    TEST_CHECK(submittedQuads.size() == 2);
    const auto& a = submittedQuads[0];
    const auto& b = submittedQuads[1];
    TEST_CHECK(a.source.x == b.source.x && a.source.y == b.source.y);
    TEST_CHECK(a.source.width == 3 && a.source.height == 2);
    TEST_CHECK(a.dest.width == draw.width && a.dest.height == draw.height);
    int seen = 0;
    for (const auto& cmd : commands) {
      if (cmd.kind != AILUNIA_ZUI_COMMAND_GLYPHS) continue;
      if (seen == 0) TEST_CHECK(cmd.fill.r == 1 && cmd.fill.g == 0 && cmd.fill.a == 0.5F);
      if (seen == 1) TEST_CHECK(cmd.fill.r == 0 && cmd.fill.g == 1 && cmd.fill.a == 0.25F);
      ++seen;
    }
    TEST_CHECK(seen == 2);
    const auto id = icon.id;
    textures.unload(icon);
    auto other = textures.loadFromPixels(mask, 3, 2, TextureDataFormat::Alpha);
    TEST_CHECK(id == other.id && renderer.beginFrame(target));
    renderer.drawGlyph(draw);
    renderer.endFrame(target);
    TEST_CHECK(glyphUpdates == oldGlyphs + 2);
    textures.unload(other);
  }

  void checkGraphs(ZuiRenderBackend& renderer, RenderTarget& target) {
    GraphNode graph;
    const float first[]{0, 0, 0, 1, 0, 1};
    const float second[]{0, 1, 1, 0, 1, 0};
    graph.setData(renderer.textureManager(), first, 6, second, 6, first, 6);
    graph.setCount1(5);
    graph.setCount2(5);
    graph.setCount3(5);
    graph.setLineColor1(rgba(1, 0, 0));
    graph.setLineColor2(rgba(0, 1, 0));
    graph.setLineColor3(rgba(0, 0, 1));
    graph.setScroll1(0.5F);
    graph.setGraphFillOpacity(0.15F);
    CustomDrawContext ctx{.pixelScaleX = 1.25F, .pixelScaleY = 1.25F, .opacity = 0.5F, .width = 60, .height = 40};
    auto layer = renderer.createFramebuffer(60, 40);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.bindFramebuffer(*layer);
    graph.draw(renderer, ctx);
    renderer.bindDefaultFramebuffer();
    renderer.endFrame(target);
    TEST_CHECK(renderer.beginFrame(target));
    renderer.drawFullscreenTexture(layer->colorTexture(), false);
    renderer.endFrame(target);

    int paths = 0;
    bool scrolled = false;
    for (const auto& cmd : commands) {
      TEST_CHECK(cmd.kind != AILUNIA_ZUI_COMMAND_PICTURE);
      if (cmd.kind == AILUNIA_ZUI_COMMAND_PUSH && cmd.transform[4] == -15) scrolled = true;
      if (cmd.kind != AILUNIA_ZUI_COMMAND_PATH) continue;
      TEST_CHECK(cmd.quad_count == 3 && cmd.quad_offset == paths * 3U);
      TEST_CHECK((cmd.flags & AILUNIA_ZUI_FLAG_ROUND_CAP) == 0);
      TEST_CHECK(cmd.edge.a == 0.5F && cmd.edge_width > 0 && cmd.fill.a > 0 && cmd.fill.a < cmd.edge.a);
      TEST_CHECK(cmd.edge.r == (paths == 0) && cmd.edge.g == (paths == 1) && cmd.edge.b == (paths == 2));
      ++paths;
    }
    TEST_CHECK(paths == 3 && scrolled && submittedQuads.size() == 9);
    const auto& up = submittedQuads[0];
    const auto& down = submittedQuads[3];
    TEST_CHECK(up.dest.x == 0 && up.source.width == 30 && up.dest.y > 30 && up.source.height < 10);
    TEST_NEAR(down.dest.y, up.source.height, 0.00001F);
    TEST_NEAR(down.source.height, up.dest.y, 0.00001F);
    TEST_CHECK(submittedQuads[2].source.width == 90); // one extrapolated interval

    graph.setCount2(0);
    graph.setCount3(0);
    ctx.width = 2200;
    ctx.opacity = 1.0F;
    TEST_CHECK(renderer.beginFrame(target));
    graph.draw(renderer, ctx);
    renderer.endFrame(target);
    TEST_CHECK(submittedQuads.size() > 3);
    for (const auto& cmd : commands) {
      if (cmd.kind != AILUNIA_ZUI_COMMAND_PATH) continue;
      const auto& a = submittedQuads.at(cmd.quad_offset);
      const auto& b = submittedQuads.at(cmd.quad_offset + cmd.quad_count - 1);
      TEST_CHECK((cmd.flags & AILUNIA_ZUI_FLAG_ROUND_CAP) != 0);
      TEST_CHECK((b.source.width - a.dest.x) * ctx.pixelScaleX < 1024);
    }
    ctx.opacity = 0.5F;
    TEST_CHECK(renderer.beginFrame(target));
    graph.draw(renderer, ctx);
    renderer.endFrame(target);
    int pieces = 0;
    for (const auto& cmd : commands) {
      if (cmd.kind != AILUNIA_ZUI_COMMAND_PATH) continue;
      ++pieces;
      TEST_CHECK(cmd.edge.a == 0.5F && !(cmd.flags & AILUNIA_ZUI_FLAG_ROUND_CAP));
    }
    TEST_CHECK(pieces > 1);
    graph.setCount1(0);
    TEST_CHECK(renderer.beginFrame(target));
    graph.draw(renderer, ctx);
    renderer.endFrame(target);
    TEST_CHECK(submittedQuads.empty());
  }

  void checkCardShadow(ZuiRenderBackend& renderer, RenderTarget& target) {
    const auto updates = glyphUpdates;
    RoundedRectStyle style{
        .fill = rgba(0, 0, 0, 0.3F), .radius = Radii{12}, .softness = 12,
        .outerShadow = true, .shadowCutoutOffsetY = 2,
    };
    const auto draw = [&](float width) {
      TEST_CHECK(renderer.beginFrame(target));
      renderer.drawRect(120, 80, width, 60, style, Mat3::identity());
      renderer.endFrame(target);
    };
    draw(72);
    TEST_CHECK(glyphUpdates == updates + 1 && submittedQuads.size() == 8);
    // There is no shadow quad under the centre of the card.
    for (const auto& quad : submittedQuads) {
      const auto& r = quad.dest;
      TEST_CHECK(r.x >= 36 || r.x + r.width <= 36 || r.y >= 30 || r.y + r.height <= 30);
    }
    style.fill.a = 0.5F;
    draw(110);
    TEST_CHECK(glyphUpdates == updates + 1 && submittedQuads.size() == 8);
    TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_GLYPHS && commands[1].fill.a == 0.5F);
    style.shadowExclusion = true;
    draw(110);
    TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_SHADOW);
  }

  void checkAtlasLifetime(ZuiRenderBackend& renderer, RenderTarget& target) {
    auto& textures = renderer.textureManager();
    CairoTextRenderer text;
    text.initialize(&renderer, &textures);
    const std::uint8_t mask[]{0, 255, 128, 255, 0, 128};
    auto icon = textures.loadFromPixels(mask, 3, 2, TextureDataFormat::Alpha);
    const RenderGlyphDraw draw{.texture = icon.id, .width = 3, .height = 2};
    const RoundedRectStyle shadow{
        .fill = rgba(0, 0, 0, 0.5F), .radius = Radii{6}, .softness = 8, .outerShadow = true,
    };
    const auto paint = [&] {
      renderer.drawGlyph(draw);
      text.draw(2, 60, 40, 1, 16, "A", 12, rgba(1, 1, 1), Mat3::identity());
      renderer.drawRect(60, 40, 48, 32, shadow, Mat3::identity());
    };
    const auto updates = glyphUpdates;
    auto masks = renderer.createFramebuffer(60, 40);
    auto boxes = renderer.createFramebuffer(60, 40);
    TEST_CHECK(renderer.beginFrame(target));
    const auto generation = renderer.glyphAtlasGeneration();
    renderer.bindFramebuffer(*masks);
    paint();
    renderer.bindDefaultFramebuffer();
    renderer.bindFramebuffer(*boxes);
    renderer.drawFullscreenTint(rgba(0, 0, 1));
    renderer.bindDefaultFramebuffer();
    renderer.drawFullscreenTexture(masks->colorTexture(), false);
    renderer.endFrame(target);
    TEST_CHECK(generation != 0 && glyphUpdates == updates + 3);

    // A second surface shares the first one's atlas, even after the first closes.
    char surface;
    RenderTarget other;
    const auto create = [&] {
      other.create(reinterpret_cast<wl_surface*>(&surface), renderer);
      other.resize(120, 80);
      other.setContentScale(2);
    };
    create();
    TEST_CHECK(renderer.makeCurrent(other));
    target.destroy();
    TEST_CHECK(renderer.beginFrame(other));
    paint();
    renderer.endFrame(other);
    TEST_CHECK(renderer.glyphAtlasGeneration() == generation && masks->valid());
    TEST_CHECK(glyphUpdates == updates + 3);

    // Reopen the last surface. The mock reuses the handle and page numbers.
    other.destroy();
    TEST_CHECK(liveCanvases == 0);
    create();
    TEST_CHECK(renderer.beginFrame(other));
    TEST_CHECK(renderer.glyphAtlasGeneration() != generation);
    TEST_CHECK(!masks->valid() && !masks->colorTexture().valid() && boxes->valid());
    renderer.drawFullscreenTexture(boxes->colorTexture(), false);
    paint();
    renderer.endFrame(other);
    TEST_CHECK(allocatedPages == 1 && glyphUpdates == updates + 6);
    TEST_CHECK(std::ranges::count(commands, AILUNIA_ZUI_COMMAND_GLYPHS, &ailunia_zui_command::kind) == 3);
    TEST_CHECK(std::ranges::any_of(commands, [](const auto& cmd) {
      return cmd.kind == AILUNIA_ZUI_COMMAND_BOX && cmd.fill.b == 1;
    }));
    textures.unload(icon);
  }

  void checkFractionalViewport(ZuiRenderBackend& renderer) {
    WaylandConnection connection;
    auto* registry = reinterpret_cast<wl_registry*>(proxyFor(wl_registry_interface));
    WaylandConnection::handleGlobal(&connection, registry, 1, "wl_compositor", 4);
    WaylandConnection::handleGlobal(&connection, registry, 2, "wp_viewporter", 1);
    WaylandConnection::handleGlobal(&connection, registry, 3, "wp_fractional_scale_manager_v1", 1);
    TestSurface surface(connection);
    TEST_CHECK(surface.initialize());
    surface.onConfigure(101, 103);
    TEST_CHECK(surface.bufferWidthFor(101) == 127 && surface.bufferHeightFor(103) == 129);
    RenderTarget& target = surface.renderTarget();
    target.create(surface.wlSurface(), renderer);
    target.setContentScale(surface.effectiveBufferScale());
    target.resize(127, 129);
    auto frame = [&](std::initializer_list<SubmitResult> results) {
      submitResults = results;
      nextResult = 0;
      TEST_CHECK(renderer.beginFrame(target));
      renderer.drawFullscreenTint(rgba(1, 1, 1, 1));
      renderer.endFrame(target);
      TEST_CHECK(nextResult == submitResults.size());
      submitResults.clear();
    };
    static_assert(AILUNIA_ZUI_SUBMIT_PARTIAL == 5);
    constexpr SubmitResult drawn{}, skipped{.drawn = false};
    const Crop expected{wl_fixed_from_double(126.25), wl_fixed_from_double(128.75)};
    frame({drawn});
    TEST_CHECK(committedCrop == expected);
    frame({skipped});
    TEST_CHECK(committedCrop == expected && callbackCommits == 1);

    // The new configuration would use the whole buffer. Only a successful swap may unset the old crop.
    surface.onConfigure(104, 104);
    frame({skipped});
    TEST_CHECK(committedCrop == expected && callbackCommits == 2);
    frame({drawn});
    TEST_CHECK(committedCrop == unsetCrop);
    surface.onConfigure(101, 103);
    frame({skipped});
    TEST_CHECK(committedCrop == unsetCrop && callbackCommits == 3);
    frame({drawn});
    TEST_CHECK(committedCrop == expected);

    // PARTIAL may need another submission. A no-damage final attempt
    // must not roll back the crop of an earlier, already presented frame.
    surface.onConfigure(104, 104);
    frame({{AILUNIA_ZUI_SUBMIT_PARTIAL, true, true}, skipped});
    TEST_CHECK(committedCrop == unsetCrop && callbackCommits == 3);
    surface.onConfigure(101, 103);
    frame({{AILUNIA_ZUI_SUBMIT_PARTIAL, false, true}, drawn});
    TEST_CHECK(committedCrop == expected && callbackCommits == 3);

    surface.onConfigure(104, 104);
    frame({{AILUNIA_ZUI_SUBMIT_PARTIAL, false}});
    TEST_CHECK(committedCrop == expected && callbackCommits == 4);
    frame({{AILUNIA_ZUI_SUBMIT_PARTIAL, true}});
    TEST_CHECK(committedCrop == unsetCrop && callbackCommits == 4);

    // Older shims could report an unsupported command after a buffer swap.
    surface.onConfigure(101, 103);
    frame({{AILUNIA_ZUI_ERROR_UNSUPPORTED, true}});
    TEST_CHECK(committedCrop == expected && callbackCommits == 4);
    surface.onConfigure(104, 104);
    frame({{AILUNIA_ZUI_ERROR_UNAVAILABLE, false}});
    TEST_CHECK(committedCrop == expected && callbackCommits == 5);
    frame({drawn});
    TEST_CHECK(committedCrop == unsetCrop && callbackCommits == 5);
  }
}

extern "C" {
  wl_display* __wrap_wl_proxy_get_display(wl_proxy*) { return nullptr; }
  uint32_t __wrap_wl_proxy_get_version(wl_proxy*) { return 1; }
  int __wrap_wl_proxy_add_listener(wl_proxy*, void (**)(void), void*) { return 0; }
  void __wrap_wl_proxy_destroy(wl_proxy*) {}
  wl_proxy* __wrap_wl_proxy_marshal_flags(wl_proxy* proxy, uint32_t opcode, const wl_interface* created,
                                           uint32_t, uint32_t flags, ...) {
    if (created != nullptr) return proxyFor(*created);
    if (proxy == proxyFor(wp_viewport_interface) && opcode == WP_VIEWPORT_SET_SOURCE) {
      va_list args;
      va_start(args, flags);
      const auto x = va_arg(args, wl_fixed_t);
      const auto y = va_arg(args, wl_fixed_t);
      pendingCrop = {va_arg(args, wl_fixed_t), va_arg(args, wl_fixed_t)};
      va_end(args);
      const auto origin = pendingCrop == unsetCrop ? wl_fixed_from_int(-1) : 0;
      TEST_CHECK(x == origin && y == origin);
    } else if (proxy == proxyFor(wl_surface_interface) && opcode == WL_SURFACE_COMMIT) {
      committedCrop = pendingCrop;
      ++callbackCommits;
    }
    return nullptr;
  }
  ailunia_zui* __wrap_ailunia_zui_create(const ailunia_zui_surface*, ailunia_zui_size, int32_t*) {
    static char canvas;
    if (liveCanvases++ == 0) ++atlasGeneration;
    return reinterpret_cast<ailunia_zui*>(&canvas);
  }
  void __wrap_ailunia_zui_destroy(ailunia_zui*) {
    TEST_CHECK(liveCanvases > 0);
    if (--liveCanvases == 0) {
      atlas.clear();
      allocatedPages = 0;
    }
  }
  uint64_t __wrap_ailunia_zui_atlas_generation(const ailunia_zui*) { return atlasGeneration; }
  int32_t __wrap_ailunia_zui_uses_lavapipe(const ailunia_zui*) { return 0; }
  void __wrap_ailunia_zui_set_idle_release(ailunia_zui*, int allow) { releaseWhenIdle = allow != 0; }
  int32_t __wrap_ailunia_zui_picture_present(ailunia_zui*, const char* key) { return atlas.contains(key); }
  int32_t __wrap_ailunia_zui_picture(ailunia_zui*, const char* key, uint32_t w, uint32_t h, const uint8_t* data) {
    TEST_CHECK((w == 1 && h == 1) || (w == 3 && h == 2));
    if (rejectUpload) return AILUNIA_ZUI_ERROR_OUT_OF_MEMORY;
    std::copy_n(data, 4, atlas[key].begin());
    ++uploads;
    return AILUNIA_ZUI_OK;
  }
  int32_t __wrap_ailunia_zui_picture_exact(ailunia_zui* ctx, const char* key, uint32_t w, uint32_t h, const uint8_t* data) {
    TEST_CHECK(key[0] == 'w');
    ++exactUploads;
    return __wrap_ailunia_zui_picture(ctx, key, w, h, data);
  }
  int32_t __wrap_ailunia_zui_picture_repeat(ailunia_zui* ctx, const char* key, uint32_t w, uint32_t h, const uint8_t* data) {
    TEST_CHECK(key[0] == 'r' && w == 1 && h == 1);
    ++repeatUploads;
    return __wrap_ailunia_zui_picture(ctx, key, w, h, data);
  }
  void __wrap_ailunia_zui_picture_drop(ailunia_zui*, const char* key) { atlas.erase(key); }
  uint64_t __wrap_ailunia_zui_now_ns() { return 1; }
  int32_t __wrap_ailunia_zui_glyph_page(ailunia_zui*, int, uint32_t* page) {
    *page = ++allocatedPages;
    return AILUNIA_ZUI_OK;
  }
  void __wrap_ailunia_zui_glyph_update(ailunia_zui*, uint32_t page, uint32_t x, uint32_t y, uint32_t width,
                                       uint32_t height, const uint8_t*, uint32_t) {
    ++glyphUpdates;
    TEST_CHECK(page > 0 && page <= allocatedPages);
    TEST_CHECK(x + width <= 1024 && y + height <= 1024);
  }
  int32_t __wrap_ailunia_zui_submit(ailunia_zui*, uint64_t, const ailunia_zui_command* cmds, size_t count,
                                    const ailunia_zui_quad* quads, size_t quadCount, ailunia_zui_color,
                                    ailunia_zui_frame* frame) {
    TEST_CHECK(frame && (cmds || !count) && (quads || !quadCount));
    commands.clear();
    if (count) commands.assign(cmds, cmds + count);
    submittedQuads.clear();
    if (quadCount) submittedQuads.assign(quads, quads + quadCount);
    SubmitResult result;
    if (!submitResults.empty()) {
      TEST_CHECK(nextResult < submitResults.size());
      result = submitResults[nextResult++];
    }
    frame->drawn = result.drawn;
    frame->more = result.more;
    if (result.drawn) committedCrop = pendingCrop;
    return result.status;
  }
}

int main() {
  {
    // A theme transition is a repaint, not necessarily a new layout.
    Image image;
    const auto* node = dynamic_cast<const ImageNode*>(image.children().front().get());
    TEST_CHECK(node != nullptr);
    Palette colors{};
    colors.surface = rgba(1, 0, 0);
    setPalette(colors);
    image.setPaletteScrim([] {
      ImageScrim shade{.enabled = true};
      shade.stops[0].color = colorForRole(ColorRole::Surface);
      return shade;
    });
    TEST_CHECK(node->scrim().stops[0].color == colors.surface);
    colors.surface = rgba(0, 0, 1);
    setPalette(colors);
    TEST_CHECK(node->scrim().stops[0].color == colors.surface);
    image.setScrim({});
    setPalette(Palette{});
    TEST_CHECK(!node->scrim().enabled);
  }

  ZuiRenderBackend renderer;
  RenderTarget target;
  char surface;
  target.create(reinterpret_cast<wl_surface*>(&surface), renderer);
  target.resize(120, 80);
  target.setContentScale(2);
  auto layer = renderer.createFramebuffer(40, 30);
  const GlyphAtlasQuad glyph{{7, 9, 5, 8}, {12, 4, 5, 8}};
  const Color white = rgba(1, 1, 1, 1);

  // Cache a text layer, then replay it in a different frame after the frame-local quads were cleared.
  TEST_CHECK(renderer.beginFrame(target));
  renderer.bindFramebuffer(*layer);
  renderer.drawGlyphAtlas(7, &glyph, 1, white, Mat3::identity());
  renderer.bindDefaultFramebuffer();
  renderer.drawFullscreenTint(white);
  renderer.endFrame(target);
  TEST_CHECK(renderer.beginFrame(target));
  renderer.drawFullscreenTexture(layer->colorTexture(), false);
  renderer.endFrame(target);
  const auto text = std::ranges::find(commands, AILUNIA_ZUI_COMMAND_GLYPHS, &ailunia_zui_command::kind);
  TEST_CHECK(text != commands.end());
  TEST_CHECK(text->quad_count == 1 && text->quad_offset < submittedQuads.size());
  const auto& replay = submittedQuads[text->quad_offset];
  TEST_CHECK(replay.dest.x == glyph.dest[0] && replay.source.x == glyph.source[0]);

  for (const auto scissor : {RenderScissor{10, 20, 0, 8}, RenderScissor{130, 16, 12, 8}}) {
    TEST_CHECK(renderer.beginFrame(target));
    renderer.setScissor(scissor);
    renderer.drawFullscreenTint(white);
    renderer.disableScissor();
    renderer.drawFullscreenTint(white);
    renderer.endFrame(target);
    TEST_CHECK(commands.size() == 4 && commands[0].kind == AILUNIA_ZUI_COMMAND_PUSH);
    TEST_CHECK(commands[0].flags & AILUNIA_ZUI_FLAG_HAS_CLIP);
    TEST_CHECK(commands[0].clip.width == 0 || commands[0].clip.height == 0);
    TEST_CHECK(commands[1].kind == AILUNIA_ZUI_COMMAND_BOX && commands[2].kind == AILUNIA_ZUI_COMMAND_POP);
    TEST_CHECK(commands[3].kind == AILUNIA_ZUI_COMMAND_BOX);
  }
  TEST_CHECK(renderer.beginFrame(target));
  std::vector<uint8_t> pixels(600 * 12 * 4, 255);
  const auto first = renderer.uploadGlyphBitmap(600, 12, pixels.data(), 600 * 4);
  const auto second = renderer.uploadGlyphBitmap(600, 12, pixels.data(), 600 * 4);
  TEST_CHECK(first && second && first->page == second->page);
  TEST_CHECK(second->x == 0 && second->y == 13 && allocatedPages == 1);
  TEST_CHECK(!renderer.uploadGlyphBitmap(1025, 1, pixels.data(), 1025 * 4));
  renderer.drawFullscreenTint(white);
  renderer.endFrame(target);
  checkBlur(renderer, target);
  checkProgress(renderer, target);
  TEST_CHECK(!releaseWhenIdle);
  target.setReleaseSwapchainWhenIdle(true);
  checkPictureLifetime(renderer, target);
  TEST_CHECK(releaseWhenIdle && exactUploads > 0);
  target.setReleaseSwapchainWhenIdle(false);
  checkWallpaperProjection(renderer, target);
  checkInvalidRepeat(renderer, target);
  checkCardShadow(renderer, target);
  TEST_CHECK(!releaseWhenIdle);
  checkIconMasks(renderer, target);
  checkGraphs(renderer, target);
  checkFractionalViewport(renderer);
  checkAtlasLifetime(renderer, target);
}
