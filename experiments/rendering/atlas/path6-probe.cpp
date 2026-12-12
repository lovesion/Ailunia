// Two real Wayland surfaces, one shared zui atlas. No alternate rendering path.
#include "ailunia_zui.h"
#include "render/render_target.h"
#include "shell/wayland/layer_surface.h"
#include "tests/test_check.h"
#include "wayland/wayland_connection.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <malloc.h>
#include <string>
#include <string_view>
#include <thread>
#include <wayland-client.h>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Command = ailunia_zui_command;
constexpr float scale = 1.25F;
constexpr auto black = ailunia_zui_color{0, 0, 0, 1};
constexpr auto alternate = ailunia_zui_color{0, 0, 0.125F, 1};

void syncDisplay(wl_display* display) {
  TEST_CHECK(wl_display_roundtrip(display) >= 0);
}

Command arc(unsigned tag, ailunia_zui_rect r, float width, float from, float sweep, ailunia_zui_color color) {
  Command c{};
  c.kind = AILUNIA_ZUI_COMMAND_ARC;
  c.tag = tag;
  c.rect = r;
  c.opacity = 1;
  c.flags = AILUNIA_ZUI_FLAG_ROUND_CAP;
  c.edge = color;
  c.edge_width = width;
  c.arc_angles[0] = from;
  c.arc_angles[1] = sweep;
  return c;
}

struct Seat {
  wl_display* display;
  LayerSurface surface;
  ailunia_zui_size size;
  ailunia_zui* handle = nullptr;

  Seat(WaylandConnection& connection, bool anchor, bool large)
      : display(connection.display()),
        surface(connection, {
          .nameSpace = anchor ? "path6-left" : "path6-right",
          .anchor = LayerShellAnchor::Top | (anchor ? LayerShellAnchor::Left : LayerShellAnchor::Right),
          .width = anchor ? 160U : (large ? 560U : 384U),
          .height = anchor ? 112U : (large ? 560U : 48U),
          .defaultWidth = anchor ? 160U : (large ? 560U : 384U),
          .defaultHeight = anchor ? 112U : (large ? 560U : 48U),
        }),
        size{anchor ? 200U : (large ? 700U : 480U), anchor ? 140U : (large ? 700U : 60U), scale} {
    TEST_CHECK(surface.initialize());
    for (int i = 0; i < 4; ++i) syncDisplay(display);
    TEST_CHECK(surface.width() * 5 == size.width * 4 && surface.height() * 5 == size.height * 4);
    ailunia_zui_surface wl{.display = display, .surface = surface.wlSurface()};
    std::int32_t status = -1;
    handle = ailunia_zui_create(&wl, size, &status);
    TEST_CHECK(status == AILUNIA_ZUI_OK && handle);
    TEST_CHECK(ailunia_zui_uses_lavapipe(handle) == 1);
  }
  Seat(const Seat&) = delete;
  Seat& operator=(const Seat&) = delete;
  ~Seat() { ailunia_zui_destroy(handle); }

  // A successful API return alone does not imply a drawn or complete frame.
  void present(const Command* commands, std::size_t count, ailunia_zui_color background, int index) {
    const auto start = Clock::now();
    const auto deadline = start + 5s;
    bool done = false;
    auto* callback = wl_surface_frame(surface.wlSurface());
    static const wl_callback_listener listener{
      [](void* data, wl_callback* cb, std::uint32_t) {
        *static_cast<bool*>(data) = true;
        wl_callback_destroy(cb);
      }
    };
    TEST_CHECK(callback && wl_callback_add_listener(callback, &listener, &done) == 0);
    surface.renderTarget().beforePresent(size.width, size.height);
    bool drawn = false, more = true;
    int attempts = 0;
    while (more && Clock::now() < deadline) {
      ailunia_zui_frame f{};
      ++attempts;
      const auto rc = ailunia_zui_submit(handle, ailunia_zui_now_ns(), commands, count, nullptr, 0, background, &f);
      if (rc != AILUNIA_ZUI_OK || (f.drawn && (f.instances != count || !f.draws))) {
        std::fprintf(stderr, "incomplete frame=%d rc=%d instances=%u expected=%zu draws=%u\n",
                     index, rc, f.instances, count, f.draws);
        TEST_CHECK(false);
      }
      drawn |= f.drawn != 0;
      more = f.more != 0;
      syncDisplay(display);
      if (more) std::this_thread::sleep_for(2ms);
    }
    while (!done && Clock::now() < deadline) {
      std::this_thread::sleep_for(2ms);
      syncDisplay(display);
    }
    std::fprintf(stderr, "FRAME %d count=%zu drawn=%d more=%d callback=%d attempts=%d elapsed_us=%lld\n",
                 index, count, drawn, more, done, attempts,
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count()));
    TEST_CHECK(drawn && !more && done);
  }
  void anchor(bool changed = false) {
    // A background change requests a complete repaint even after the atlas was idle.
    const auto a = arc(1, {36, 12, 88, 88}, 10, .4F, 5.32F, {.04F, .97F, .12F, 1});
    present(&a, 1, changed ? alternate : black, changed ? -1 : 0);
  }
  void advance(int index, bool large) {
    std::array<Command, 8> arcs{};
    const unsigned count = large ? 1U : 8U;
    for (unsigned j = 0; j < count; ++j) {
      // Every large raster is over half a page on both axes. The small case
      // instead models a row of ordinary indicators, not a giant ring.
      const ailunia_zui_rect r = large ? ailunia_zui_rect{0, 0, 560, 560}
                                      : ailunia_zui_rect{10 + float(j) * 48, 10, 28, 28};
      arcs[j] = arc(j + 1, r, large ? 12.F : 4.F,
                    float(index) * .067F + float(j) * .31F,
                    5.3F + float(index % 23) * .013F, {.97F, .05F, .77F, 1});
    }
    // Alternate the clear to require all instances on every sample, guarding
    // against partial damage mistakenly looking like a missing path.
    present(arcs.data(), count, index % 2 ? black : alternate, index);
  }
};

