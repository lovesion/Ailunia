// Copyright (c) 2026 Ailunia contributors
// SPDX-License-Identifier: MIT
//
// M0 acceptance helper: links the real libailunia_zui.a, opens one Wayland
// xdg-toplevel and draws a rounded rectangle through the C ABI. Run it in a
// real session or in the headless umbriel harness from docs/08-workflow.md.

#define _POSIX_C_SOURCE 200809L

#include "ailunia_zui.h"

#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>

struct app {
  struct wl_display* display;
  struct wl_registry* registry;
  struct wl_compositor* compositor;
  struct xdg_wm_base* wm_base;
  struct wl_surface* surface;
  struct xdg_surface* xdg_surface;
  struct xdg_toplevel* toplevel;

  ailunia_zui* zui;
  uint32_t width;
  uint32_t height;
  int configured;
  int running;
  int need_frame;
  int drawn;
  int last_status;
  int missing_repeat;
  int failed;
};

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int signal_number) {
  (void)signal_number;
  g_stop = 1;
}

static void draw_frame(struct app* app) {
  if (app->zui == NULL) {
    return;
  }

  const float width = (float)app->width;
  const float height = (float)app->height;
  const float margin = 20.0F;

  ailunia_zui_command commands[4];
  memset(commands, 0, sizeof(commands));

  commands[0].kind = AILUNIA_ZUI_COMMAND_BOX;
  commands[0].tag = 1;
  commands[0].rect = (ailunia_zui_rect){margin, margin, width - margin * 2.0F, height - margin * 2.0F};
  commands[0].radii = (ailunia_zui_radii){18.0F, 18.0F, 18.0F, 18.0F};
  commands[0].fill = (ailunia_zui_color){0.08F, 0.10F, 0.15F, 1.0F};
  commands[0].edge = (ailunia_zui_color){0.25F, 0.32F, 0.45F, 1.0F};
  commands[0].edge_width = 1.0F;
  commands[0].opacity = 1.0F;
  commands[0].flags = AILUNIA_ZUI_FLAG_HAS_EDGE;

  commands[1].kind = AILUNIA_ZUI_COMMAND_BOX;
  commands[1].tag = 2;
  commands[1].rect = (ailunia_zui_rect){48.0F, 52.0F, 150.0F, 18.0F};
  commands[1].radii = (ailunia_zui_radii){9.0F, 9.0F, 9.0F, 9.0F};
  commands[1].fill = (ailunia_zui_color){0.36F, 0.66F, 1.0F, 1.0F};
  commands[1].opacity = 1.0F;

  commands[2].kind = AILUNIA_ZUI_COMMAND_BOX;
  commands[2].tag = 3;
  commands[2].rect = (ailunia_zui_rect){48.0F, 92.0F, width - 96.0F, 120.0F};
  commands[2].radii = (ailunia_zui_radii){12.0F, 12.0F, 12.0F, 12.0F};
  commands[2].fill = (ailunia_zui_color){0.14F, 0.19F, 0.28F, 1.0F};
  commands[2].opacity = 1.0F;

  if (app->missing_repeat) {
    commands[3].kind = AILUNIA_ZUI_COMMAND_PICTURE;
    commands[3].tag = 4;
    commands[3].fit = AILUNIA_ZUI_FIT_REPEAT;
    commands[3].rect = (ailunia_zui_rect){0, 0, width, height};
    commands[3].clip = (ailunia_zui_rect){0, 0, 16, 16};
    commands[3].opacity = 1;
    strcpy(commands[3].key, "not-uploaded");
  }
  ailunia_zui_frame frame;
  memset(&frame, 0, sizeof(frame));
  const ailunia_zui_color background = {0.02F, 0.03F, 0.06F, 1.0F};
  const int status = ailunia_zui_submit(app->zui, 0, commands, app->missing_repeat ? 4 : 3, NULL, 0, background, &frame);
  app->last_status = status;
  if (status != (app->missing_repeat ? AILUNIA_ZUI_SUBMIT_PARTIAL : AILUNIA_ZUI_OK)) {
    fprintf(stderr, "ailunia-zui-smoke: unexpected status %d drawn=%u\n", status, (unsigned)frame.drawn);
    app->failed = 1;
    app->running = 0;
    return;
  }
  if (app->missing_repeat) printf("ailunia-zui-smoke: partial status=%d\n", status);
  app->drawn |= frame.drawn != 0;
  app->need_frame = frame.more != 0;
  printf(
      "ailunia-zui-smoke: frame drawn=%u more=%u instances=%u draws=%u\n", (unsigned)frame.drawn,
      (unsigned)frame.more, frame.instances, frame.draws
  );
  fflush(stdout);
}

