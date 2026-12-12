// Diagnostic CPU implementation of the shape commands in zui-shim/src/shim.zig.
// Cairo supplies vector coverage, so fractional edges and FreeType strokes may
// differ from zui's fwidth coverage and resampled masks. No persistent surfaces.
#pragma once

#include "ailunia_zui.h"
#include <cairo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace soft5 {
namespace shape_detail {
using Box = ailunia_zui_rect;
using Radii = ailunia_zui_radii;
using Color = ailunia_zui_color;
using Cmd = ailunia_zui_command;
constexpr double pi = std::numbers::pi_v<double>;

inline bool finiteBox(Box b) {
  return std::isfinite(b.x) && std::isfinite(b.y) && std::isfinite(b.width) && std::isfinite(b.height);
}
inline bool finiteRadii(Radii r) {
  return std::isfinite(r.top_left) && std::isfinite(r.top_right) &&
         std::isfinite(r.bottom_right) && std::isfinite(r.bottom_left);
}
inline bool finiteColor(Color c) {
  return std::isfinite(c.r) && std::isfinite(c.g) && std::isfinite(c.b) && std::isfinite(c.a);
}
inline Radii corners(Box b, Radii r, float spread = 0) {
  const float limit = std::max(0.f, std::min(b.width, b.height) * .5f);
  const auto radius = [&](float v) { return std::clamp(v + spread, 0.f, limit); };
  return {radius(r.top_left), radius(r.top_right), radius(r.bottom_right), radius(r.bottom_left)};
}
// scene.zig packs straight channels after command alpha, before group alpha.
inline double packed(double x) { return std::round(std::clamp(x, 0., 1.) * 255.) / 255.; }
inline void source(cairo_t* cr, Color c, double parent, double own) {
  cairo_set_source_rgba(cr, packed(c.r), packed(c.g), packed(c.b), parent * packed(c.a * own));
}
inline void stop(cairo_pattern_t* p, double at, Color c, double parent, double own) {
  cairo_pattern_add_color_stop_rgba(p, at, packed(c.r), packed(c.g), packed(c.b), parent * packed(c.a * own));
}
} // namespace shape_detail

// Append one closed subpath. The caller decides whether to fill or clip.
inline void rounded(cairo_t* cr, ailunia_zui_rect box, ailunia_zui_radii radii) {
  using shape_detail::pi;
  if (!cr || !(box.width > 0 && box.height > 0) || !shape_detail::finiteBox(box) ||
      !shape_detail::finiteRadii(radii)) return;
  const auto r = shape_detail::corners(box, radii);
  const double l = box.x, t = box.y, b = t + box.height, x = l + box.width;
  if (r.top_left == 0 && r.top_right == 0 && r.bottom_right == 0 && r.bottom_left == 0) {
    cairo_rectangle(cr, l, t, box.width, box.height);
    return;
  }
  cairo_move_to(cr, l + r.top_left, t);
  cairo_line_to(cr, x - r.top_right, t);
  if (r.top_right > 0) cairo_arc(cr, x - r.top_right, t + r.top_right, r.top_right, -pi / 2, 0);
  cairo_line_to(cr, x, b - r.bottom_right);
  if (r.bottom_right > 0) cairo_arc(cr, x - r.bottom_right, b - r.bottom_right, r.bottom_right, 0, pi / 2);
  cairo_line_to(cr, l + r.bottom_left, b);
  if (r.bottom_left > 0) cairo_arc(cr, l + r.bottom_left, b - r.bottom_left, r.bottom_left, pi / 2, pi);
  cairo_line_to(cr, l, t + r.top_left);
  if (r.top_left > 0) cairo_arc(cr, l + r.top_left, t + r.top_left, r.top_left, pi, pi * 1.5);
  cairo_close_path(cr);
}

