#include "render/codecs/svg_rasterizer.h"

#include <algorithm>
#include <cairo.h>
#include <cmath>
#include <cstddef>
#ifdef AILUNIA_CPU_RENDERER
#include <dlfcn.h>
#endif
#include <utility>
#include <vector>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wexpansion-to-defined"
#include <librsvg/rsvg.h>
#pragma GCC diagnostic pop

namespace codecs {

  namespace {

#ifdef AILUNIA_CPU_RENDERER
    // A PNG-only session need not initialize librsvg and its image loaders.
    // Resolve the same ABI on the first SVG, even when decoded on a worker.
    // Keep it loaded: GObject types can outlive the last RsvgHandle.
    struct SvgApi {
      void* library = dlopen("librsvg-2.so.2", RTLD_NOW | RTLD_LOCAL);

      template <typename Fn> Fn get(const char* name) const {
        return library != nullptr ? reinterpret_cast<Fn>(dlsym(library, name)) : nullptr;
      }

      decltype(&rsvg_handle_new_from_data) create = get<decltype(create)>("rsvg_handle_new_from_data");
      decltype(&rsvg_handle_set_stylesheet) style = get<decltype(style)>("rsvg_handle_set_stylesheet");
      decltype(&rsvg_handle_get_intrinsic_size_in_pixels) size =
          get<decltype(size)>("rsvg_handle_get_intrinsic_size_in_pixels");
      decltype(&rsvg_handle_get_intrinsic_dimensions) dimensions =
          get<decltype(dimensions)>("rsvg_handle_get_intrinsic_dimensions");
      decltype(&rsvg_handle_render_document) render = get<decltype(render)>("rsvg_handle_render_document");
    };
#else
    struct SvgApi {
      static constexpr auto create = rsvg_handle_new_from_data;
      static constexpr auto style = rsvg_handle_set_stylesheet;
      static constexpr auto size = rsvg_handle_get_intrinsic_size_in_pixels;
      static constexpr auto dimensions = rsvg_handle_get_intrinsic_dimensions;
      static constexpr auto render = rsvg_handle_render_document;
    };
#endif

    // Convert a cairo ARGB32 image surface (premultiplied BGRA on little-endian)
    // into the non-premultiplied RGBA buffer the rest of the pipeline expects.
    void argb32ToRgba(const unsigned char* src, int srcStride, std::uint8_t* dst, int width, int height) {
      for (int y = 0; y < height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(src + (y * srcStride));
        std::uint8_t* outRow = dst + (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4U);
        for (int x = 0; x < width; ++x) {
          const std::uint32_t pixel = row[x];
          const auto a = static_cast<std::uint8_t>((pixel >> 24) & 0xFF);
          auto r = static_cast<std::uint8_t>((pixel >> 16) & 0xFF);
          auto g = static_cast<std::uint8_t>((pixel >> 8) & 0xFF);
          auto b = static_cast<std::uint8_t>(pixel & 0xFF);
          if (a != 0 && a != 255) {
            // Un-premultiply, rounding to nearest.
            r = static_cast<std::uint8_t>(std::min(255, ((r * 255) + (a / 2)) / a));
            g = static_cast<std::uint8_t>(std::min(255, ((g * 255) + (a / 2)) / a));
            b = static_cast<std::uint8_t>(std::min(255, ((b * 255) + (a / 2)) / a));
          }
          outRow[(x * 4) + 0] = r;
          outRow[(x * 4) + 1] = g;
          outRow[(x * 4) + 2] = b;
          outRow[(x * 4) + 3] = a;
        }
      }
    }

  } // namespace