static void xdg_wm_base_ping(void* data, struct xdg_wm_base* wm_base, uint32_t serial) {
  (void)data;
  xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = xdg_wm_base_ping,
};

static void xdg_surface_configure(void* data, struct xdg_surface* surface, uint32_t serial) {
  struct app* app = data;
  if (app->width == 0) {
    app->width = 480;
  }
  if (app->height == 0) {
    app->height = 320;
  }
  xdg_surface_ack_configure(surface, serial);
  if (!app->configured) {
    app->configured = 1;
    return;
  }
  if (app->zui != NULL) {
    ailunia_zui_resize(app->zui, (ailunia_zui_size){app->width, app->height, 1.0F});
  }
  app->need_frame = 1;
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static void xdg_toplevel_configure(
    void* data, struct xdg_toplevel* toplevel, int32_t width, int32_t height, struct wl_array* states
) {
  (void)toplevel;
  (void)states;
  struct app* app = data;
  if (width > 0 && height > 0) {
    app->width = (uint32_t)width;
    app->height = (uint32_t)height;
  }
}

static void xdg_toplevel_close(void* data, struct xdg_toplevel* toplevel) {
  (void)toplevel;
  struct app* app = data;
  app->running = 0;
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = xdg_toplevel_configure,
    .close = xdg_toplevel_close,
};

static void registry_global(
    void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version
) {
  struct app* app = data;
  if (strcmp(interface, wl_compositor_interface.name) == 0) {
    const uint32_t bind_version = version < 4 ? version : 4;
    app->compositor =
        wl_registry_bind(registry, name, &wl_compositor_interface, bind_version);
  } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
    app->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    xdg_wm_base_add_listener(app->wm_base, &wm_base_listener, app);
  }
}