namespace shape_detail {
// Intersect the transformed rectangle with the device clip. A larger group
// or offscreen shadow never needs a full-screen temporary allocation.
struct Bounds { int left, top, right, bottom; };
inline bool bounds(cairo_t* cr, const cairo_matrix_t& m, Box box, double pad, Bounds& out) {
  double x = box.x + .5 * box.width, y = box.y + .5 * box.height;
  cairo_matrix_transform_point(&m, &x, &y);
  const double w = std::abs(m.xx) * (.5 * box.width + pad) + std::abs(m.xy) * (.5 * box.height + pad);
  const double h = std::abs(m.yx) * (.5 * box.width + pad) + std::abs(m.yy) * (.5 * box.height + pad);
  double l, t, r, b;
  cairo_identity_matrix(cr);
  cairo_clip_extents(cr, &l, &t, &r, &b);
  l = std::max(l, x - w);
  t = std::max(t, y - h);
  r = std::min(r, x + w);
  b = std::min(b, y + h);
  if (!(std::isfinite(w) && std::isfinite(h) && std::isfinite(x) && std::isfinite(y))) return false;
  if (l >= r || t >= b) { out = {}; return true; }
  if (!(l >= -1e8 && t >= -1e8 && r <= 1e8 && b <= 1e8)) return false;
  out = {int(std::floor(l)), int(std::floor(t)), int(std::ceil(r)), int(std::ceil(b))};
  return true;
}

// zui.frag computes 0.5 - 0.5 * erf(d / (sqrt(2) * sigma)).
// Quantize the signed distance in units of sigma into an A8 coverage table.
inline unsigned char gaussian(double v) {
  if (v <= -4.) return 255;
  if (v >= 4.) return 0;
  static const auto table = [] {
    std::array<unsigned char, 2049> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
      const double d = (double(i) - 1024.) / 256.;
      values[i] = static_cast<unsigned char>(std::lround(127.5 * std::erfc(d / std::numbers::sqrt2)));
    }
    return values;
  }();
  return table[static_cast<std::size_t>(1024.5 + 256. * v)];
}