  std::expected<LoadedImageFile, std::string>
  rasterizeSvg(std::span<const std::uint8_t> data, int targetSize, std::string_view stylesheet) {
    GError* gerror = nullptr;
    static const SvgApi api;
#ifdef AILUNIA_CPU_RENDERER
    if (!api.create || !api.style || !api.size || !api.dimensions || !api.render) {
      return std::unexpected("failed to load the required librsvg-2.so.2 API");
    }
#endif
    RsvgHandle* handle = api.create(data.data(), data.size(), &gerror);
    if (handle == nullptr) {
      std::string error = std::string("failed to parse SVG: ") + (gerror != nullptr ? gerror->message : "unknown");
      if (gerror != nullptr) {
        g_error_free(gerror);
      }
      return std::unexpected(std::move(error));
    }
    if (!stylesheet.empty()
        && api.style(
               handle, reinterpret_cast<const guint8*>(stylesheet.data()), stylesheet.size(), &gerror
           ) == FALSE) {
      std::string error =
          std::string("failed to apply SVG stylesheet: ") + (gerror != nullptr ? gerror->message : "unknown");
      if (gerror != nullptr) {
        g_error_free(gerror);
      }
      g_object_unref(handle);
      return std::unexpected(std::move(error));
    }

    // Determine intrinsic pixel size. Many real-world SVGs (e.g. viewBox-only)
    // do not advertise pixel dimensions, so fall back to the viewBox or to a
    // sensible default before computing the render scale.
    gdouble intrinsicW = 0.0;
    gdouble intrinsicH = 0.0;
    gboolean hasIntrinsic = api.size(handle, &intrinsicW, &intrinsicH);
    if (hasIntrinsic == FALSE || intrinsicW <= 0.0 || intrinsicH <= 0.0) {
      gboolean outHasW = FALSE;
      RsvgLength outW{};
      gboolean outHasH = FALSE;
      RsvgLength outH{};
      gboolean outHasViewbox = FALSE;
      RsvgRectangle outViewbox{};
      api.dimensions(handle, &outHasW, &outW, &outHasH, &outH, &outHasViewbox, &outViewbox);
      if (outHasViewbox == TRUE && outViewbox.width > 0.0 && outViewbox.height > 0.0) {
        intrinsicW = outViewbox.width;
        intrinsicH = outViewbox.height;
      } else {
        intrinsicW = 512.0;
        intrinsicH = 512.0;
      }
    }

    int width = static_cast<int>(std::round(intrinsicW));
    int height = static_cast<int>(std::round(intrinsicH));
    if (targetSize > 0) {
      const double maxSide = std::max(intrinsicW, intrinsicH);
      const double scale = static_cast<double>(targetSize) / maxSide;
      width = std::max(1, static_cast<int>(std::round(intrinsicW * scale)));
      height = std::max(1, static_cast<int>(std::round(intrinsicH * scale)));
    }
    if (width <= 0 || height <= 0) {
      g_object_unref(handle);
      return std::unexpected("invalid SVG dimensions");
    }

    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
      cairo_surface_destroy(surface);
      g_object_unref(handle);
      return std::unexpected("failed to create cairo surface");
    }

    cairo_t* cr = cairo_create(surface);
    RsvgRectangle viewport{
        .x = 0.0,
        .y = 0.0,
        .width = static_cast<double>(width),
        .height = static_cast<double>(height),
    };
    GError* renderError = nullptr;
    if (api.render(handle, cr, &viewport, &renderError) == FALSE) {
      std::string error =
          std::string("failed to render SVG: ") + (renderError != nullptr ? renderError->message : "unknown");
      if (renderError != nullptr) {
        g_error_free(renderError);
      }
      cairo_destroy(cr);
      cairo_surface_destroy(surface);
      g_object_unref(handle);
      return std::unexpected(std::move(error));
    }
    cairo_destroy(cr);
    cairo_surface_flush(surface);

    LoadedImageFile loaded{
        .rgba = std::vector<std::uint8_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U),
        .width = width,
        .height = height,
        .sourceWidth = width,
        .sourceHeight = height,
    };
    argb32ToRgba(
        cairo_image_surface_get_data(surface), cairo_image_surface_get_stride(surface), loaded.rgba.data(), width,
        height
    );

    cairo_surface_destroy(surface);
    g_object_unref(handle);
    return loaded;
  }

} // namespace codecs
