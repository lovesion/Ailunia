// Diagnostic only. Link like atlas/path6-probe.cpp, replacing libailunia_zui.a
// with the CPU object and appending -lwayland-client -lcairo. Run in an empty
// directory on a dedicated single headless output with grim and viewporter.
// --failed-submit also checks whether a rejected replacement loses good pixels.
// --stress adds a second resize before a single wl_buffer.release is dispatched.
#include "ailunia_zui.h"
#include "render/render_target.h"
#include "shell/wayland/layer_surface.h"
#include "tests/test_check.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cairo/cairo.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <wayland-client.h>

namespace {
  using namespace std::chrono_literals;
  using Clock = std::chrono::steady_clock;
  using Command = ailunia_zui_command;
  using Color = ailunia_zui_color;
  using Size = ailunia_zui_size;
  constexpr Color red{1, 0, 0, 1}, magenta{1, 0, 1, 1}, yellow{1, 1, 0, 1}, black{0, 0, 0, 1};
  constexpr std::uint64_t twoPictures = 2 * 2 * 2 * 4;

  void dispatch(wl_display* display) { TEST_CHECK(wl_display_roundtrip(display) >= 0); }

  // Flush real Wayland requests and read replies, but deliberately leave the
  // renderer's wl_buffer.release events queued until after the first screenshot.
  void holdReleases(wl_display* display) {
    auto* queue = wl_display_create_queue(display);
    TEST_CHECK(queue && wl_display_roundtrip_queue(display, queue) >= 0);
    wl_event_queue_destroy(queue);
  }

  using Inodes = std::set<unsigned long long>;
  Inodes shmInodes() {
    std::ifstream maps("/proc/self/maps");
    TEST_CHECK(maps.is_open());
    Inodes ids;
    for (std::string line; std::getline(maps, line);) {
      if (!(line.contains("memfd:ailunia-qa-shm") || line.contains("memfd:ailunia-cpu-shm"))) {
        continue;
      }
      unsigned long long inode = 0;
      TEST_CHECK(std::sscanf(line.c_str(), "%*s %*s %*s %*s %llu", &inode) == 1);
      TEST_CHECK(inode && ids.insert(inode).second);
    }
    return ids;
  }
  std::size_t mappings() { return shmInodes().size(); }

  struct Shot {
    std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)> image{nullptr, cairo_surface_destroy};
    int width = 0;

    explicit Shot(const char* name) {
      // Use logical coordinates even on a fractional output. No event dispatch
      // on our connection occurs inside grim, which opens its own connection.
      std::this_thread::sleep_for(180ms);
      const std::string path = std::string(name) + ".png";
      TEST_CHECK(std::system(("grim -s 1 " + path).c_str()) == 0);
      image.reset(cairo_image_surface_create_from_png(path.c_str()));
      TEST_CHECK(cairo_surface_status(image.get()) == CAIRO_STATUS_SUCCESS);
      const auto format = cairo_image_surface_get_format(image.get());
      TEST_CHECK(format == CAIRO_FORMAT_RGB24 || format == CAIRO_FORMAT_ARGB32);
      width = cairo_image_surface_get_width(image.get());
      TEST_CHECK(width > 500 && cairo_image_surface_get_height(image.get()) > 160);
      cairo_surface_flush(image.get());
      std::fprintf(stderr, "SHOT %s logical_width=%d\n", name, width);
    }

    std::uint32_t pixel(int x, int y) const {
      if (x < 0) {
        x += width;
      }
      std::uint32_t p = 0;
      const auto* row = cairo_image_surface_get_data(image.get()) + y * cairo_image_surface_get_stride(image.get());
      std::memcpy(&p, row + 4 * x, sizeof(p));
      return p & 0xffffffU;
    }

    void check(int x, int y, std::uint32_t rgb) const {
      for (int j = y - 2; j <= y + 2; ++j) {
        for (int i = x - 2; i <= x + 2; ++i) {
          const auto p = pixel(i, j);
          if (p != rgb) {
            std::fprintf(stderr, "pixel (%d,%d) got #%06x expected #%06x\n", i, j, p, rgb);
          }
          TEST_CHECK(p == rgb);
        }
      }
    }