void capture(wl_display* display, const char* name) {
  std::this_thread::sleep_for(160ms);
  syncDisplay(display);
  TEST_CHECK(std::system((std::string("grim ") + name + ".png").c_str()) == 0);
}

// Raw observations only. Do not trigger a heap purge or file-page sweep.
void sample(std::FILE* out, const char* phase, int frame, Seat* a, Seat* b = nullptr) {
  ailunia_zui_memory left{}, right{};
  if (a) ailunia_zui_memory_info(a->handle, &left);
  if (b) {
    ailunia_zui_memory_info(b->handle, &right);
    TEST_CHECK(a && ailunia_zui_atlas_generation(a->handle) == ailunia_zui_atlas_generation(b->handle));
    TEST_CHECK(left.paths == right.paths && left.chunks == right.chunks);
  }
  static constexpr std::array names{"Rss", "Pss", "Pss_Anon", "Pss_File", "Pss_Shmem", "SwapPss", "AnonHugePages"};
  std::array<unsigned long long, names.size()> values{};
  std::array<bool, names.size()> found{};
  std::ifstream stream("/proc/self/smaps_rollup");
  TEST_CHECK(stream.is_open());
  for (std::string line; std::getline(stream, line);) {
    char key[64]{};
    unsigned long long value = 0;
    if (std::sscanf(line.c_str(), "%63[^:]: %llu", key, &value) != 2) continue;
    for (std::size_t k = 0; k < names.size(); ++k) {
      if (std::strcmp(key, names[k]) == 0) { found[k] = true; values[k] = value; }
    }
  }
  // paths/chunks are shared across seats. Frame resources are per canvas.
  std::fprintf(out, "%s,%d,%u,%zu,%zu,%zu,%zu,%zu", phase, frame, left.chunks, std::size_t(left.paths),
               std::size_t(left.staging + right.staging), std::size_t(left.records + right.records),
               std::size_t(left.canvas + right.canvas), std::size_t(left.swapchain + right.swapchain));
  for (std::size_t k = 0; k < values.size(); ++k) {
    TEST_CHECK(found[k]);
    std::fprintf(out, ",%llu", values[k]);
  }
  std::fputc('\n', out);
  TEST_CHECK(std::fflush(out) == 0);
}
} // namespace

int main(int argc, char** argv) {
  TEST_CHECK(argc == 2);
  const std::string_view mode = argv[1];
  const bool large = mode == "large";
  TEST_CHECK(large || mode == "small");
  const int rounds = large ? 72 : 96;
  mallopt(M_ARENA_MAX, 1);
  mallopt(M_MMAP_THRESHOLD, 65536);
  mallopt(M_TRIM_THRESHOLD, 65536);
  auto* out = std::fopen("path6.csv", "w");
  TEST_CHECK(out);
  std::fputs("phase,frame,chunks,paths_bytes,staging_bytes,records_bytes,canvas_bytes,swapchain_bytes,"
             "rss_KiB,pss_KiB,anon_KiB,file_KiB,shmem_KiB,swap_KiB,huge_KiB\n", out);
  WaylandConnection connection;
  TEST_CHECK(connection.connect());
  auto* display = connection.display();
  sample(out, "connected", 0, nullptr);
  {
    Seat first(connection, true, large);
    first.anchor();
    const auto generation = ailunia_zui_atlas_generation(first.handle);
    TEST_CHECK(generation != 0);
    capture(display, "anchor");
    sample(out, "anchor", 0, &first);
    {
      Seat second(connection, false, large);
      for (int n = 1; n <= rounds; ++n) {
        second.advance(n, large);
        if (n == 1) capture(display, "first");
        if (n == 17) capture(display, "middle");
        if (n == rounds) capture(display, "last");
        sample(out, "active", n, &first, &second);
      }
    }
    syncDisplay(display);
    sample(out, "closed", rounds, &first);
    // Only the surviving seat remains. Use the existing two-second maintenance
    // boundary once to distinguish active occupancy from stale seat references.
    std::this_thread::sleep_for(2150ms);
    ailunia_zui_trim_idle();
    syncDisplay(display);
    sample(out, "idle", rounds, &first);
    first.anchor(true);
    first.anchor();
    capture(display, "restored");
    sample(out, "restored", rounds, &first);
    {
      Seat second(connection, false, large);
      second.advance(1, large);
      capture(display, "replay");
      sample(out, "replay", 1, &first, &second);
    }
    syncDisplay(display);
    TEST_CHECK(ailunia_zui_atlas_generation(first.handle) == generation);
    sample(out, "reclosed", 1, &first);
  }
  syncDisplay(display);
  sample(out, "released", 0, nullptr);
  TEST_CHECK(std::fclose(out) == 0);
  std::fprintf(stderr, "PATH6 COMPLETE mode=%s frames=%d\n", argv[1], rounds);
}
