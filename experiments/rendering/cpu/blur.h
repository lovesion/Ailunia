// CPU implementation of zui's PUSH.blur layer, not a backdrop filter.
// The application has already folded repeated passes into the ABI radius.
#pragma once

#include "soft5-shapes.h"

#include <algorithm>
#include <array>
#include <cairo.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace soft_probe::blur_detail {

  using Command = ailunia_zui_command;
  using Pixel = std::uint32_t;
  using Surface = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
  constexpr int band = 32;
  constexpr int unit = 4096;

  struct Tap {
    std::uint16_t index, weight;
  };

  // filter.frag uses 25 linearly interpolated samples. Merge contributions
  // to the same texel. Rounding cumulative weights preserves constant colors.
  struct Kernel {
    std::array<Tap, 50> taps;
    int count = 0;

    Kernel(double center, double step, int extent) {
      static const auto weights = [] {
        std::array<double, 25> w{};
        double total = 0;
        for (int i = -12; i <= 12; ++i) {
          total += (w[i + 12] = std::exp(-i * i / 72.0));
        }
        for (double& v : w) {
          v *= unit / total;
        }
        return w;
      }();
      double sum = 0;
      auto add = [&](int x, double v) {
        const int previous = int(sum + .5);
        sum += v;
        const auto w = std::uint16_t(int(sum + .5) - previous);
        if (!w) {
          return;
        }
        int i = count;
        while (i && taps[i - 1].index > x) {
          --i;
        }
        if (i && taps[i - 1].index == x) {
          taps[i - 1].weight += w;
          return;
        }
        for (int j = count; j > i; --j) {
          taps[j] = taps[j - 1];
        }
        taps[i] = {std::uint16_t(x), w};
        ++count;
      };
      for (int i = -12; i <= 12; ++i) {
        const double p = std::clamp(center + step * i, 0., double(extent - 1));
        const int x = int(p);
        const double f = p - x;
        add(x, weights[i + 12] * (1 - f));
        add(x + 1, weights[i + 12] * f);
      }
    }
  };

  struct Rect {
    int x, y, w, h;
  };

  inline Rect bounds(cairo_t* cr) {
    double l = 0, t = 0, r = 0, b = 0;
    cairo_save(cr);
    cairo_identity_matrix(cr);
    cairo_clip_extents(cr, &l, &t, &r, &b);
    cairo_restore(cr);
    const int x = int(std::floor(l)), y = int(std::floor(t));
    return {x, y, int(std::ceil(r)) - x, int(std::ceil(b)) - y};
  }

  struct Layer {
    std::size_t begin, end = 0;
    Rect box;
    double reach;
    int width, height, rows;
    std::vector<Pixel> soft;
    std::vector<Layer> children;

    Layer(std::size_t first, Rect area, float radius) : begin(first), box(area), reach(radius) {
      // Canvas.soften floors both dimensions, including odd and tiny layers.
      const int down = reach < 4 ? 1 : reach < 16 ? 2 : 4;
      width = std::max(1, box.w / down);
      height = std::max(1, box.h / down);
      rows = height;
    }
    Pixel* row(int y) { return soft.data() + (y % rows) * width; }
  };

  // Two independent 32-bit lanes. Vertical bilinear and horizontal Gaussian
  // weights are both Q12, so even 255 * 4096^2 plus rounding fits each lane.
  struct Pair {
    std::uint64_t rb, ga;
  };

  inline std::uint64_t expand(Pixel p) { return (p & 255u) | (std::uint64_t(p & 0xff0000u) << 16); }

  inline Pixel pack(std::uint64_t p) {
    p = (p + 0x0080000000800000ULL) >> 24;
    return Pixel((p & 255u) | ((p >> 16) & 0xff0000u));
  }

  struct Horizontal {
    std::vector<Tap> taps;
    std::vector<int> ends;
    std::vector<Pair> samples;

    explicit Horizontal(const Layer& layer) : samples(layer.box.w) {
      const int span = int(std::min(50., std::ceil(2 * layer.reach) + 2));
      taps.reserve(layer.width * span);
      ends.reserve(layer.width);
      for (int x = 0; x < layer.width; ++x) {
        const double center = (x + .5) * layer.box.w / layer.width - .5;
        Kernel k(center, layer.reach / 12, layer.box.w);
        taps.insert(taps.end(), k.taps.begin(), k.taps.begin() + k.count);
        ends.push_back(int(taps.size()));
      }
    }

    // Cairo may trim a band at a rounded or transformed clip. Pixels outside
    // that smaller group are transparent, not extensions of its first texel.
    bool filter(Layer& layer, cairo_surface_t* src, int first, int last) {
      cairo_surface_flush(src);
      if (cairo_surface_status(src) || cairo_surface_get_type(src) != CAIRO_SURFACE_TYPE_IMAGE) {
        return false;
      }
      const auto* data = cairo_image_surface_get_data(src);
      const int w = cairo_image_surface_get_width(src), h = cairo_image_surface_get_height(src);
      const int stride = cairo_image_surface_get_stride(src);
      if (w && h && (!data || cairo_image_surface_get_format(src) != CAIRO_FORMAT_ARGB32)) {
        return false;
      }
      double dx, dy;
      cairo_surface_get_device_offset(src, &dx, &dy);
      const int left = layer.box.x + int(dx), top = layer.box.y + int(dy);
      auto line = [&](int y) -> const Pixel* {
        if (y < 0 || y >= h || !w) {
          return nullptr;
        }
        return reinterpret_cast<const Pixel*>(data + std::size_t(y) * stride);
      };
      for (int y = first; y < last; ++y) {
        const double center = (y + .5) * layer.box.h / layer.height - .5;
        const int iy = int(center), f = int((center - iy) * unit + .5);
        const auto* a = line(top + iy);
        const auto* b = line(top + iy + 1);
        for (int x = 0; x < layer.box.w; ++x) {
          const int ix = x + left;
          const bool visible = ix >= 0 && ix < w;
          const Pixel u = visible && a ? a[ix] : 0, v = visible && b ? b[ix] : 0;
          samples[x] = {expand(u) * (unit - f) + expand(v) * f, expand(u >> 8) * (unit - f) + expand(v >> 8) * f};
        }
        Pixel* out = layer.row(y);
        int j = 0;
        for (int x = 0; x < layer.width; ++x) {
          Pair sum{};
          for (; j < ends[x]; ++j) {
            const auto [index, weight] = taps[j];
            sum.rb += samples[index].rb * weight;
            sum.ga += samples[index].ga * weight;
          }
          out[x] = pack(sum.rb) | (pack(sum.ga) << 8);
        }
      }
      return true;
    }
  };

  inline void verticalRow(unsigned char* dest, Layer& layer, const Kernel& k) {
    const unsigned char* source[50];
    for (int i = 0; i < k.count; ++i) {
      source[i] = reinterpret_cast<const unsigned char*>(layer.row(k.taps[i].index));
    }
    const int bytes = layer.width * 4;
    int x = 0;
#if defined(__SSE2__) || defined(_M_X64)
    // Pair rows so madd can sum two Q12 products. Keep all four pixels
    // in registers until the final rounding, as in the scalar tail.
    __m128i weights[25];
    if (k.count & 1) {
      source[k.count] = source[0];
    }
    for (int i = 0; i < k.count; i += 2) {
      const int other = i + 1 < k.count ? k.taps[i + 1].weight : 0;
      weights[i / 2] = _mm_set1_epi32(k.taps[i].weight | (other << 16));
    }
    const auto zero = _mm_setzero_si128();
    const auto rounding = _mm_set1_epi32(unit / 2);
    for (; x + 16 <= bytes; x += 16) {
      auto a = rounding, b = rounding, c = rounding, d = rounding;
      for (int i = 0; i < k.count; i += 2) {
        const auto u = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source[i] + x));
        const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source[i + 1] + x));
        const auto lo = _mm_unpacklo_epi8(u, v), hi = _mm_unpackhi_epi8(u, v);
        const auto w = weights[i / 2];
        a = _mm_add_epi32(a, _mm_madd_epi16(_mm_unpacklo_epi8(lo, zero), w));
        b = _mm_add_epi32(b, _mm_madd_epi16(_mm_unpackhi_epi8(lo, zero), w));
        c = _mm_add_epi32(c, _mm_madd_epi16(_mm_unpacklo_epi8(hi, zero), w));
        d = _mm_add_epi32(d, _mm_madd_epi16(_mm_unpackhi_epi8(hi, zero), w));
      }
      const auto lo = _mm_packs_epi32(_mm_srli_epi32(a, 12), _mm_srli_epi32(b, 12));
      const auto hi = _mm_packs_epi32(_mm_srli_epi32(c, 12), _mm_srli_epi32(d, 12));
      _mm_storeu_si128(reinterpret_cast<__m128i*>(dest + x), _mm_packus_epi16(lo, hi));
    }