    void left() const {
      check(24, 35, 0x00ff00);
      check(130, 35, 0x0000ff);
    }
  };

  Command picture(const char* key, ailunia_zui_rect rect, bool repeat = false) {
    Command cmd{};
    cmd.kind = AILUNIA_ZUI_COMMAND_PICTURE;
    cmd.opacity = 1;
    cmd.rect = rect;
    cmd.fit = repeat ? AILUNIA_ZUI_FIT_REPEAT : AILUNIA_ZUI_FIT_FILL;
    cmd.clip = {0, 0, 8, 8};
    TEST_CHECK(std::strlen(key) < sizeof(cmd.key));
    std::strcpy(cmd.key, key);
    return cmd;
  }

  struct Seat {
    wl_display* display;
    LayerSurface surface;
    Size size{};
    ailunia_zui* handle = nullptr;
    bool done = false;

    explicit Seat(WaylandConnection& connection, bool left)
        : display(connection.display()),
          surface(
              connection,
              {
                  .nameSpace = left ? "life-left" : "life-right",
                  .anchor = LayerShellAnchor::Top | (left ? LayerShellAnchor::Left : LayerShellAnchor::Right),
                  .width = 179,
                  .height = 97,
                  .defaultWidth = 179,
                  .defaultHeight = 97,
              }
          ) {
      TEST_CHECK(surface.initialize());
      for (int i = 0; i < 4; ++i) {
        dispatch(display);
      }
      TEST_CHECK(surface.width() == 179 && surface.height() == 97);
      size = extent();
      const ailunia_zui_surface wl{display, surface.wlSurface()};
      std::int32_t status = -1;
      handle = ailunia_zui_create(&wl, size, &status);
      TEST_CHECK(handle && status == AILUNIA_ZUI_OK);
    }
    Seat(const Seat&) = delete;
    Seat& operator=(const Seat&) = delete;
    ~Seat() { ailunia_zui_destroy(handle); }

    Size extent() const {
      return {
          surface.bufferWidthFor(surface.width()), surface.bufferHeightFor(surface.height()),
          surface.effectiveBufferScale()
      };
    }
    void resize() {
      size = extent();
      TEST_CHECK(ailunia_zui_resize(handle, size) == AILUNIA_ZUI_OK);
    }
    std::uint64_t bytes() const { return std::uint64_t(size.width) * size.height * 4; }
    std::uint64_t generation() const { return ailunia_zui_atlas_generation(handle); }
    ailunia_zui_memory sample(const char* phase) const {
      ailunia_zui_memory m{};
      ailunia_zui_memory_info(handle, &m);
      std::fprintf(
          stderr, "LIFE %s gen=%lu size=%ux%u scale=%.3f images=%u bytes=%lu pictures=%lu maps=%zu\n", phase,
          generation(), size.width, size.height, size.scale, m.images, m.swapchain, m.pictures, mappings()
      );
      return m;
    }

    void arm() {
      done = false;
      auto* cb = wl_surface_frame(surface.wlSurface());
      static const wl_callback_listener listener{[](void* data, wl_callback* callback, std::uint32_t) {
        *static_cast<bool*>(data) = true;
        wl_callback_destroy(callback);
      }};
      TEST_CHECK(cb && wl_callback_add_listener(cb, &listener, &done) == 0);
    }
    void wait() {
      const auto deadline = Clock::now() + 4s;
      while (!done && Clock::now() < deadline) {
        dispatch(display);
        if (!done) {
          std::this_thread::sleep_for(2ms);
        }
      }
      TEST_CHECK(done && surface.isRunning());
      // A release handled during the roundtrip may itself have attached a frame.
      dispatch(display);
      std::fprintf(stderr, "LIFE callback=1\n");
    }

    enum class Result { Drawn, Queued, Rejected };
    void paint(Color bg, Result expected, std::span<const Command> commands = {}) {
      auto& target = surface.renderTarget();
      target.beforePresent(size.width, size.height);
      ailunia_zui_frame frame{};
      const int rc =
          ailunia_zui_submit(handle, ailunia_zui_now_ns(), commands.data(), commands.size(), nullptr, 0, bg, &frame);
      TEST_CHECK(!frame.more);
      if (expected == Result::Rejected) {
        TEST_CHECK(rc != AILUNIA_ZUI_OK && !frame.drawn && !frame.instances && !frame.draws);
      } else {
        TEST_CHECK(rc == AILUNIA_ZUI_OK && frame.drawn == (expected == Result::Drawn));
        const auto leaves = std::ranges::count_if(commands, [](const Command& cmd) {
          return cmd.kind != AILUNIA_ZUI_COMMAND_PUSH && cmd.kind != AILUNIA_ZUI_COMMAND_POP;
        });
        TEST_CHECK(frame.instances == leaves && frame.draws == leaves);
      }
      if (!frame.drawn) {
        // Mirror ZuiRenderBackend::endFrame, including rollback of the crop.
        target.presentFailed();
        wl_surface_commit(surface.wlSurface());
      }
    }

    unsigned long long fillQueue() {
      const auto before = shmInodes();
      paint(black, Result::Drawn);
      const auto first = shmInodes();
      TEST_CHECK(first.size() == before.size() + 1);
      unsigned long long oldest = 0;
      for (auto inode : first) {
        if (!before.contains(inode)) {
          oldest = inode;
        }
      }
      TEST_CHECK(oldest);
      for (const Color color : {yellow, black, red}) {
        paint(color, Result::Drawn);
      }
      const auto busy = sample("four-busy");
      TEST_CHECK(busy.images == 4 && busy.swapchain == bytes() * 4);
      paint(magenta, Result::Queued);
      const auto queued = sample("queued");
      TEST_CHECK(queued.images == 5 && queued.swapchain == bytes() * 5);
      return oldest;
    }
  };
  using enum Seat::Result;

  void replaceFrame(WaylandConnection& connection, Seat& left, bool reject) {
    Seat right(connection, false);
    TEST_CHECK(right.generation() == left.generation());
    constexpr std::uint8_t green[]{0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255};
    constexpr std::uint8_t blue[]{0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255};
    TEST_CHECK(ailunia_zui_picture_exact(right.handle, "exact", 2, 2, green) == AILUNIA_ZUI_OK);
    TEST_CHECK(ailunia_zui_picture_repeat(right.handle, "tile", 2, 2, blue) == AILUNIA_ZUI_OK);
    for (auto* key : {"exact", "tile", "exact"}) {
      TEST_CHECK(ailunia_zui_picture_present(left.handle, key) == 1);
    }

    right.fillQueue();
    // The first submission retired the uploader's unused reservations. Only
    // left's prepared scene protects the two atlas entries at this point.
    ailunia_zui_picture_trim(right.handle, 0);
    TEST_CHECK(left.sample("reserved").pictures == twoPictures);
    right.arm();
    {
      const std::uint8_t cyan[]{0, 255, 255, 255};
      TEST_CHECK(ailunia_zui_picture(right.handle, "last", 1, 1, cyan) == AILUNIA_ZUI_OK);
      const std::array commands{picture("last", {0, 0, 179, 97})};
      right.paint(black, Queued, commands);
    }
    TEST_CHECK(ailunia_zui_picture_present(left.handle, "last") == 1);
    ailunia_zui_picture_drop(right.handle, "last");
    TEST_CHECK(ailunia_zui_picture_present(left.handle, "last") == 0);
    if (reject) {
      // This fails after painting the background, not at argument validation.
      std::array<Command, 1> bad{};
      bad[0].kind = AILUNIA_ZUI_COMMAND_POP;
      std::fprintf(stderr, "LIFE expecting one rejected POP\n");
      right.paint(yellow, Rejected, bad);
    }
    holdReleases(right.display);
    const auto pending = right.sample("superseded");
    TEST_CHECK(!right.done && pending.images >= 5 && pending.images <= 6 && pending.pictures == twoPictures);
    TEST_CHECK(mappings() == pending.images);
    Shot("busy").check(-40, 35, 0xff0000);
    right.wait();
    Shot("delivered").check(-40, 35, 0x00ffff);
    dispatch(right.display);
    TEST_CHECK(right.sample("released").images <= 4);
  }

  void animatedBackground(WaylandConnection& connection) {
    Seat seat(connection, false);
    std::array<Command, 3> layer{};
    layer[0].kind = AILUNIA_ZUI_COMMAND_PUSH;
    layer[0].transform[0] = layer[0].transform[3] = layer[0].opacity = 1;
    layer[0].reserved = 20000;
    layer[1] = picture("source", {0, 0, 180, 98});
    layer[2].kind = AILUNIA_ZUI_COMMAND_POP;
    auto show = [&](const char* name, std::uint32_t expected) {
      seat.arm();
      seat.paint(black, Drawn, layer);
      seat.wait();
      Shot(name).check(-40, 35, expected);
      TEST_CHECK(seat.sample(name).layers == std::uint64_t(seat.size.width / 4) * seat.size.height * 4);
    };
    std::uint8_t rgba[]{255, 0, 0, 255};
    TEST_CHECK(ailunia_zui_picture(seat.handle, "source", 1, 1, rgba) == AILUNIA_ZUI_OK);
    show("blur-first", 0xff0000);
    show("blur-hit", 0xff0000);
    rgba[0] = 0;
    rgba[1] = 255;
    TEST_CHECK(ailunia_zui_picture(seat.handle, "source", 1, 1, rgba) == AILUNIA_ZUI_OK);
    show("blur-replaced", 0x00ff00);
    layer[0].opacity = 0;
    show("blur-opacity", 0);
    seat.arm();
    seat.paint(yellow, Drawn);
    seat.wait();
    TEST_CHECK(seat.sample("blur-gone").layers == 0);
  }

  void resizeAndClose(WaylandConnection& connection, Seat& left, bool stress) {
    Seat right(connection, false);
    TEST_CHECK(right.generation() == left.generation());
    const auto oldest = right.fillQueue();
    const auto old = right.bytes();
    // Inject a preference change through Surface while the old buffers are
    // busy. The later layer-shell requestSize/configure exchange is real.
    right.surface.onPreferredFractionalScale(right.size.scale == 1 ? 150 : 120);
    right.resize();
    TEST_CHECK(right.bytes() != old);
    right.arm();
    right.paint(yellow, Drawn);
    const auto emergency = right.sample("resize-busy");
    TEST_CHECK(emergency.images == 5 && emergency.swapchain == old * 4 + right.bytes());
    if (stress) {
      holdReleases(right.display);
      TEST_CHECK(!right.done);
      Shot("first-scale").check(-40, 35, 0xffff00);
      const auto before = shmInodes();
      TEST_CHECK(before.contains(oldest));
      const auto first = right.bytes();
      right.surface.onPreferredFractionalScale(180);
      right.resize();
      TEST_CHECK(right.size.width == 269 && right.size.height == 146);
      TEST_CHECK(right.bytes() != old && right.bytes() != first);
      right.paint({0, 1, 1, 1}, Drawn);
      const auto second = right.sample("second-resize-busy");
      TEST_CHECK(second.images == 5 && second.swapchain == old * 3 + first + right.bytes());
      const auto after = shmInodes();
      TEST_CHECK(after.size() == before.size() && !after.contains(oldest));
      for (auto inode : before) {
        if (inode != oldest) {
          TEST_CHECK(after.contains(inode));
        }
      }
    }
    right.wait();
    Shot("scaled").check(-40, 35, stress ? 0x00ffff : 0xffff00);
    dispatch(right.display);
    const auto resized = right.sample("resize-released");
    TEST_CHECK(resized.images <= 1 && resized.swapchain == resized.images * right.bytes());

    // A series of sync replies can precede the compositor's next layout pass.
    // Wait for both a real layer-shell configure and the requested dimensions.
    bool configured = false;
    right.surface.setConfigureCallback([&](std::uint32_t w, std::uint32_t h) {
      std::fprintf(stderr, "LIFE configure=%ux%u\n", w, h);
      configured = w == 241 && h == 131;
    });
    const auto start = Clock::now();
    right.surface.requestSize(241, 131);
    dispatch(right.display);
    while (!configured && Clock::now() < start + 4s && right.surface.isRunning()) {
      std::this_thread::sleep_for(4ms);
      dispatch(right.display);
    }
    right.surface.setConfigureCallback({});
    std::fprintf(
        stderr, "LIFE requested=241x131 observed=%ux%u elapsed_ms=%lld\n", right.surface.width(),
        right.surface.height(),
        static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count())
    );
    TEST_CHECK(configured);
    TEST_CHECK(right.surface.width() == 241 && right.surface.height() == 131);
    right.resize();
    // Reuse left's active atlas entries without uploading. Destroy this surface
    // while a replacement and the compositor's release events are still pending.
    const std::array scene{picture("exact", {0, 0, 120, 131}), picture("tile", {120, 0, 121, 131}, true)};
    for (int i = 0; i < 4; ++i) {
      right.paint(black, Drawn, scene);
    }
    right.paint(magenta, Queued, scene);
    holdReleases(right.display);
    const auto closing = right.sample("closing-queued");
    TEST_CHECK(closing.images == 5 && closing.swapchain == right.bytes() * 5);
    const Shot visible("resized");
    visible.left();
    visible.check(-220, 115, 0x00ff00);
    visible.check(-40, 115, 0x0000ff);
  }
} // namespace

