// Diagnostic Cairo compositor for zui pictures and glyph pages. Both colour
// surfaces are already premultiplied. Sampling here is single-level bilinear.
#pragma once

#include "soft5-shapes.h"
#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>

namespace soft5 {
namespace image_detail {

using Pattern = std::unique_ptr<cairo_pattern_t, decltype(&cairo_pattern_destroy)>;
using shape_detail::packed;

inline bool validRect(const ailunia_zui_rect& r) {
  return shape_detail::finiteBox(r) && r.width > 0 && r.height > 0;
}

inline bool validImage(cairo_surface_t* image, cairo_format_t format) {
  return image && cairo_surface_status(image) == CAIRO_STATUS_SUCCESS
      && cairo_surface_get_type(image) == CAIRO_SURFACE_TYPE_IMAGE
      && cairo_image_surface_get_format(image) == format
      && cairo_image_surface_get_width(image) > 0 && cairo_image_surface_get_height(image) > 0;
}

// zui applies tone to sampled, premultiplied pixels before applying the scrim.
inline bool tonePixels(cairo_surface_t* image, double saturation, double brightness) {
  if (!validImage(image, CAIRO_FORMAT_ARGB32)) return false;
  cairo_surface_flush(image);
  auto* data = cairo_image_surface_get_data(image);
  const int stride = cairo_image_surface_get_stride(image);
  const int w = cairo_image_surface_get_width(image), h = cairo_image_surface_get_height(image);
  if (!data) return false;
  for (int y = 0; y < h; ++y) {
    auto* row = reinterpret_cast<std::uint32_t*>(data + static_cast<std::size_t>(y) * stride);
    for (int x = 0; x < w; ++x) {
      const std::uint32_t pixel = row[x];
      const double a = pixel >> 24, r = (pixel >> 16) & 255, g = (pixel >> 8) & 255, b = pixel & 255;
      const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
      auto channel = [&](double value) {
        return static_cast<std::uint32_t>(std::clamp((l + (value - l) * saturation) * brightness, 0.0, a) + 0.5);
      };
      row[x] = (pixel & 0xff000000U) | (channel(r) << 16) | (channel(g) << 8) | channel(b);
    }
  }
  cairo_surface_mark_dirty(image);
  return cairo_surface_status(image) == CAIRO_STATUS_SUCCESS;
}

inline bool scrim(cairo_t* cr, const ailunia_zui_command& c, const ailunia_zui_rect& box) {
  if (c.stop_count < 2 || c.stop_count > 4 || !std::isfinite(c.gradient_angle)) return false;
  const double angle = c.gradient_angle * std::numbers::pi / 180.0;
  const double dx = std::sin(angle), dy = -std::cos(angle);
  const double reach = std::abs(box.width * dx) + std::abs(box.height * dy);
  const double cx = box.x + box.width * 0.5, cy = box.y + box.height * 0.5;
  // Contain may legitimately put the outer stops beyond the fitted image.
  const double lo = std::min(0.0F, c.scrim_position[0]);
  const double hi = std::max(1.0F, c.scrim_position[c.stop_count - 1]);
  Pattern gradient(cairo_pattern_create_linear(
      cx + (lo - 0.5) * reach * dx, cy + (lo - 0.5) * reach * dy,
      cx + (hi - 0.5) * reach * dx, cy + (hi - 0.5) * reach * dy), cairo_pattern_destroy);
  for (std::uint32_t i = 0; i < c.stop_count; ++i) {
    const double p = c.scrim_position[i];
    if (!std::isfinite(p) || (i && p < c.scrim_position[i - 1])) return false;
    const auto col = c.stop_color[i];
    if (!shape_detail::finiteColor(col)) return false;
    cairo_pattern_add_color_stop_rgba(gradient.get(), (p - lo) / (hi - lo),
        packed(col.r), packed(col.g), packed(col.b), packed(col.a));
  }
  if (cairo_pattern_status(gradient.get()) != CAIRO_STATUS_SUCCESS) return false;
  // ATOP keeps the image alpha and weights the gradient by that same alpha.
  cairo_set_operator(cr, CAIRO_OPERATOR_ATOP);
  cairo_set_source(cr, gradient.get());
  cairo_paint(cr);
  return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

} // namespace image_detail

inline bool picture(cairo_t* cr, const ailunia_zui_command& c, cairo_surface_t* rgba, double opacity) {
  using namespace image_detail;
  const bool erase = c.kind == AILUNIA_ZUI_COMMAND_ERASE;
  constexpr unsigned flags = AILUNIA_ZUI_FLAG_FLIP_Y | AILUNIA_ZUI_FLAG_HAS_TONE | AILUNIA_ZUI_FLAG_HAS_SCRIM;
  if (!cr || cairo_status(cr) != CAIRO_STATUS_SUCCESS || !validImage(rgba, CAIRO_FORMAT_ARGB32)
      || (!erase && c.kind != AILUNIA_ZUI_COMMAND_PICTURE) || (c.flags & ~flags)
      || !validRect(c.rect) || !shape_detail::finiteRadii(c.radii)
      || !std::isfinite(opacity) || !std::isfinite(c.opacity)) return false;

  const double iw = cairo_image_surface_get_width(rgba), ih = cairo_image_surface_get_height(rgba);
  auto box = c.rect;
  double sx = iw / box.width, sy = ih / box.height, left = 0, top = 0;
  switch (c.fit) {
    case AILUNIA_ZUI_FIT_FILL: break;
    case AILUNIA_ZUI_FIT_CONTAIN:
      sx = sy = std::max(sx, sy);
      box.width = static_cast<float>(iw / sx);
      box.height = static_cast<float>(ih / sy);
      box.x += (c.rect.width - box.width) * 0.5F;
      box.y += (c.rect.height - box.height) * 0.5F;
      break;
    case AILUNIA_ZUI_FIT_COVER:
      sx = sy = std::min(sx, sy);
      left = (iw - box.width * sx) * 0.5;
      top = (ih - box.height * sy) * 0.5;
      break;
    case AILUNIA_ZUI_FIT_REPEAT:
      if (!validRect(c.clip)) return false;
      sx = iw / c.clip.width;
      sy = ih / c.clip.height;
      break;
    default: return false;
  }
  if (!validRect(box)) return false;
  if (c.flags & AILUNIA_ZUI_FLAG_FLIP_Y) {
    // Reflect the entire rectangle, including a partial final tile.
    top += sy * box.height;
    sy = -sy;
  }
  cairo_matrix_t matrix;
  cairo_matrix_init(&matrix, sx, 0, 0, sy, left - sx * box.x, top - sy * box.y);
  Pattern source(cairo_pattern_create_for_surface(rgba), cairo_pattern_destroy);
  cairo_pattern_set_extend(source.get(), c.fit == AILUNIA_ZUI_FIT_REPEAT ? CAIRO_EXTEND_REPEAT : CAIRO_EXTEND_PAD);
  cairo_pattern_set_filter(source.get(), CAIRO_FILTER_BILINEAR);
  cairo_pattern_set_matrix(source.get(), &matrix);
  if (cairo_pattern_status(source.get()) != CAIRO_STATUS_SUCCESS) return false;

  const bool tone = !erase && (c.flags & AILUNIA_ZUI_FLAG_HAS_TONE);
  const bool gradient = !erase && (c.flags & AILUNIA_ZUI_FLAG_HAS_SCRIM);
  if (tone && (!std::isfinite(c.tone[0]) || !std::isfinite(c.tone[1]))) return false;
  const auto toneValue = [](float f) {
    return std::clamp(std::round(f * 128.0), 0.0, 255.0) / 128.0;
  };
  const double saturation = tone ? toneValue(c.tone[0]) : 1;
  const double brightness = tone ? toneValue(c.tone[1]) : 1;
  const bool adjust = saturation != 1 || brightness != 1;
  if (adjust || gradient) {
    // Only effects need an intermediate. Apply rounded and parent clips just once
    // on the final composite, keeping the temporary bounded by the visible area.
    double x1, y1, x2, y2;
    cairo_clip_extents(cr, &x1, &y1, &x2, &y2);
    x1 = std::max(x1, double(box.x));
    y1 = std::max(y1, double(box.y));
    x2 = std::min(x2, double(box.x) + box.width);
    y2 = std::min(y2, double(box.y) + box.height);
    if (x2 <= x1 || y2 <= y1) return true;
    cairo_save(cr);
    cairo_reset_clip(cr);
    cairo_new_path(cr);
    cairo_rectangle(cr, x1 - 1, y1 - 1, x2 - x1 + 2, y2 - y1 + 2);
    cairo_clip(cr);
    cairo_push_group_with_content(cr, CAIRO_CONTENT_COLOR_ALPHA);
    cairo_set_source(cr, source.get());
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    const bool ok = (!adjust || tonePixels(cairo_get_group_target(cr), saturation, brightness))
        && (!gradient || scrim(cr, c, box));
    source.reset(cairo_pop_group(cr));
    cairo_restore(cr);
    if (!ok || cairo_pattern_status(source.get()) != CAIRO_STATUS_SUCCESS) return false;
  }

  cairo_save(cr);
  cairo_new_path(cr);
  if (erase) cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  rounded(cr, box, c.radii);
  cairo_clip(cr);
  cairo_set_source(cr, source.get());
  cairo_set_operator(cr, erase ? CAIRO_OPERATOR_DEST_OUT : CAIRO_OPERATOR_OVER);
  // Erase uses only the texel's coverage. Premultiplied red cannot exceed alpha.
  if (erase) cairo_paint(cr);
  else cairo_paint_with_alpha(cr, std::clamp(opacity, 0.0, 1.0) * std::clamp(c.opacity, 0.0F, 1.0F));
  cairo_restore(cr);
  return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

inline bool glyphs(cairo_t* cr, const ailunia_zui_command& c, const ailunia_zui_quad* quads,
                   std::size_t total, cairo_surface_t* page, bool colored, double opacity) {
  using namespace image_detail;
  if (!cr || cairo_status(cr) != CAIRO_STATUS_SUCCESS || c.kind != AILUNIA_ZUI_COMMAND_GLYPHS
      || c.flags != 0 || !std::isfinite(opacity) || !shape_detail::finiteColor(c.fill) || c.quad_offset > total
      || c.quad_count > total - c.quad_offset) return false;
  if (!c.quad_count) return true;
  if (!quads || !validImage(page, colored ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_A8)) return false;
  quads += c.quad_offset;
  const double w = cairo_image_surface_get_width(page), h = cairo_image_surface_get_height(page);
  for (std::size_t i = 0; i < c.quad_count; ++i) {
    const auto& q = quads[i];
    const auto& s = q.source;
    if (!validRect(q.dest) || !validRect(s) || s.x < 0 || s.y < 0
        || double(s.x) + s.width > w || double(s.y) + s.height > h) return false;
  }
  const double alpha = std::clamp(opacity, 0.0, 1.0) * packed(c.fill.a);
  Pattern atlas(cairo_pattern_create_for_surface(page), cairo_pattern_destroy);
  cairo_pattern_set_filter(atlas.get(), CAIRO_FILTER_BILINEAR);
  cairo_pattern_set_extend(atlas.get(), CAIRO_EXTEND_PAD);
  if (cairo_pattern_status(atlas.get()) != CAIRO_STATUS_SUCCESS) return false;
  cairo_save(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  // The glyph bitmap already contains antialiasing. The shader applies a hard
  // inside test to the destination quad, including to stretched shadow slices.
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  if (!colored) cairo_set_source_rgba(cr, packed(c.fill.r), packed(c.fill.g), packed(c.fill.b), alpha);
  cairo_new_path(cr);
  for (std::size_t i = 0; i < c.quad_count; ++i) {
    const auto& d = quads[i].dest;
    const auto& s = quads[i].source;
    const double sx = double(s.width) / d.width, sy = double(s.height) / d.height;
    cairo_matrix_t matrix;
    cairo_matrix_init(&matrix, sx, 0, 0, sy, s.x - sx * d.x, s.y - sy * d.y);
    cairo_pattern_set_matrix(atlas.get(), &matrix);
    if (cairo_pattern_status(atlas.get()) != CAIRO_STATUS_SUCCESS) break;
    cairo_save(cr);
    cairo_rectangle(cr, d.x, d.y, d.width, d.height);
    cairo_clip(cr);
    if (colored) {
      cairo_set_source(cr, atlas.get());
      cairo_paint_with_alpha(cr, alpha);
    } else {
      cairo_mask(cr, atlas.get());
    }
    cairo_restore(cr);
  }
  cairo_restore(cr);
  return cairo_status(cr) == CAIRO_STATUS_SUCCESS && cairo_pattern_status(atlas.get()) == CAIRO_STATUS_SUCCESS;
}

} // namespace soft5