#endif
    for (; x < bytes; ++x) {
      unsigned sum = unit / 2;
      for (int i = 0; i < k.count; ++i) {
        sum += unsigned(source[i][x]) * k.taps[i].weight;
      }
      dest[x] = std::uint8_t(sum / unit);
    }
  }

  inline bool composite(cairo_t* cr, cairo_surface_t* image, Rect box) {
    cairo_save(cr);
    cairo_identity_matrix(cr);
    cairo_translate(cr, box.x, box.y);
    cairo_new_path(cr);
    cairo_rectangle(cr, 0, 0, box.w, box.h);
    cairo_clip(cr);
    cairo_scale(cr, double(box.w) / cairo_image_surface_get_width(image), 1);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_paint(cr);
    cairo_restore(cr);
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
  }

  // Reuse the vertical pass of one immutable background while the foreground
  // animates. The caller verifies the picture revision. Compare the whole
  // command prefix, including every enclosing transform, opacity and clip.
  struct Cache {
    Surface image{nullptr, cairo_surface_destroy};
    std::vector<std::byte> prefix;
    std::uint64_t revision = 0, hits = 0;
    std::size_t begin = 0;
    float scale = 0;

    void reset() {
      image.reset();
      prefix.clear();
      begin = 0;
    }
    void select(const Command* commands, std::size_t first, std::size_t end, float zoom, std::uint64_t version) {
      const auto bytes = sizeof(Command) * (end + 1);
      if (begin != first || scale != zoom || version != revision || prefix.size() != bytes
          || std::memcmp(prefix.data(), commands, bytes) != 0) {
        reset();
        prefix.resize(bytes);
        std::memcpy(prefix.data(), commands, bytes);
        begin = first;
        scale = zoom;
        revision = version;
      }
    }
  };

  // Filter vertically at the reduced width, then let Cairo linearly interpolate
  // in X. This moves the final rounding before interpolation (at most one level).
  struct Vertical {
    Surface strip;
    int next, stop;

    bool record;
    Vertical(const Layer& layer, Rect clip, bool cache = false)
        : strip(
              cairo_image_surface_create(CAIRO_FORMAT_ARGB32, layer.width, cache ? layer.box.h : band),
              cairo_surface_destroy
          ),
          next(std::max(0, clip.y - layer.box.y)), stop(std::min(layer.box.h, clip.y + clip.h - layer.box.y)),
          record(cache) {
      if (record && cairo_surface_status(strip.get())) {
        strip.reset(cairo_image_surface_create(CAIRO_FORMAT_ARGB32, layer.width, band));
        record = false;
      }
    }

    bool emit(cairo_t* cr, Layer& layer, int available) {
      const double scale = double(layer.height) / layer.box.h;
      while (next < stop) {
        cairo_surface_flush(strip.get());
        auto* dest = cairo_image_surface_get_data(strip.get());
        if (!dest || cairo_surface_status(strip.get())) {
          return false;
        }
        const int first = next;
        if (record) {
          dest += std::size_t(first) * cairo_image_surface_get_stride(strip.get());
        }
        for (; next < std::min(stop, first + band); ++next) {
          Kernel k((next + .5) * scale - .5, layer.reach / 12 * scale, layer.height);
          if (k.taps[k.count - 1].index >= available) {
            break;
          }
          if (k.taps[0].index < available - layer.rows) {
            return false;
          }
          verticalRow(dest, layer, k);
          dest += cairo_image_surface_get_stride(strip.get());
        }
        if (next == first) {
          break;
        }
        cairo_surface_mark_dirty_rectangle(strip.get(), 0, record ? first : 0, layer.width, next - first);
        if (!record && !composite(cr, strip.get(), {layer.box.x, layer.box.y + first, layer.box.w, next - first})) {
          return false;
        }
      }
      return true;
    }
  };

  inline bool push(cairo_t* cr, const Command& c) {
    const float* t = c.transform;
    if ((c.flags & ~AILUNIA_ZUI_FLAG_HAS_CLIP) || !std::isfinite(c.opacity)
        || !std::all_of(t, t + 6, [](float v) { return std::isfinite(v); })
        || ((c.flags & AILUNIA_ZUI_FLAG_HAS_CLIP)
            && (!std::isfinite(c.clip_radius) || !soft5::shape_detail::finiteBox(c.clip)))) {
      return false;
    }
    cairo_save(cr);
    cairo_matrix_t m{t[0], t[1], t[2], t[3], t[4], t[5]};
    cairo_transform(cr, &m);
    if (c.flags & AILUNIA_ZUI_FLAG_HAS_CLIP) {
      const float r = c.clip_radius;
      cairo_new_path(cr);
      soft5::rounded(cr, c.clip, {r, r, r, r});
      cairo_clip(cr);
    }
    return cairo_status(cr) == CAIRO_STATUS_SUCCESS;
  }

  // Ordinary groups are drawn directly. Inside a blur the first traversal
  // collects only nested layers. Replays render the leaves in source bands
  // and reuse the already filtered children, so no band edge clips a kernel.
  template <class Draw> struct Renderer {
    cairo_t* cr;
    const Command* commands;
    float scale;
    Draw& draw;
    std::uint32_t& instances;
    Cache* cache = nullptr;
    std::size_t retained = 0;

    int build(Layer& layer, double opacity, bool nested) {
      const auto b = layer.box;
      // Validate commands and keep picture reservations even for an empty clip.
      if (!b.w || !b.h) {
        return walk(layer.begin, layer.end, opacity, &layer);
      }
      const bool reusable = !nested && cache && cache->begin == layer.begin && layer.reach >= 16
          && std::size_t(layer.width) * b.h <= (1u << 20);
      if (reusable && cache->image) {
        ++cache->hits;
        return composite(cr, cache->image.get(), b) ? AILUNIA_ZUI_OK : AILUNIA_ZUI_ERROR_UNAVAILABLE;
      }
      const int batch = std::max(1, band * layer.height / b.h);
      if (!nested) {
        // Hold the support of the oldest unfinished output row plus one input
        // band. Clamp in floating point before converting a large ABI radius.
        const double support = std::ceil(2 * layer.reach * layer.height / b.h) + 2;
        layer.rows = int(std::min(double(layer.height), support + batch));
      }
      // Bound aggregate live intermediates by the same pixel limit as soft6.
      const auto pixels = std::size_t(layer.width) * layer.rows;
      if (pixels > (1u << 26) - retained) {
        return AILUNIA_ZUI_ERROR_OUT_OF_MEMORY;
      }
      retained += pixels;
      layer.soft.resize(pixels);
      Horizontal horizontal(layer);
      Vertical vertical(layer, b, reusable);
      for (int first = 0; first < layer.height; first += batch) {
        const int last = std::min(layer.height, first + batch);
        const int top = int((first + .5) * b.h / layer.height - .5);
        const int bottom = std::min(b.h, int((last - .5) * b.h / layer.height - .5) + 2);
        cairo_save(cr);
        cairo_matrix_t matrix;
        cairo_get_matrix(cr, &matrix);
        cairo_identity_matrix(cr);
        cairo_new_path(cr);
        cairo_rectangle(cr, b.x, b.y + top, b.w, bottom - top);
        cairo_clip(cr);
        cairo_set_matrix(cr, &matrix);
        cairo_push_group_with_content(cr, CAIRO_CONTENT_COLOR_ALPHA);
        const int rc = walk(layer.begin, layer.end, opacity, &layer);
        if (rc) {
          return rc;
        }
        const bool ok = horizontal.filter(layer, cairo_get_group_target(cr), first, last);
        cairo_pattern_destroy(cairo_pop_group(cr));
        cairo_restore(cr);
        if (!ok || cairo_status(cr)) {
          return AILUNIA_ZUI_ERROR_UNAVAILABLE;
        }
        if (!nested && !vertical.emit(cr, layer, last)) {
          return AILUNIA_ZUI_ERROR_UNAVAILABLE;
        }
      }
      if (!nested && vertical.next != vertical.stop) {
        return AILUNIA_ZUI_ERROR_UNAVAILABLE;
      }
      if (vertical.record) {
        if (!composite(cr, vertical.strip.get(), b)) {
          return AILUNIA_ZUI_ERROR_UNAVAILABLE;
        }
        cache->image = std::move(vertical.strip);
      }
      if (!nested) {
        retained -= pixels;
      }
      return AILUNIA_ZUI_OK;
    }

    int walk(std::size_t begin, std::size_t end, double opacity, Layer* replay = nullptr) {
      struct Saved {
        double opacity;
        bool blur;
      };
      std::vector<Saved> stack;
      std::vector<Layer> layers;
      std::size_t childIndex = 0;
      for (std::size_t i = begin; i < end; ++i) {
        const auto& c = commands[i];
        if (c.kind == AILUNIA_ZUI_COMMAND_PUSH) {
          if (!push(cr, c)) {
            return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
          }
          if (c.reserved && replay) {
            if (childIndex >= replay->children.size()) {
              return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
            }
            auto& child = replay->children[childIndex++];
            if (child.begin != i + 1 || child.end >= end) {
              return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
            }
            const auto clip = bounds(cr);
            if (clip.w && clip.h && !child.soft.empty()) {
              Vertical vertical(child, clip);
              if (!vertical.emit(cr, child, child.height) || vertical.next < vertical.stop) {
                return AILUNIA_ZUI_ERROR_UNAVAILABLE;
              }
            }
            i = child.end;
            cairo_restore(cr);
            continue;
          }
          stack.push_back({opacity, c.reserved != 0});
          opacity *= std::clamp(c.opacity, 0.f, 1.f);
          if (c.reserved) {
            // replayLayer has already accounted for its world transform.
            const float radius = (float(c.reserved) / 1000.f) * scale;
            const auto area = bounds(cr);
            if (!std::isfinite(radius) || area.w < 0 || area.h < 0 || area.w > 16384 || area.h > 16384
                || layers.size() >= 255) {
              return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
            }
            layers.emplace_back(i + 1, area, radius);
          }
        } else if (c.kind == AILUNIA_ZUI_COMMAND_POP) {
          if (stack.empty()) {
            return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
          }
          if (stack.back().blur) {
            auto layer = std::move(layers.back());
            layers.pop_back();
            layer.end = i;
            const int rc = build(layer, opacity, !layers.empty());
            if (rc) {
              return rc;
            }
            for (const auto& child : layer.children) {
              retained -= child.soft.size();
            }
            layer.children.clear();
            if (!layers.empty()) {
              layers.back().children.push_back(std::move(layer));
            }
          }
          opacity = stack.back().opacity;
          stack.pop_back();
          cairo_restore(cr);
        } else {
          if (!replay) {
            ++instances;
          }
          if (!layers.empty()) {
            continue;
          }
          cairo_save(cr);
          cairo_new_path(cr);
          const bool ok = draw(cr, c, opacity);
          cairo_restore(cr);
          if (!ok || cairo_status(cr)) {
            std::fprintf(
                stderr, "QA_SOFT failed kind=%u flags=%u reserved=%u status=%d index=%zu\n", c.kind, c.flags,
                c.reserved, int(cairo_status(cr)), i
            );
            return AILUNIA_ZUI_ERROR_UNSUPPORTED;
          }
        }
        if (cairo_status(cr)) {
          return AILUNIA_ZUI_ERROR_UNAVAILABLE;
        }
      }
      if (!stack.empty() || (replay && childIndex != replay->children.size())) {
        return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
      }
      return AILUNIA_ZUI_OK;
    }
  };

} // namespace soft_probe::blur_detail

namespace soft_probe {

  // draw renders one leaf and may be called again with a different device clip.
  // The caller owns the context and discards the entire frame on an error.
  template <class Draw>
  int drawGroups(
      cairo_t* ctx, const ailunia_zui_command* cmds, std::size_t count, float scale, Draw&& draw,
      std::uint32_t& instances, blur_detail::Cache* cache = nullptr
  ) {
    if (!ctx || (!cmds && count) || !std::isfinite(scale) || scale <= 0) {
      return AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
    }
    blur_detail::Renderer<Draw> renderer{ctx, cmds, scale, draw, instances, cache};
    return renderer.walk(0, count, 1);
  }

} // namespace soft_probe
