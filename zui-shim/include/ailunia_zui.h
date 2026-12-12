/*
 * Ailunia zui shim — C ABI for the zui (Zig/Vulkan) renderer.
 *
 * The shim is deliberately a thin, opaque boundary: no C++ types, no Zig
 * types, no ownership transfer of strings or slices. Callers submit one
 * flat command array per surface per frame and the shim turns it into a zui
 * scene. See docs/03-architecture.md ("边界规则").
 *
 * ARC describes a clockwise, stroked circle segment inscribed in rect.
 */

#ifndef AILUNIA_ZUI_H
#define AILUNIA_ZUI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AILUNIA_ZUI_ABI_VERSION 3u

#define AILUNIA_ZUI_OK 0
#define AILUNIA_ZUI_ERROR_UNAVAILABLE 1
#define AILUNIA_ZUI_ERROR_OUT_OF_MEMORY 2
#define AILUNIA_ZUI_ERROR_INVALID_ARGUMENT 3
#define AILUNIA_ZUI_ERROR_UNSUPPORTED 4
/* Nonfatal submit result: unsupported commands were skipped. The remaining
 * scene was processed. Use frame.drawn for presentation, frame.more for work. */
#define AILUNIA_ZUI_SUBMIT_PARTIAL 5

/* Command kinds. */
#define AILUNIA_ZUI_COMMAND_BOX 0u
#define AILUNIA_ZUI_COMMAND_PUSH 1u
#define AILUNIA_ZUI_COMMAND_POP 2u
/* Reserved for the RenderBackend port (M1/M2). */
#define AILUNIA_ZUI_COMMAND_SHADOW 3u
#define AILUNIA_ZUI_COMMAND_PICTURE 4u
#define AILUNIA_ZUI_COMMAND_GLYPHS 5u
/* One connected cubic path. Each quad stores (start, control 1) in dest
 * and (control 2, end) in source. The stroke uses edge and edge_width.
 * Optional fill fades down to rect.y and uses reserved for its scene tag. */
#define AILUNIA_ZUI_COMMAND_PATH 6u
#define AILUNIA_ZUI_PATH_SEGMENTS 128u
/* Destination-out picture: alpha coverage is removed from the target. */
#define AILUNIA_ZUI_COMMAND_ERASE 7u
#define AILUNIA_ZUI_COMMAND_ARC 8u

/* Command flags. */
#define AILUNIA_ZUI_FLAG_HAS_CLIP 1u
#define AILUNIA_ZUI_FLAG_HAS_EDGE 2u
#define AILUNIA_ZUI_FLAG_FLIP_Y 4u
#define AILUNIA_ZUI_FLAG_ROUND_CAP 8u
#define AILUNIA_ZUI_FLAG_HAS_TONE 16u
#define AILUNIA_ZUI_FLAG_HAS_SCRIM 32u

/* Fill kinds for BOX. */
#define AILUNIA_ZUI_FILL_SOLID 0u
#define AILUNIA_ZUI_FILL_LINEAR 1u

/* Picture fit modes. */
#define AILUNIA_ZUI_FIT_FILL 0u
#define AILUNIA_ZUI_FIT_COVER 1u
#define AILUNIA_ZUI_FIT_CONTAIN 2u
#define AILUNIA_ZUI_FIT_REPEAT 3u

typedef struct ailunia_zui ailunia_zui;

/* On Linux display is wl_display*, surface is wl_surface*. */
typedef struct ailunia_zui_surface {
  void* display;
  void* surface;
} ailunia_zui_surface;

typedef struct ailunia_zui_size {
  uint32_t width;
  uint32_t height;
  float scale;
} ailunia_zui_size;

typedef struct ailunia_zui_rect {
  float x;
  float y;
  float width;
  float height;
} ailunia_zui_rect;

typedef struct ailunia_zui_color {
  float r;
  float g;
  float b;
  float a;
} ailunia_zui_color;

/* Corner radii: top-left, top-right, bottom-right, bottom-left. */
typedef struct ailunia_zui_radii {
  float top_left;
  float top_right;
  float bottom_right;
  float bottom_left;
} ailunia_zui_radii;

/* One glyph quad: dest is logical, source is in the glyph page. */
typedef struct ailunia_zui_quad {
  ailunia_zui_rect dest;
  ailunia_zui_rect source;
} ailunia_zui_quad;


typedef struct ailunia_zui_frame {
  /* 1 if a buffer was submitted, independently of command support. */
  uint8_t drawn;
  /* 1 if zui still has work (animation, uploads); submit another frame. */
  uint8_t more;
  uint16_t reserved16;
  uint32_t instances;
  uint32_t draws;
} ailunia_zui_frame;

typedef struct ailunia_zui_memory {
  uint64_t swapchain;
  uint64_t canvas;
  uint64_t pictures;
  uint64_t glyphs;
  uint64_t paths;
  uint64_t layers;
  uint64_t records;
  uint64_t staging;
  uint32_t images;
  uint32_t chunks;
} ailunia_zui_memory;

/*
 * One draw command. Fields that are not relevant for the command kind are
 * ignored. Logical pixels, origin top-left, straight (non-premultiplied) RGBA.
 */