static void registry_global_remove(void* data, struct wl_registry* registry, uint32_t name) {
  (void)data;
  (void)registry;
  (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

static int parse_int(const char* text, int fallback) {
  char* end = NULL;
  errno = 0;
  const long value = strtol(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || value <= 0) {
    return fallback;
  }
  return (int)value;
}

int main(int argc, char** argv) {
  struct app app;
  memset(&app, 0, sizeof(app));
  app.width = 480;
  app.height = 320;
  app.running = 1;

  int seconds = 0;
  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
      seconds = parse_int(argv[++i], 0);
    } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
      app.width = (uint32_t)parse_int(argv[++i], (int)app.width);
    } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
      app.height = (uint32_t)parse_int(argv[++i], (int)app.height);
    } else if (strcmp(argv[i], "--missing-repeat") == 0) {
      app.missing_repeat = 1;
    } else if (strcmp(argv[i], "--help") == 0) {
      printf("usage: %s [--seconds N] [--width N] [--height N] [--missing-repeat]\n", argv[0]);
      return 0;
    } else {
      fprintf(stderr, "unknown argument: %s\n", argv[i]);
      return 2;
    }
  }

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);

  printf(
      "ailunia-zui-smoke: shim=%s zui=%s abi=%u\n", ailunia_zui_version(), ailunia_zui_zui_version(),
      ailunia_zui_abi_version()
  );
  fflush(stdout);

  app.display = wl_display_connect(NULL);
  if (app.display == NULL) {
    fprintf(stderr, "ailunia-zui-smoke: cannot connect to Wayland (WAYLAND_DISPLAY)\n");
    return 1;
  }

  app.registry = wl_display_get_registry(app.display);
  wl_registry_add_listener(app.registry, &registry_listener, &app);
  wl_display_roundtrip(app.display);
  wl_display_roundtrip(app.display);

  if (app.compositor == NULL || app.wm_base == NULL) {
    fprintf(stderr, "ailunia-zui-smoke: missing wl_compositor or xdg_wm_base\n");
    return 1;
  }

  app.surface = wl_compositor_create_surface(app.compositor);
  app.xdg_surface = xdg_wm_base_get_xdg_surface(app.wm_base, app.surface);
  xdg_surface_add_listener(app.xdg_surface, &xdg_surface_listener, &app);
  app.toplevel = xdg_surface_get_toplevel(app.xdg_surface);
  xdg_toplevel_add_listener(app.toplevel, &toplevel_listener, &app);
  xdg_toplevel_set_title(app.toplevel, "Ailunia zui smoke");
  xdg_toplevel_set_app_id(app.toplevel, "icu.mismiaow.ailunia.smoke");
  wl_surface_commit(app.surface);

  while (!app.configured && app.running) {
    if (wl_display_dispatch(app.display) < 0) {
      fprintf(stderr, "ailunia-zui-smoke: Wayland dispatch failed while waiting for configure\n");
      return 1;
    }
  }

  const ailunia_zui_surface surface_desc = {.display = app.display, .surface = app.surface};
  int status = AILUNIA_ZUI_OK;
  app.zui =
      ailunia_zui_create(&surface_desc, (ailunia_zui_size){app.width, app.height, 1.0F}, &status);
  if (app.zui == NULL) {
    fprintf(stderr, "ailunia-zui-smoke: zui init failed with status %d\n", status);
    return 1;
  }

  draw_frame(&app);

  const int trace = getenv("AILUNIA_SMOKE_TRACE") != NULL;
  const int64_t deadline_ns = seconds > 0 ? (int64_t)ailunia_zui_now_ns() + (int64_t)seconds * 1000000000LL : 0;
  while (app.running && !g_stop) {
    const int64_t now = (int64_t)ailunia_zui_now_ns();
    if (deadline_ns != 0 && now >= deadline_ns) {
      break;
    }
    if (trace) {
      fprintf(stderr, "loop: now=%lld deadline=%lld need=%d\n", (long long)now, (long long)deadline_ns, app.need_frame);
    }

    struct pollfd poll_fd = {.fd = wl_display_get_fd(app.display), .events = POLLIN, .revents = 0};
    const int timeout_ms = app.need_frame ? 0 : 200;
    int ready = -1;
    if (wl_display_prepare_read(app.display) == 0) {
      wl_display_flush(app.display);
      ready = poll(&poll_fd, 1, timeout_ms);
      if (ready > 0) {
        wl_display_read_events(app.display);
      } else {
        wl_display_cancel_read(app.display);
      }
    } else {
      ready = poll(&poll_fd, 1, timeout_ms);
    }
    if (ready < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "ailunia-zui-smoke: poll failed: %s\n", strerror(errno));
      break;
    }
    if (ready > 0 && (poll_fd.revents & (POLLERR | POLLHUP)) != 0) {
      fprintf(stderr, "ailunia-zui-smoke: Wayland connection closed\n");
      break;
    }
    if (wl_display_dispatch_pending(app.display) < 0) {
      fprintf(stderr, "ailunia-zui-smoke: Wayland dispatch failed\n");
      break;
    }
    if (app.need_frame) {
      draw_frame(&app);
    }
  }

  ailunia_zui_destroy(app.zui);
  xdg_toplevel_destroy(app.toplevel);
  xdg_surface_destroy(app.xdg_surface);
  wl_surface_destroy(app.surface);
  xdg_wm_base_destroy(app.wm_base);
  wl_compositor_destroy(app.compositor);
  wl_registry_destroy(app.registry);
  wl_display_disconnect(app.display);

  if (app.failed) return 1;
  if (!app.drawn) {
    fprintf(stderr, "ailunia-zui-smoke: no frame was drawn\n");
    return 1;
  }
  printf("ailunia-zui-smoke: ok\n");
  return 0;
}