int main(int argc, char** argv) {
  const std::string_view mode = argc == 2 ? argv[1] : "";
  const bool stress = mode == "--stress";
  const bool reject = mode == "--failed-submit" || stress;
  TEST_CHECK(argc <= 2 && (mode.empty() || mode == "normal" || reject));
  WaylandConnection connection;
  TEST_CHECK(connection.connect() && connection.hasFractionalScale() && connection.outputs().size() == 1);
  auto* display = connection.display();
  TEST_CHECK(mappings() == 0);
  const auto background = Shot("empty").pixel(-40, 35);
  TEST_CHECK(background != 0x00ffff && background != 0x0000ff);
  std::uint64_t generation = 0;
  {
    Seat left(connection, true);
    generation = left.generation();
    TEST_CHECK(generation != 0);
    replaceFrame(connection, left, reject);
    dispatch(display);
    TEST_CHECK(mappings() == 0 && left.sample("uploader-closed").pictures == twoPictures);
    const std::array scene{picture("exact", {0, 0, 90, 97}), picture("tile", {90, 0, 89, 97}, true)};
    left.arm();
    left.paint(black, Drawn, scene);
    left.wait();
    {
      const Shot first("reserved");
      first.left();
      TEST_CHECK(first.pixel(-40, 35) == background);
    }
    ailunia_zui_picture_trim(left.handle, 0);
    const auto active = left.sample("active");
    TEST_CHECK(active.pictures == twoPictures && mappings() == active.images);
    resizeAndClose(connection, left, stress);
    if (stress) {
      animatedBackground(connection);
    }
    dispatch(display);
    const auto remaining = left.sample("peer-closed");
    TEST_CHECK(left.generation() == generation && remaining.pictures == twoPictures && mappings() == remaining.images);
    ailunia_zui_set_idle_release(left.handle, 1);
    left.arm();
    left.paint(black, Drawn, scene);
    left.wait();
    std::this_thread::sleep_for(2100ms);
    dispatch(display);
    ailunia_zui_trim_idle();
    const auto idle = left.sample("idle");
    TEST_CHECK(idle.pictures == 0 && idle.images <= 1 && mappings() == idle.images);
    const Shot last("idle");
    last.left();
    TEST_CHECK(last.pixel(-40, 35) == background);
  }
  dispatch(display);
  TEST_CHECK(mappings() == 0);
  {
    Seat next(connection, true);
    TEST_CHECK(next.generation() != 0 && next.generation() != generation && next.sample("new-atlas").pictures == 0);
  }
  dispatch(display);
  TEST_CHECK(mappings() == 0);
  std::fprintf(stderr, "LIFECYCLE COMPLETE failed-submit=%d second-resize=%d\n", int(reject), int(stress));
}