typedef struct ailunia_zui_command {
  uint32_t kind;
  uint32_t tag; /* stable per-node tag, used by zui's scene diffing; 0 is valid but not animated */
  ailunia_zui_rect rect;
  ailunia_zui_radii radii;
  ailunia_zui_color fill;
  ailunia_zui_color edge;
  float edge_width;
  float opacity;
  union {
    float transform[6]; /* PUSH: [a b c d e f] column-major 2x3 */
    float scrim_position[4]; /* PICTURE: use with HAS_SCRIM. May coexist with tone. */
  };
  /* PUSH: clip rectangle. Repeating PICTURE/ERASE: one tile's logical
   * width and height. The first tile starts at rect's top-left corner. */
  ailunia_zui_rect clip;
  float clip_radius;
  uint32_t flags;
  uint32_t fill_kind; /* BOX: SOLID or LINEAR */
  uint32_t stop_count; /* BOX gradient or PICTURE scrim: 2..4 */
  float gradient_angle; /* Degrees clockwise from up */
  union {
    float stop_position[4];
    float arc_angles[2]; /* ARC: start and positive sweep in radians, starting at the right */
    float tone[2]; /* PICTURE with HAS_TONE: saturation, brightness */
  };
  ailunia_zui_color stop_color[4];
  uint32_t fit; /* PICTURE/ERASE: FILL/COVER/CONTAIN/REPEAT */
  char key[40]; /* PICTURE: NUL-terminated zui picture key */
  uint32_t glyph_page; /* GLYPHS: zui glyph page id */
  uint32_t quad_offset; /* GLYPHS: first quad in the submit quad array */
  uint32_t quad_count;
  uint32_t reserved;
} ailunia_zui_command;

const char* ailunia_zui_version(void);
const char* ailunia_zui_zui_version(void);
uint32_t ailunia_zui_abi_version(void);

/* Returns NULL on failure and writes the status to out_status (optional). */
ailunia_zui* ailunia_zui_create(
    const ailunia_zui_surface* surface, ailunia_zui_size size, int32_t* out_status);

void ailunia_zui_destroy(ailunia_zui* self);

/* Nonzero identity shared by all canvases using the same live display atlas.
 * Recreating a canvas preserves it. Recreating the atlas changes it. */
uint64_t ailunia_zui_atlas_generation(const ailunia_zui* self);

/* True only when the active physical device is Mesa's software Vulkan driver. */
int32_t ailunia_zui_uses_lavapipe(const ailunia_zui* self);

int32_t ailunia_zui_resize(ailunia_zui* self, ailunia_zui_size size);

/*
 * Uploads (or replaces) a premultiplied RGBA8 picture under `key`. The key is
 * copied; `pixels` only has to stay valid for the duration of the call. The
 * upload may be deferred by zui across frames (see ailunia_zui_frame.more).
 */
int32_t ailunia_zui_picture(
    ailunia_zui* self, const char* key, uint32_t width, uint32_t height, const uint8_t* pixels);

/* Edge-clamped, single-level texture for magnified backgrounds. */
int32_t ailunia_zui_picture_exact(
    ailunia_zui* self, const char* key, uint32_t width, uint32_t height, const uint8_t* pixels);

/* Exact, wrapping RGBA8 texture for FIT_REPEAT only. Use a distinct key.
 * Returns an error if an independent atlas slot cannot be allocated. */
int32_t ailunia_zui_picture_repeat(
    ailunia_zui* self, const char* key, uint32_t width, uint32_t height, const uint8_t* pixels);

void ailunia_zui_picture_drop(ailunia_zui* self, const char* key);

/* 1 if the picture is present in the canvas atlas, 0 if it is missing.
 * A hit or successful upload reserves an independent exact/repeat image for
 * this handle until its next scene is built. Explicit drop invalidates the
 * key on the shared atlas, including outstanding reservations. */
int32_t ailunia_zui_picture_present(ailunia_zui* self, const char* key);

/* Evicts unused picture chunks until the atlas is under `limit_bytes`. */
void ailunia_zui_picture_trim(ailunia_zui* self, uint64_t limit_bytes);

/* Opt into retiring the Wayland swapchain while retaining the display atlas. */
void ailunia_zui_set_idle_release(ailunia_zui* self, int allow);

/* From the render loop only. Release idle canvas resources without waiting for a frame. */
void ailunia_zui_trim_idle(void);

/* Reports the canvas and shared atlas footprint in bytes. Zero if the canvas is dormant. */
void ailunia_zui_memory_info(ailunia_zui* self, ailunia_zui_memory* out_memory);

/*
 * Builds the frame from `commands` and fills out_frame. A complete or partial
 * scene may have no damage. Only out_frame->drawn indicates a presentation.
 * Early errors clear out_frame. `commands` may be NULL when count is 0.
 */
int32_t ailunia_zui_submit(
    ailunia_zui* self, uint64_t now_ns, const ailunia_zui_command* commands, size_t count,
    const ailunia_zui_quad* quads, size_t quad_count, ailunia_zui_color background,
    ailunia_zui_frame* out_frame);

/* Allocates a glyph page (1024x1024) and returns its id in out_page. */
int32_t ailunia_zui_glyph_page(ailunia_zui* self, int colored, uint32_t* out_page);
/* Writes an RGBA8 (premultiplied) glyph bitmap into a page. */
void ailunia_zui_glyph_update(
    ailunia_zui* self, uint32_t page, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    const uint8_t* pixels, uint32_t row);

/* Monotonic clock used by zui frames and animations, in nanoseconds. */
uint64_t ailunia_zui_now_ns(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* AILUNIA_ZUI_H */
