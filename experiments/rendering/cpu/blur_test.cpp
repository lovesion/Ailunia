// Compare the streaming implementation to direct, double-precision sampling
// of complete layers. Include the transparent border in the error check.
#include "blur.h"
#include "soft5-images.h"

#include <cstdlib>
#include <limits>
#include <vector>

using Pix = uint32_t;
using Pixels = std::vector<Pix>;
using Cmd = ailunia_zui_command;

Pix convert(const double a[4]) {
  Pix p = 0;
  for (int c = 0; c < 4; c++) {
    p |= Pix(std::clamp(int(a[c] + .5), 0, 255)) << (8 * c);
  }
  return p;
}
Pixels sample(const Pixels& p, int w, int h, int W, int H, double rx, double ry) {
  Pixels q(W * H);
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      double sum[4]{}, wt = 0;
      for (int i = -12; i <= 12; i++) {
        double weight = std::exp(-i * i / 72.);
        double u = (x + .5) * w / W - .5 + rx * i / 12.;
        double v = (y + .5) * h / H - .5 + ry * i / 12.;
        double a = u - floor(u), b = v - floor(v);
        for (int j = 0; j <= 1; j++) {
          for (int k = 0; k <= 1; k++) {
            int ix = std::clamp(int(floor(u)) + k, 0, w - 1);
            int iy = std::clamp(int(floor(v)) + j, 0, h - 1);
            double z = (k ? a : 1 - a) * (j ? b : 1 - b) * weight;
            wt += z;
            for (int c = 0; c < 4; c++) {
              sum[c] += ((p[iy * w + ix] >> (8 * c)) & 255) * z;
            }
          }
        }
      }
      for (double& d : sum) {
        d /= wt;
      }
      q[y * W + x] = convert(sum);
    }
  }
  return q;
}
Pixels ref(const Pixels& p, int w, int h, double reach) {
  int down = reach < 4 ? 1 : reach < 16 ? 2 : 4;
  int W = std::max(1, w / down), H = std::max(1, h / down);
  return sample(sample(p, w, h, W, H, reach, 0), W, H, w, h, 0, reach * H / h);
}
Cmd push(unsigned code, float opacity = 1.f) {
  Cmd c{};
  c.kind = AILUNIA_ZUI_COMMAND_PUSH;
  c.transform[0] = c.transform[3] = 1;
  c.opacity = opacity;
  c.reserved = code;
  return c;
}
Cmd pop() {
  Cmd c{};
  c.kind = AILUNIA_ZUI_COMMAND_POP;
  return c;
}
bool test(int w, int h, float scale, uint32_t code, uint32_t inner = 0) {
  int l = 10, t = 15, W = w + 2 * l, H = h + 2 * t;
  Pixels src(w * h), dst(W * H);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      unsigned a = (y * 11 + x * 41) % 256;
      src[y * w + x] =
          (a << 24) | ((a * (y % 20) / 19) << 16) | ((a * (x % 10) / 9) << 8) | a * (x ^ y) % 127 * a / 127;
    }
  }
  auto* img = cairo_image_surface_create_for_data((unsigned char*)src.data(), CAIRO_FORMAT_ARGB32, w, h, w * 4);
  auto* target = cairo_image_surface_create_for_data((unsigned char*)dst.data(), CAIRO_FORMAT_ARGB32, W, H, W * 4);
  auto* ctx = cairo_create(target);
  cairo_scale(ctx, scale, scale);
  auto clip = push(0);
  clip.transform[4] = l / scale;
  clip.transform[5] = t / scale;
  clip.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
  clip.clip = {0, 0, w / scale, h / scale};
  std::vector<Cmd> cmds{clip, push(code)};
  if (inner) {
    cmds.push_back(push(inner));
  }
  cmds.push_back(Cmd{});
  if (inner) {
    cmds.push_back(pop());
  }
  cmds.push_back(pop());
  cmds.push_back(pop());
  int calls = 0;
  uint32_t count = 0;

  auto draw = [&](cairo_t* cr, const Cmd&, double opacity) {
    ++calls;
    cairo_identity_matrix(cr);
    cairo_set_source_surface(cr, img, l, t);
    cairo_paint_with_alpha(cr, opacity);
    return cairo_status(cr) == 0;
  };
  auto rc = soft_probe::drawGroups(ctx, cmds.data(), cmds.size(), scale, draw, count);
  cairo_surface_flush(target);
  bool reused = true;
  if (!inner && (float(code) / 1000.f) * scale >= 16) {
    const Pixels original = dst;
    soft_probe::blur_detail::Cache cache;
    for (int i = 0; i < 2; ++i) {
      cache.select(cmds.data(), 2, cmds.size() - 2, scale, 1);
      std::fill(dst.begin(), dst.end(), 0);
      cairo_surface_mark_dirty(target);
      std::uint32_t leaves = 0;
      const int previous = calls;
      reused &= soft_probe::drawGroups(ctx, cmds.data(), cmds.size(), scale, draw, leaves, &cache) == 0;
      cairo_surface_flush(target);
      reused &= original == dst && leaves == 1 && cache.hits == unsigned(i);
      if (i) {
        reused &= calls == previous;
      }
    }
    cache.select(cmds.data(), 2, cmds.size() - 2, scale, 2);
    reused &= !cache.image;
  }
  std::printf(
      "%dx%d scale=%.2f radius=%.3f inner=%u rc=%d count=%u calls=%d", w, h, scale, code * .001 * scale, inner, rc,
      count, calls
  );
  cairo_destroy(ctx);
  cairo_surface_destroy(img);
  cairo_surface_destroy(target);

  if (inner) {
    src = ref(src, w, h, (float(inner) / 1000.f) * scale);
  }
  auto want = ref(src, w, h, (float(code) / 1000.f) * scale);
  int maxd = 0, sum = 0, bad = 0, bx = 0, by = 0;
  for (int y = 0; y < H; y++) {
    for (int x = 0; x < W; x++) {
      Pix req = (x >= l && x < l + w && y >= t && y < t + h) ? want[(y - t) * w + x - l] : 0;
      Pix out = dst[y * W + x];
      for (int c = 0; c < 4; c++) {
        int d = std::abs(int((out >> (8 * c)) & 255) - int((req >> (8 * c)) & 255));
        if (d > maxd) {
          maxd = d;
          bx = x;
          by = y;
        }
        sum += d;
        bad += d > 2;
      }
    }
  }
  std::printf(" max=%d @%d,%d mean=%.4f n>2=%d\n", maxd, bx, by, sum / (4. * w * h), bad);
  return reused && maxd <= 2 && rc == 0 && count == 1;
}