inline bool shadow(cairo_t* cr, const Cmd& c, double parent, double own) {
  if (c.flags != 0 || !finiteBox(c.clip) || !finiteColor(c.fill) || !finiteRadii(c.radii)) return false;
  const float spread = c.clip.height;
  const Box b{c.rect.x + c.clip.x - spread, c.rect.y + c.clip.y - spread,
              c.rect.width + 2 * spread, c.rect.height + 2 * spread};
  if (!finiteBox(b)) return false;
  if (b.width <= 0 || b.height <= 0 || c.fill.a <= 0 || own == 0 || parent == 0) return true;
  const auto r = corners(b, c.radii, spread);
  const double soft = std::max(0.f, c.clip.width);
  const double inverseSigma = 1. / std::max(soft * .5, .0001);
  cairo_matrix_t m;
  cairo_get_matrix(cr, &m);
  const double scale = std::min(std::hypot(m.xx, m.yx), std::hypot(m.xy, m.yy));
  const double pad = 1.5 * soft + 1. / std::max(scale, .0001);
  Bounds area;
  if (!bounds(cr, m, b, pad, area) || cairo_matrix_invert(&m) != CAIRO_STATUS_SUCCESS) return false;
  if (area.right <= area.left || area.bottom <= area.top) return true;
  const double hw = .5 * b.width, hh = .5 * b.height;
  m.x0 -= b.x + hw;
  m.y0 -= b.y + hh;
  const int tw = std::min(1024, area.right - area.left), th = std::min(32, area.bottom - area.top);
  auto* mask = cairo_image_surface_create(CAIRO_FORMAT_A8, tw, th);
  if (cairo_surface_status(mask) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(mask);
    return false;
  }
  const int stride = cairo_image_surface_get_stride(mask);
  source(cr, c.fill, parent, own);
  for (int y = area.top; y < area.bottom; y += th) {
    const int height = std::min(th, area.bottom - y);
    for (int x = area.left; x < area.right; x += tw) {
      const int width = std::min(tw, area.right - x);
      cairo_surface_flush(mask);
      auto* data = cairo_image_surface_get_data(mask);
      if (!data || cairo_surface_status(mask) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(mask);
        return false;
      }
      for (int j = 0; j < height; ++j) {
        double px = x + .5, py = y + j + .5;
        cairo_matrix_transform_point(&m, &px, &py);
        auto* row = data + j * stride;
        for (int i = 0; i < width; ++i, px += m.xx, py += m.yx) {
          const double u = std::abs(px) - hw, v = std::abs(py) - hh;
          const double radius = py > 0 ? (px > 0 ? r.bottom_right : r.bottom_left)
                                       : (px > 0 ? r.top_right : r.top_left);
          const double a = u + radius, d = v + radius;
          const double distance = (a > 0 && d > 0) ? std::sqrt(a * a + d * d) - radius : std::max(u, v);
          row[i] = (u > pad || v > pad) ? 0 : gaussian(distance * inverseSigma);
        }
      }
      cairo_surface_mark_dirty_rectangle(mask, 0, 0, width, height);
      cairo_save(cr);
      cairo_rectangle(cr, x, y, width, height);
      cairo_clip(cr);
      cairo_mask_surface(cr, mask, x, y);
      cairo_restore(cr);
    }
  }
  cairo_surface_destroy(mask);
  return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

inline bool box(cairo_t* cr, const Cmd& c, double parent, double own) {
  const Box b = c.rect;
  if ((c.flags & ~AILUNIA_ZUI_FLAG_HAS_EDGE) || !finiteRadii(c.radii) || !finiteColor(c.fill) ||
      (c.fill_kind != AILUNIA_ZUI_FILL_SOLID && c.fill_kind != AILUNIA_ZUI_FILL_LINEAR)) return false;
  const bool linear = c.fill_kind == AILUNIA_ZUI_FILL_LINEAR && c.stop_count >= 2;
  if (linear) {
    if (c.stop_count > 4 || !std::isfinite(c.gradient_angle)) return false;
    for (unsigned i = 0; i < c.stop_count; ++i) {
      const double at = c.stop_position[i];
      if (!finiteColor(c.stop_color[i]) || !(at >= 0 && at <= 1) || (i && at < c.stop_position[i - 1])) return false;
    }
  }
  if ((c.flags & AILUNIA_ZUI_FLAG_HAS_EDGE) && (!finiteColor(c.edge) || !std::isfinite(c.edge_width))) return false;
  const float inset = (c.flags & AILUNIA_ZUI_FLAG_HAS_EDGE) ? std::max(0.f, c.edge_width) : 0.f;
  if (b.width <= 0 || b.height <= 0 || parent == 0 || own == 0) return true;
  const Box inner{b.x + inset, b.y + inset, b.width - 2 * inset, b.height - 2 * inset};
  const Radii outside = corners(b, c.radii), inside = corners(inner, outside, -inset);
  const bool fill = inner.width > 0 && inner.height > 0 && (linear || c.fill.a > 0);
  const bool edge = inset > 0 && c.edge.a > 0;
  const auto paint = [&] {
    if (fill) {
      if (linear) {
        const double a = c.gradient_angle * pi / 180.;
        const double u = std::sin(a), v = -std::cos(a);
        const double radius = .5 * (std::abs(u) * b.width + std::abs(v) * b.height);
        const double x = b.x + .5 * b.width, y = b.y + .5 * b.height;
        auto* p = cairo_pattern_create_linear(x - radius * u, y - radius * v, x + radius * u, y + radius * v);
        for (unsigned i = 0; i < c.stop_count; ++i) stop(p, c.stop_position[i], c.stop_color[i], parent, own);
        cairo_pattern_set_extend(p, CAIRO_EXTEND_PAD);
        cairo_set_source(cr, p);
        cairo_pattern_destroy(p);
      } else {
        source(cr, c.fill, parent, own);
      }
      rounded(cr, inner, inside);
      cairo_fill(cr);
    }
    if (edge) {
      source(cr, c.edge, parent, own);
      rounded(cr, b, outside);
      rounded(cr, inner, inside);
      cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
      cairo_fill(cr);
    }
  };
  if (!edge || !fill) {
    paint();
    return true;
  }
  // Add complementary edge and fill coverage in an isolated tile. Painting
  // them over each other would leave a translucent line at the inner edge.
  cairo_matrix_t m;
  cairo_get_matrix(cr, &m);
  Bounds area;
  if (!bounds(cr, m, b, 0, area)) return false;
  for (int y = area.top; y < area.bottom; y += 128) {
    for (int x = area.left; x < area.right; x += 256) {
      cairo_save(cr);
      cairo_rectangle(cr, x, y, std::min(256, area.right - x), std::min(128, area.bottom - y));
      cairo_clip(cr);
      cairo_set_matrix(cr, &m);
      cairo_push_group_with_content(cr, CAIRO_CONTENT_COLOR_ALPHA);
      // The group target is already bounded by the tile. Apply the inherited
      // antialiased clip only once, when compositing that group back.
      cairo_reset_clip(cr);
      cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
      paint();
      cairo_pop_group_to_source(cr);
      cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
      cairo_paint(cr);
      cairo_restore(cr);
    }
  }
  return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}

inline bool arc(cairo_t* cr, const Cmd& c, double parent, double own) {
  if ((c.flags & ~AILUNIA_ZUI_FLAG_ROUND_CAP) || !finiteColor(c.edge) || !std::isfinite(c.edge_width) ||
      !std::isfinite(c.arc_angles[0]) || !std::isfinite(c.arc_angles[1])) return false;
  const double diameter = std::min(c.rect.width, c.rect.height);
  const double width = std::min<double>(c.edge_width, diameter * .5);
  const double start = c.arc_angles[0], sweep = c.arc_angles[1];
  if (width <= 0 || sweep <= 0) return true;
  cairo_arc(cr, c.rect.x + .5 * c.rect.width, c.rect.y + .5 * c.rect.height,
            .5 * (diameter - width), start, start + std::min(sweep, 2 * pi));
  if (sweep >= 2 * pi) cairo_close_path(cr);
  source(cr, c.edge, parent, own);
  cairo_set_line_width(cr, width);
  cairo_set_line_cap(cr, c.flags & AILUNIA_ZUI_FLAG_ROUND_CAP ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
  cairo_stroke(cr);
  return true;
}

inline bool path(cairo_t* cr, const Cmd& c, const ailunia_zui_quad* q, std::size_t total, double parent) {
  const std::size_t off = c.quad_offset, n = c.quad_count;
  if ((c.flags & ~AILUNIA_ZUI_FLAG_ROUND_CAP) || !q || !n || n > AILUNIA_ZUI_PATH_SEGMENTS ||
      off > total || n > total - off || !finiteColor(c.fill) || !finiteColor(c.edge) ||
      !std::isfinite(c.edge_width)) return false;
  q += off;
  double lo = q[0].dest.y, hi = lo;
  for (std::size_t i = 0; i < n; ++i) {
    const auto a = q[i].dest, b = q[i].source;
    if (!finiteBox(a) || !finiteBox(b)) return false;
    lo = std::min({lo, double(a.height), double(b.y), double(b.height)});
    hi = std::max({hi, double(a.height), double(b.y), double(b.height)});
  }
  const auto trace = [&] {
    cairo_move_to(cr, q[0].dest.x, q[0].dest.y);
    for (std::size_t i = 0; i < n; ++i) {
      const auto a = q[i].dest, b = q[i].source;
      cairo_curve_to(cr, a.width, a.height, b.x, b.y, b.width, b.height);
    }
  };
  // drawCurve already scales both colors and leaves command.opacity at zero.
  if (c.fill.a > 0) {
    lo = std::min(lo, double(c.rect.y));
    hi = std::max(hi, double(c.rect.y));
    cairo_matrix_t m;
    cairo_get_matrix(cr, &m);
    const double sy = std::hypot(m.xy, m.yy);
    if (!(sy > 0)) return false;
    lo = std::floor(std::round(lo * sy * 64.) / 64.) / sy;
    hi = std::ceil(std::round(hi * sy * 64.) / 64.) / sy;
    if (hi > lo) {
      trace();
      cairo_line_to(cr, q[n - 1].source.width, c.rect.y);
      cairo_line_to(cr, q[0].dest.x, c.rect.y);
      cairo_close_path(cr);
      auto* p = cairo_pattern_create_linear(0, lo, 0, hi);
      stop(p, 0, c.fill, parent, 1);
      stop(p, 1, c.fill, parent, 0);
      cairo_pattern_set_extend(p, CAIRO_EXTEND_PAD);
      cairo_set_source(cr, p);
      cairo_pattern_destroy(p);
      cairo_fill(cr);
    }
  }
  if (c.edge_width > 0 && c.edge.a > 0) {
    trace();
    source(cr, c.edge, parent, 1);
    cairo_set_line_width(cr, c.edge_width);
    cairo_set_line_cap(cr, c.flags & AILUNIA_ZUI_FLAG_ROUND_CAP ? CAIRO_LINE_CAP_ROUND : CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);
  }
  return true;
}
} // namespace shape_detail

inline bool shape(cairo_t* cr, const ailunia_zui_command& c, const ailunia_zui_quad* quads,
                  std::size_t total, double opacity) {
  if (!cr || cairo_status(cr) != CAIRO_STATUS_SUCCESS || !shape_detail::finiteBox(c.rect) ||
      !std::isfinite(opacity) || !std::isfinite(c.opacity)) return false;
  const double parent = std::clamp(opacity, 0., 1.), own = std::clamp<double>(c.opacity, 0., 1.);
  cairo_save(cr);
  cairo_new_path(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
  cairo_set_dash(cr, nullptr, 0, 0);
  bool ok = false;
  switch (c.kind) {
    case AILUNIA_ZUI_COMMAND_BOX: ok = shape_detail::box(cr, c, parent, own); break;
    case AILUNIA_ZUI_COMMAND_SHADOW: ok = shape_detail::shadow(cr, c, parent, own); break;
    case AILUNIA_ZUI_COMMAND_ARC: ok = shape_detail::arc(cr, c, parent, own); break;
    case AILUNIA_ZUI_COMMAND_PATH: ok = shape_detail::path(cr, c, quads, total, parent); break;
    default: break;
  }
  cairo_new_path(cr);
  cairo_restore(cr);
  return ok && cairo_status(cr) == CAIRO_STATUS_SUCCESS;
}
} // namespace soft5