bool pictureCase() {
  constexpr int w = 211, h = 179, l = 15, t = 30, W = 163, H = 139;
  constexpr float scale = 1.25f;
  const unsigned radius = 16431;
  Pixels src(w * h), got(w * h, 0xff24293c), want = got;
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      const unsigned a = unsigned(y * 255 / h);
      src[y * w + x] = (a << 24) | (a * unsigned(x) / w << 16) | ((a * unsigned(y % 31) / 31) << 8)
          | (a - 1u) * (x % 17) / 17 * (a > 0);
    }
  }
  auto* img = cairo_image_surface_create_for_data((unsigned char*)src.data(), CAIRO_FORMAT_ARGB32, w, h, w * 4);
  auto outer = push(0, .72f), inner = push(radius, .91f);
  outer.transform[3] = -1;
  outer.transform[4] = l / scale;
  outer.transform[5] = (t + H) / scale;
  inner.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
  inner.clip = {0, 0, W / scale, H / scale};
  inner.clip_radius = 11;
  Cmd p{};
  p.opacity = .83f;
  p.kind = AILUNIA_ZUI_COMMAND_PICTURE;
  p.fit = AILUNIA_ZUI_FIT_COVER;
  p.flags = AILUNIA_ZUI_FLAG_FLIP_Y | AILUNIA_ZUI_FLAG_HAS_TONE | AILUNIA_ZUI_FLAG_HAS_SCRIM;
  p.rect = inner.clip;
  p.tone[0] = .93f;
  p.tone[1] = 1.14f;
  p.scrim_position[0] = 0;
  p.scrim_position[1] = 1;
  p.gradient_angle = 30;
  p.stop_count = 2;
  p.stop_color[0] = {.1f, .5f, .3f, .9f};
  p.stop_color[1] = {.7f, .5f, .3f, .1f};
  Cmd erase = p;
  erase.kind = AILUNIA_ZUI_COMMAND_ERASE;
  erase.flags = 0;
  erase.rect = {20, 35, 50, 70};
  std::vector<Cmd> cmds{outer, inner, p, erase, pop(), pop()};
  bool ok = true;
  for (int direct = 0; direct <= 1; ++direct) {
    Pixels& dst = direct ? want : got;
    auto* target = cairo_image_surface_create_for_data((unsigned char*)dst.data(), CAIRO_FORMAT_ARGB32, w, h, w * 4);
    auto* ctx = cairo_create(target);
    cairo_scale(ctx, scale, scale);
    if (direct) {
      cairo_translate(ctx, outer.transform[4], outer.transform[5]);
      cairo_scale(ctx, 1, -1);
      soft5::rounded(ctx, inner.clip, {11, 11, 11, 11});
      cairo_clip(ctx);
      cairo_push_group_with_content(ctx, CAIRO_CONTENT_COLOR_ALPHA);
      for (const auto& cmd : {p, erase}) {
        cairo_save(ctx);
        ok &= soft5::picture(ctx, cmd, img, double(outer.opacity) * inner.opacity);
        cairo_restore(ctx);
      }
      auto* g = cairo_get_group_target(ctx);
      cairo_surface_flush(g);
      const int gw = cairo_image_surface_get_width(g), gh = cairo_image_surface_get_height(g);
      auto* raw = (Pix*)cairo_image_surface_get_data(g);
      Pixels initial(raw, raw + gw * gh);
      auto f = ref(initial, gw, gh, (float(radius) / 1000.f) * scale);
      std::copy(f.begin(), f.end(), raw);
      cairo_surface_mark_dirty(g);
      cairo_pop_group_to_source(ctx);
      cairo_paint(ctx);
    } else {
      uint32_t count = 0;
      int rc = soft_probe::drawGroups(
          ctx, cmds.data(), cmds.size(), scale,
          [&](cairo_t* cr, const Cmd& leaf, double a) { return soft5::picture(cr, leaf, img, a); }, count
      );
      ok &= !rc && count == 2;
    }
    ok &= cairo_status(ctx) == 0;
    cairo_surface_flush(target);
    cairo_destroy(ctx);
    cairo_surface_destroy(target);
  }
  int maxd = 0, changed = 0, bad = 0;
  for (int i = 0; i < w * h; i++) {
    changed += want[i] != 0xff24293c;
    for (int c = 0; c < 4; c++) {
      const auto d = abs(int((want[i] >> (8 * c)) & 255) - int((got[i] >> (8 * c)) & 255));
      maxd = std::max(maxd, d);
      bad += d > 2;
    }
  }
  std::printf("real picture clip+flip+tone+scrim+erase: ok=%d visible=%d max=%d n>2=%d\n", ok, changed, maxd, bad);
  cairo_surface_destroy(img);
  return ok && changed > 10000 && bad == 0;
}
bool invalidCase() {
  auto run = [](std::vector<Cmd> cmds, bool success) {
    Pixels dst(64 * 64, 0xff102030);
    auto* target = cairo_image_surface_create_for_data((unsigned char*)dst.data(), CAIRO_FORMAT_ARGB32, 64, 64, 256);
    auto* ctx = cairo_create(target);
    uint32_t count = 0;
    int rc = soft_probe::drawGroups(
        ctx, cmds.data(), cmds.size(), 1,
        [&](cairo_t* cr, const Cmd&, double a) {
          cairo_set_source_rgba(cr, 1, 1, 1, a);
          cairo_paint(cr);
          return true;
        },
        count
    );
    cairo_surface_flush(target);
    cairo_destroy(ctx);
    cairo_surface_destroy(target);
    return success
        ? rc == 0 && count == 1 && std::all_of(dst.begin(), dst.end(), [](auto p) { return p == 0xff102030; })
        : rc == AILUNIA_ZUI_ERROR_INVALID_ARGUMENT;
  };
  Cmd invisible = push(20000);
  invisible.flags = AILUNIA_ZUI_FLAG_HAS_CLIP;
  invisible.clip = {150, 150, 12, 12};
  Cmd broken = push(16000);
  broken.flags = AILUNIA_ZUI_FLAG_FLIP_Y;
  Cmd nan = push(16000);
  nan.transform[1] = std::numeric_limits<float>::quiet_NaN();
  bool ok = run({invisible, Cmd{}, pop()}, true) && run({broken, Cmd{}, pop()}, false)
      && run({nan, Cmd{}, pop()}, false) && run({push(1), Cmd{}}, false) && run({pop()}, false);
  std::printf("empty clip + bad flags + bad transform + unbalanced: %d\n", ok);
  return ok;
}
int main() {
  bool ok = true;
  ok &= test(97, 123, 1, 3150);
  ok &= test(137, 97, 1.25f, 3200);
  ok &= test(130, 139, 1.25f, 12800);
  ok &= test(244, 179, 1.25f, 32300, 5300);
  ok &= test(127, 175, 1.25f, 3300, 21621);
  ok &= test(1, 17, 1, 4294967295U);
  ok &= test(127, 1, 1, 50000);
  ok &= pictureCase();
  ok &= invalidCase();
  return ok ? 0 : 1;
}
