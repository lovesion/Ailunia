// Copyright (c) 2026 Ailunia contributors
// SPDX-License-Identifier: MIT
//
// C ABI boundary between the C++ noctalia fork and zui (Zig/Vulkan).
// Only POD and opaque pointers cross this file; see docs/03-architecture.md.

const std = @import("std");
const zui = @import("zui");
const vk = @import("vulkan");

/// Compile-time feature selection for the zui module. Today this mirrors the
// defaults; it lives here so the shim, not the vendored zui, owns the choice.
pub const zui_features: zui.Features = .{};

pub const version: [:0]const u8 = "0.3.0";
pub const zui_version: [:0]const u8 = "0.1.2";
pub const abi_version: u32 = 3;

const Status = struct {
    const ok: c_int = 0;
    const unavailable: c_int = 1;
    const out_of_memory: c_int = 2;
    const invalid_argument: c_int = 3;
    const partial: c_int = 5;
};

const CSurface = extern struct {
    display: ?*anyopaque,
    surface: ?*anyopaque,
};

const CSize = extern struct {
    width: u32,
    height: u32,
    scale: f32,
};

const CRect = extern struct {
    x: f32,
    y: f32,
    width: f32,
    height: f32,
};

const CColor = extern struct {
    r: f32,
    g: f32,
    b: f32,
    a: f32,
};

const CRadii = extern struct {
    top_left: f32,
    top_right: f32,
    bottom_right: f32,
    bottom_left: f32,
};

const CFrame = extern struct {
    drawn: u8,
    more: u8,
    reserved16: u16,
    instances: u32,
    draws: u32,
};

const CMemory = extern struct {
    swapchain: u64,
    canvas: u64,
    pictures: u64,
    glyphs: u64,
    paths: u64,
    layers: u64,
    records: u64,
    staging: u64,
    images: u32,
    chunks: u32,
};

const CQuad = extern struct {
    dest: CRect,
    source: CRect,
};

const CCommand = extern struct {
    kind: u32,
    tag: u32,
    rect: CRect,
    radii: CRadii,
    fill: CColor,
    edge: CColor,
    edge_width: f32,
    opacity: f32,
    geometry: extern union { transform: [6]f32, scrim: [4]f32 },
    clip: CRect,
    clip_radius: f32,
    flags: u32,
    fill_kind: u32,
    stop_count: u32,
    gradient_angle: f32,
    positions: extern union { stop: [4]f32, arc: [2]f32, tone: [2]f32 },
    stop_color: [4]CColor,
    fit: u32,
    key: [40]u8,
    glyph_page: u32,
    quad_offset: u32,
    quad_count: u32,
    reserved: u32,
};

const command_box: u32 = 0;
const command_push: u32 = 1;
const command_pop: u32 = 2;
const command_shadow: u32 = 3;
const command_picture: u32 = 4;
const command_glyphs: u32 = 5;
const command_path: u32 = 6;
const command_erase: u32 = 7;
const command_arc: u32 = 8;

const flag_has_clip: u32 = 1;
const flag_has_edge: u32 = 2;
const flag_flip_y: u32 = 4;
const flag_round_cap: u32 = 8;
const flag_has_tone: u32 = 16;
const flag_has_scrim: u32 = 32;
// Alpha glyph page tag (bit 31 is zui's colored-page flag).
const alpha_page: u32 = 1 << 30;

const fill_solid: u32 = 0;
const fill_linear: u32 = 1;
const fit_repeat: u32 = 3;

comptime {
    std.debug.assert(@sizeOf(CSize) == 12);
    std.debug.assert(@sizeOf(CRect) == 16);
    std.debug.assert(@sizeOf(CColor) == 16);
    std.debug.assert(@sizeOf(CRadii) == 16);
    std.debug.assert(@sizeOf(CFrame) == 12);
    std.debug.assert(@sizeOf(CMemory) == 72);
    std.debug.assert(@sizeOf(CQuad) == 32);
    std.debug.assert(@sizeOf(CCommand) == 280);
    std.debug.assert(@offsetOf(CCommand, "rect") == 8);
    std.debug.assert(@offsetOf(CCommand, "geometry") == 80);
    std.debug.assert(@offsetOf(CCommand, "clip") == 104);
    std.debug.assert(@offsetOf(CCommand, "flags") == 124);
    std.debug.assert(@offsetOf(CCommand, "fill_kind") == 128);
    std.debug.assert(@offsetOf(CCommand, "fit") == 220);
    std.debug.assert(@offsetOf(CCommand, "key") == 224);
    std.debug.assert(@offsetOf(CCommand, "glyph_page") == 264);
}

const SharedAtlas = struct {
    atlas: *zui.Atlas,
    refs: u32,
    generation: u64,
};

var shared_atlases: ?std.AutoHashMap(*anyopaque, SharedAtlas) = null;
var last_atlas_generation: u64 = 0;

fn acquireAtlas(display: *anyopaque) !*zui.Atlas {
    if (shared_atlases == null) {
        shared_atlases = std.AutoHashMap(*anyopaque, SharedAtlas).init(std.heap.c_allocator);
    }
    const map = &shared_atlases.?;
    if (map.getPtr(display)) |entry| {
        entry.refs += 1;
        return entry.atlas;
    }
    const atlas = try zui.Atlas.openOwned(std.heap.c_allocator, display);
    errdefer atlas.close();
    // The allocator can reuse both the atlas address and the first glyph page.
    last_atlas_generation += 1;
    try map.put(display, .{ .atlas = atlas, .refs = 1, .generation = last_atlas_generation });
    return atlas;
}

fn releaseAtlas(display: *anyopaque) void {
    const map = &(shared_atlases orelse return);
    const entry = map.getPtr(display) orelse return;
    if (entry.refs > 1) {
        entry.refs -= 1;
        trimExactPictures(entry.atlas);
        entry.atlas.collect();
        return;
    }
    const atlas = entry.atlas;
    _ = map.remove(display);
    atlas.close();
}

// Canvases without another frame (in particular the wallpaper) would never
// get a chance to retire their upload buffers. Only the render thread visits this list.
var canvases: std.DoublyLinkedList = .{};

const Handle = struct {
    canvas: ?*zui.Canvas = null,
    atlas: *zui.Atlas,
    surface: zui.Surface,
    release_when_idle: bool = false,
    node: std.DoublyLinkedList.Node = .{},
    last_frame: ?u64 = null,
    size: zui.Size,
    background: Background = .{},
    pending_exact: u64 = 0,

    fn preparePicture(self: *Handle, key: []const u8) bool {
        const bit = exactSlot(self.atlas, key) orelse return false;
        self.pending_exact |= bit;
        return true;
    }

    fn finishScene(self: *Handle, scene: *zui.Scene) void {
        scene.end();
        if (!scene.failed) self.pending_exact = 0;
    }

    fn ensureCanvas(self: *Handle) zui.Error!*zui.Canvas {
        if (self.canvas) |canvas| return canvas;
        const canvas = try zui.Canvas.openShared(
            std.heap.c_allocator,
            self.atlas,
            self.surface,
            self.size,
            .{ .present = .fifo, .images = 0, .spare = false },
        );
        self.canvas = canvas;
        self.background = .{};
        return canvas;
    }
};

// The clear colour lives outside the retained scene. A skipped, unchanged
// submit still has a valid previous frame. Pending uploads need another draw.
const Background = struct {
    presented: ?CColor = null,

    fn needsDamage(self: Background, color: CColor) bool {
        const previous = self.presented orelse return true;
        return !std.meta.eql(previous, color);
    }

    fn update(self: *Background, color: CColor, drawn: bool, more: bool) void {
        if (more) {
            self.presented = null;
        } else if (drawn) {
            self.presented = color;
        }
    }
};

fn setStatus(out: ?*c_int, status: c_int) void {
    if (out) |p| p.* = status;
}

fn statusFromError(err: anyerror) c_int {
    return switch (err) {
        error.OutOfMemory => Status.out_of_memory,
        else => Status.unavailable,
    };
}

fn toSize(size: CSize) zui.Size {
    return .{ .width = size.width, .height = size.height, .scale = size.scale };
}

fn toRect(rect: CRect) zui.Rect {
    return .{ .x = rect.x, .y = rect.y, .w = rect.width, .h = rect.height };
}

fn toRadii(radii: CRadii) [4]f32 {
    return .{ radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left };
}

fn toColor(color: CColor) zui.Color {
    return .{ color.r, color.g, color.b, color.a };
}

fn toFill(color: CColor, opacity: f32) zui.Fill {
    return .{ .color = .{ color.r, color.g, color.b, color.a * opacity } };
}

fn toEdge(color: CColor, width: f32, opacity: f32) zui.Edge {
    return .{ .color = .{ color.r, color.g, color.b, color.a * opacity }, .width = width };
}

fn linearGradient(
    command: *const CCommand,
    positions: *const [4]f32,
    opacity: f32,
    stops: *[4]zui.Stop,
) zui.Gradient {
    const count: usize = @min(command.stop_count, 4);
    for (0..count) |i| {
        const color = toColor(command.stop_color[i]);
        stops[i] = .{
            .color = .{ color[0], color[1], color[2], color[3] * opacity },
            .position = positions[i],
        };
    }
    return .{ .linear = .{ .angle_degrees = command.gradient_angle, .stops = stops[0..count] } };
}

fn addBox(scene: *zui.Scene, command: *const CCommand) void {
    const opacity = std.math.clamp(command.opacity, 0.0, 1.0);
    const edge: ?zui.Edge = if (command.flags & flag_has_edge != 0)
        toEdge(command.edge, command.edge_width, opacity)
    else
        null;

    var fill: zui.Fill = toFill(command.fill, opacity);
    var stops: [4]zui.Stop = undefined;
    if (command.fill_kind == fill_linear and command.stop_count >= 2) {
        fill = .{ .gradient = linearGradient(command, &command.positions.stop, opacity, &stops) };
    }

    scene.item(command.tag, .{ .box = .{
        .rect = toRect(command.rect),
        .radii = toRadii(command.radii),
        .fill = fill,
        .edge = edge,
    } });
}

// zui rasterizes a path into one glyph-sized mask. Changing the raster
// density only for this item preserves its logical bounds and existing clip.
fn pathScale(scale: f32, sx: f32, sy: f32, width: f32, height: f32, stroke: f32) f32 {
    const extent = @max((width + 2) * sx, height * sy) + stroke * (sx + sy) * 0.5;
    // FreeType rounds the outline outward. zui rejects either dimension >= 1024.
    const limit: f32 = @floatFromInt(zui.glyph_side - 4);
    return if (extent * scale > limit) limit / extent else scale;
}

fn addPath(scene: *zui.Scene, command: *const CCommand, quads: []const CQuad) void {
    const start: usize = command.quad_offset;
    const count: usize = command.quad_count;
    if (count == 0 or count > 128 or start > quads.len or count > quads.len - start) return;
    const parts = quads[start..][0..count];
    var path: [128 + 6]zui.Command = undefined;
    var lo = parts[0].dest.y;
    var hi = lo;
    path[0] = .{ .move = .{ parts[0].dest.x, parts[0].dest.y } };
    for (parts, 1..) |part, i| {
        const a = part.dest;
        const b = part.source;
        lo = @min(lo, a.height, b.y, b.height);
        hi = @max(hi, a.height, b.y, b.height);
        path[i] = .{ .cubic = .{ .{ a.width, a.height }, .{ b.x, b.y }, .{ b.width, b.height } } };
    }
    if (command.fill.a > 0) {
        lo = @min(lo, command.rect.y);
        hi = @max(hi, command.rect.y);
    }
    const world = if (scene.stack.last()) |group| scene.now.nodes.items[group].world else [6]f32{ 1, 0, 0, 1, 0, 0 };
    const saved = scene.scale;
    defer scene.scale = saved;
    scene.scale = pathScale(
        saved,
        std.math.hypot(world[0], world[1]),
        std.math.hypot(world[2], world[3]),
        parts[count - 1].source.width - parts[0].dest.x,
        hi - lo,
        command.edge_width,
    );
    if (command.fill.a > 0) {
        // Double back along the baseline to add a transparent texel at
        // each side of the fill mask. At fractional offsets the sampler
        // needs the edge of both tiles, even outside their visible bounds.
        const right = parts[count - 1].source.width;
        const left = parts[0].dest.x;
        path[count + 1] = .{ .line = .{ right, command.rect.y } };
        path[count + 2] = .{ .line = .{ right + 1, command.rect.y } };
        path[count + 3] = .{ .line = .{ left - 1, command.rect.y } };
        path[count + 4] = .{ .line = .{ left, command.rect.y } };
        path[count + 5] = .close;
        var clear = toColor(command.fill);
        clear[3] = 0;
        const stops = [_]zui.Stop{
            .{ .color = toColor(command.fill), .position = 0 },
            .{ .color = clear, .position = 1 },
        };
        scene.item(command.reserved, .{ .path = .{
            .commands = path[0 .. count + 6],
            .fill = .{ .gradient = .{ .linear = .{ .angle_degrees = 180, .stops = &stops } } },
        } });
    }
    if (command.edge_width > 0 and command.edge.a > 0) {
        scene.item(command.tag, .{ .path = .{
            .commands = path[0 .. count + 1],
            .stroke = .{
                .width = command.edge_width,
                .color = toColor(command.edge),
                .join = .round,
                .cap = if (command.flags & flag_round_cap != 0) .round else .butt,
            },
        } });
    }
}

fn addArc(scene: *zui.Scene, command: *const CCommand) void {
    const rect = command.rect;
    const diameter = @min(rect.width, rect.height);
    const width = @min(command.edge_width, diameter * 0.5);
    const start, const sweep = command.positions.arc;
    if (!(width > 0 and sweep > 0)) return;
    const turn = 2.0 * std.math.pi;
    const path = [_]zui.Command{
        .{ .arc = .{
            .center = .{ rect.x + rect.width * 0.5, rect.y + rect.height * 0.5 },
            .radius = (diameter - width) * 0.5,
            .from = start,
            .to = start + @min(sweep, turn),
            .clockwise = true,
        } },
        .close,
    };
    var color = toColor(command.edge);
    color[3] *= std.math.clamp(command.opacity, 0.0, 1.0);
    scene.item(command.tag, .{ .path = .{
        .commands = if (sweep >= turn) &path else path[0..1],
        .stroke = .{
            .width = width,
            .color = color,
            .cap = if (command.flags & flag_round_cap != 0) .round else .butt,
        },
    } });
}

fn addShadow(scene: *zui.Scene, command: *const CCommand) void {
    const opacity = std.math.clamp(command.opacity, 0.0, 1.0);
    const color = toColor(command.fill);
    scene.item(command.tag, .{ .shadow = .{
        .rect = toRect(command.rect),
        .radii = toRadii(command.radii),
        .shadow = .{
            .color = .{ color[0], color[1], color[2], color[3] * opacity },
            .offset = .{ command.clip.x, command.clip.y },
            .blur = command.clip.width,
            .spread = command.clip.height,
        },
    } });
}

fn tileCount(command: *const CCommand) ?[2]f32 {
    const tile = [2]f32{ command.clip.width, command.clip.height };
    const size = [2]f32{ command.rect.width, command.rect.height };
    var counts: [2]f32 = undefined;
    for (tile, size, &counts) |side, extent, *n| {
        if (!(side > 0) or !std.math.isFinite(side)) return null;
        n.* = extent / side;
        if (!(n.* > 0) or !std.math.isFinite(n.*)) return null;
    }
    return counts;
}

fn addPicture(scene: *zui.Scene, command: *const CCommand, tiles: ?[2]f32) void {
    const key = std.mem.sliceTo(&command.key, 0);
    if (key.len == 0) {
        return;
    }
    const erase = command.kind == command_erase;
    const fit: zui.Fit = switch (command.fit) {
        1 => .cover,
        2 => .contain,
        else => .fill,
    };
    const toned = command.flags & flag_has_tone != 0;
    var stops: [4]zui.Stop = undefined;
    const scrim = !erase and command.flags & flag_has_scrim != 0 and command.stop_count >= 2;
    if (toned) scene.push(0, .{ .tone = command.positions.tone });
    scene.item(command.tag, .{ .picture = .{
        .key = key,
        .rect = toRect(command.rect),
        .fit = fit,
        .tile_count = tiles,
        .radii = toRadii(command.radii),
        .alpha = std.math.clamp(command.opacity, 0.0, 1.0),
        .flip_y = command.flags & flag_flip_y != 0,
        .scrim = if (scrim) linearGradient(command, &command.geometry.scrim, 1, &stops) else null,
        .erase = erase,
    } });
    if (toned) scene.pop();
}

fn addGlyphs(scene: *zui.Scene, command: *const CCommand, quads: []const CQuad) void {
    if (command.quad_count == 0) {
        return;
    }
    const start: usize = command.quad_offset;
    const end = start + command.quad_count;
    if (end > quads.len) {
        return;
    }
    const zquads: []const zui.Quad = @ptrCast(quads[start..end]);
    scene.item(command.tag, .{ .glyphs = .{
        .page = command.glyph_page & ~alpha_page,
        .quads = zquads,
        .color = toColor(command.fill),
    } });
}

fn addPush(scene: *zui.Scene, command: *const CCommand) void {
    var group: zui.Group = .{
        .transform = command.geometry.transform,
        .alpha = std.math.clamp(command.opacity, 0.0, 1.0),
        .blur = @as(f32, @floatFromInt(command.reserved)) / 1000.0,
    };
    if (command.flags & flag_has_clip != 0) {
        group.clip = .{ .rect = toRect(command.clip), .radius = command.clip_radius };
    }
    scene.push(command.tag, group);
}

fn nowNs() u64 {
    const io = std.Io.Threaded.global_single_threaded.io();
    return @intCast(std.Io.Clock.awake.now(io).nanoseconds);
}

pub export fn ailunia_zui_version() callconv(.c) [*:0]const u8 {
    return version.ptr;
}

pub export fn ailunia_zui_zui_version() callconv(.c) [*:0]const u8 {
    return zui_version.ptr;
}

pub export fn ailunia_zui_abi_version() callconv(.c) u32 {
    return abi_version;
}

pub export fn ailunia_zui_create(
    surface: ?*const CSurface,
    size: CSize,
    out_status: ?*c_int,
) callconv(.c) ?*Handle {
    setStatus(out_status, Status.ok);

    const surface_desc = surface orelse {
        setStatus(out_status, Status.invalid_argument);
        return null;
    };
    const display = surface_desc.display orelse {
        setStatus(out_status, Status.invalid_argument);
        return null;
    };
    const window = surface_desc.surface orelse {
        setStatus(out_status, Status.invalid_argument);
        return null;
    };
    if (size.width == 0 or size.height == 0 or !(size.scale > 0.0) or !std.math.isFinite(size.scale)) {
        setStatus(out_status, Status.invalid_argument);
        return null;
    }

    const atlas = acquireAtlas(display) catch |err| {
        setStatus(out_status, statusFromError(err));
        return null;
    };
    const handle = std.heap.c_allocator.create(Handle) catch {
        releaseAtlas(display);
        setStatus(out_status, Status.out_of_memory);
        return null;
    };
    handle.* = .{
        .atlas = atlas,
        .surface = .{ .display = display, .window = window },
        .size = toSize(size),
    };
    _ = handle.ensureCanvas() catch |err| {
        std.heap.c_allocator.destroy(handle);
        releaseAtlas(display);
        setStatus(out_status, statusFromError(err));
        return null;
    };
    canvases.append(&handle.node);
    return handle;
}

pub export fn ailunia_zui_destroy(self: ?*Handle) callconv(.c) void {
    const handle = self orelse return;
    const display = handle.surface.display;
    canvases.remove(&handle.node);
    if (handle.canvas) |canvas| canvas.close();
    releaseAtlas(display);
    std.heap.c_allocator.destroy(handle);
}

pub export fn ailunia_zui_atlas_generation(self: ?*const Handle) callconv(.c) u64 {
    const handle = self orelse return 0;
    const map = &(shared_atlases orelse return 0);
    const entry = map.get(handle.surface.display) orelse return 0;
    return entry.generation;
}

fn isLavapipe(kind: vk.VkPhysicalDeviceType, name: []const u8) bool {
    return kind == vk.VK_PHYSICAL_DEVICE_TYPE_CPU and
        (std.mem.startsWith(u8, name, "llvmpipe") or std.mem.startsWith(u8, name, "lavapipe"));
}

pub export fn ailunia_zui_uses_lavapipe(self: ?*const Handle) callconv(.c) c_int {
    const handle = self orelse return 0;
    const device = handle.atlas.device;
    var properties: vk.VkPhysicalDeviceProperties = undefined;
    device.i.vkGetPhysicalDeviceProperties(device.physical, &properties);
    return @intFromBool(isLavapipe(properties.deviceType, std.mem.asBytes(&properties.deviceName)));
}

pub export fn ailunia_zui_resize(self: ?*Handle, size: CSize) callconv(.c) c_int {
    const handle = self orelse return Status.invalid_argument;
    if (size.width == 0 or size.height == 0 or !(size.scale > 0.0) or !std.math.isFinite(size.scale)) {
        return Status.invalid_argument;
    }
    handle.size = toSize(size);
    handle.background = .{};
    const canvas = handle.canvas orelse return Status.ok;
    canvas.resize(handle.size);
    canvas.damage(.{
        .x = 0,
        .y = 0,
        .w = @floatFromInt(size.width),
        .h = @floatFromInt(size.height),
    });
    return Status.ok;
}

pub export fn ailunia_zui_submit(
    self: ?*Handle,
    now_ns: u64,
    commands: ?[*]const CCommand,
    count: usize,
    quads: ?[*]const CQuad,
    quad_count: usize,
    background: CColor,
    out_frame: ?*CFrame,
) callconv(.c) c_int {
    if (out_frame) |out| out.* = std.mem.zeroes(CFrame);
    const handle = self orelse return Status.invalid_argument;
    if (count > 0 and commands == null) {
        return Status.invalid_argument;
    }
    if (quad_count > 0 and quads == null) {
        return Status.invalid_argument;
    }
    const quad_slice: []const CQuad = if (quads) |q| q[0..quad_count] else &.{};

    const canvas = handle.ensureCanvas() catch |err| return statusFromError(err);
    const scene = canvas.scene(0);
    scene.begin();

    var supported = true;
    if (commands) |items| {
        for (items[0..count]) |*command| {
            switch (command.kind) {
                command_box => addBox(scene, command),
                command_shadow => addShadow(scene, command),
                command_arc => addArc(scene, command),
                command_path => addPath(scene, command, quad_slice),
                command_push => addPush(scene, command),
                command_pop => scene.pop(),
                command_picture, command_erase => {
                    const key = std.mem.sliceTo(&command.key, 0);
                    var tiles: ?[2]f32 = null;
                    if (command.fit == fit_repeat) {
                        const t = &handle.atlas.textures;
                        const p = t.pictures.get(key);
                        tiles = tileCount(command);
                        if (tiles == null or p == null or !t.repeats(p.?.texture)) {
                            supported = false;
                            continue;
                        }
                    }
                    if (key.len > 0) {
                        _ = canvas.pictureUse(key);
                    }
                    addPicture(scene, command, tiles);
                },
                command_glyphs => addGlyphs(scene, command, quad_slice),
                else => supported = false,
            }
        }
    }

    handle.finishScene(scene);
    if (handle.background.needsDamage(background)) {
        const scale = if (handle.size.scale > 0.0) handle.size.scale else 1.0;
        canvas.damage(.{
            .x = 0,
            .y = 0,
            .w = @as(f32, @floatFromInt(handle.size.width)) / scale,
            .h = @as(f32, @floatFromInt(handle.size.height)) / scale,
        });
    }
    const now = if (now_ns == 0) nowNs() else now_ns;
    const frame = canvas.frame(
        now,
        .{ background.r, background.g, background.b, background.a },
    );

    handle.background.update(background, frame.drawn, frame.more);
    if (frame.drawn or frame.more) handle.last_frame = now;
    if (out_frame) |out| {
        out.* = .{
            .drawn = @intFromBool(frame.drawn),
            .more = @intFromBool(frame.more),
            .reserved16 = 0,
            .instances = frame.instances,
            .draws = frame.draws,
        };
    }

    // A skipped command does not undo the presentation performed by frame().
    // This result also applies when the remaining scene had no damage.
    return if (supported) Status.ok else Status.partial;
}

test "early submit failure clears prior presentation and retry state" {
    var out = CFrame{ .drawn = 1, .more = 1, .reserved16 = 0, .instances = 2, .draws = 1 };
    const status = ailunia_zui_submit(null, 0, null, 0, null, 0, std.mem.zeroes(CColor), &out);
    try std.testing.expectEqual(Status.invalid_argument, status);
    try std.testing.expectEqual(std.mem.zeroes(CFrame), out);
}

pub export fn ailunia_zui_picture(
    self: ?*Handle,
    key: ?[*:0]const u8,
    width: u32,
    height: u32,
    pixels: ?[*]const u8,
) callconv(.c) c_int {
    return uploadPicture(self, key, width, height, pixels, .bucket);
}

pub export fn ailunia_zui_picture_exact(
    self: ?*Handle,
    key: ?[*:0]const u8,
    width: u32,
    height: u32,
    pixels: ?[*]const u8,
) callconv(.c) c_int {
    return uploadPicture(self, key, width, height, pixels, .exact);
}

pub export fn ailunia_zui_picture_repeat(
    self: ?*Handle,
    key: ?[*:0]const u8,
    width: u32,
    height: u32,
    pixels: ?[*]const u8,
) callconv(.c) c_int {
    return uploadPicture(self, key, width, height, pixels, .repeat);
}

const PictureMode = enum { bucket, exact, repeat };

fn uploadPicture(
    self: ?*Handle,
    key: ?[*:0]const u8,
    width: u32,
    height: u32,
    pixels: ?[*]const u8,
    mode: PictureMode,
) c_int {
    const handle = self orelse return Status.invalid_argument;
    const key_ptr = key orelse return Status.invalid_argument;
    const data = pixels orelse return Status.invalid_argument;
    if (width == 0 or height == 0) {
        return Status.invalid_argument;
    }
    const texels = std.math.mul(usize, @as(usize, width), @as(usize, height)) catch
        return Status.invalid_argument;
    const bytes = std.math.mul(usize, texels, 4) catch return Status.invalid_argument;
    const image: zui.Pixels = .{
        .format = .rgba8,
        .width = width,
        .height = height,
        .levels = 1,
        .bytes = data[0..bytes],
    };
    const name = std.mem.span(key_ptr);
    const previous = exactSlot(handle.atlas, name) orelse 0;
    defer if (previous != 0) {
        const next = exactSlot(handle.atlas, name) orelse 0;
        if (previous != next) remapPending(handle.atlas, previous, next);
    };
    if (mode == .repeat) {
        if (name.len == 0 or name.len >= @sizeOf(@FieldType(CCommand, "key"))) {
            return Status.invalid_argument;
        }
        handle.atlas.pictureRepeat(name, image) catch |err| return statusFromError(err);
        return if (handle.preparePicture(name)) Status.ok else Status.unavailable;
    }
    if (mode == .exact) {
        handle.atlas.pictureFullRes(name, image, .{}) catch |err| return statusFromError(err);
        if (handle.preparePicture(name)) return Status.ok;
        // No free array slot. A regular picture can still share a bucket.
    }
    handle.atlas.picture(name, image) catch |err| return statusFromError(err);
    return if (handle.atlas.pictureSize(name) != null) Status.ok else Status.unavailable;
}

pub export fn ailunia_zui_glyph_page(self: ?*Handle, colored: c_int, out_page: ?*u32) callconv(.c) c_int {
    const handle = self orelse return Status.invalid_argument;
    const page = handle.atlas.glyphPage(colored != 0) orelse return Status.unavailable;
    // A page can legitimately encode texture 0/layer 0, but 0 is the shim's
    // invalid id. Tag alpha pages so every valid id is non-zero; the tag is
    // stripped before the page reaches zui.
    const id = if (colored != 0) page else page | alpha_page;
    if (out_page) |out| out.* = id;
    return Status.ok;
}

pub export fn ailunia_zui_glyph_update(
    self: ?*Handle,
    page: u32,
    x: u32,
    y: u32,
    width: u32,
    height: u32,
    pixels: ?[*]const u8,
    row: u32,
) callconv(.c) void {
    const handle = self orelse return;
    const data = pixels orelse return;
    if (width == 0 or height == 0 or row == 0) return;
    const len = @as(usize, row) * @as(usize, height);
    handle.atlas.glyphUpdate(page & ~alpha_page, x, y, width, height, data[0..len], row);
}

pub export fn ailunia_zui_picture_drop(self: ?*Handle, key: ?[*:0]const u8) callconv(.c) void {
    const handle = self orelse return;
    const key_ptr = key orelse return;
    const name = std.mem.span(key_ptr);
    const bit = exactSlot(handle.atlas, name) orelse return;
    if (bit != 0) remapPending(handle.atlas, bit, 0);
    handle.atlas.dropPicture(name);
}

pub export fn ailunia_zui_picture_present(self: ?*Handle, key: ?[*:0]const u8) callconv(.c) c_int {
    const handle = self orelse return Status.invalid_argument;
    const key_ptr = key orelse return Status.invalid_argument;
    return @intFromBool(handle.preparePicture(std.mem.span(key_ptr)));
}

pub export fn ailunia_zui_picture_trim(self: ?*Handle, limit_bytes: u64) callconv(.c) void {
    const handle = self orelse return;
    if (handle.canvas) |canvas| {
        canvas.pictureTrim(limit_bytes);
    } else {
        handle.atlas.pictureTrim(limit_bytes);
    }
}

pub export fn ailunia_zui_set_idle_release(self: ?*Handle, allow: c_int) callconv(.c) void {
    const handle = self orelse return;
    handle.release_when_idle = allow != 0;
}

fn idleForTrim(last_frame: ?u64, now: u64) bool {
    const last = last_frame orelse return false;
    return now -| last >= 2 * std.time.ns_per_s;
}

// Missing key = null. Ordinary buckets use zero and need no reservation.
fn exactSlot(atlas: *const zui.Atlas, key: []const u8) ?u64 {
    const t = &atlas.textures;
    comptime std.debug.assert(@typeInfo(@FieldType(zui.Atlas, "arrays")).array.len == 64);
    const p = t.pictures.getPtr(key) orelse return null;
    const slot = t.surfaces[p.texture];
    if (slot.width == 0 or slot.streaming or slot.external) return 0;
    return @as(u64, 1) << @intCast(p.texture);
}

// Replacement can move the same key to an earlier free slot. Explicit
// deletion must not leave a reservation protecting an unrelated future key.
fn remapPending(atlas: *zui.Atlas, old: u64, new: u64) void {
    var it = canvases.first;
    while (it) |node| : (it = node.next) {
        const h: *Handle = @fieldParentPtr("node", node);
        if (h.atlas == atlas and h.pending_exact & old != 0) {
            h.pending_exact = (h.pending_exact & ~old) | new;
        }
    }
}

// zui's pictureTrim only visits buckets. Exact-size wallpaper images
// occupy one slot each. As in Textures.trim, keep every image used in
// the latest build of a seated scene (including on a different output).
fn trimExactPictures(atlas: *zui.Atlas) void {
    const t = &atlas.textures;
    const any = for (t.surfaces) |slot| {
        if (slot.width != 0 and !slot.streaming and !slot.external) break true;
    } else false;
    if (!any) return;
    var pending: u64 = 0;
    var node = canvases.first;
    while (node) |n| : (node = n.next) {
        const h: *Handle = @fieldParentPtr("node", n);
        if (h.atlas == atlas) pending |= h.pending_exact;
    }
    var unused: [atlas.arrays.len][]const u8 = undefined;
    var n: usize = 0;
    var it = t.pictures.iterator();
    pictures: while (it.next()) |entry| {
        const p = entry.value_ptr;
        const slot = t.surfaces[p.texture];
        if (slot.width == 0 or slot.streaming or slot.external) continue;
        if (pending & (@as(u64, 1) << @intCast(p.texture)) != 0) continue;
        const scenes = @divExact(t.builds.len, atlas.seated.len);
        for (atlas.seated, 0..) |target, seat| {
            if (target == null) continue;
            const i = seat * scenes;
            if (pictureInUse(p.seen[i..][0..scenes], t.builds[i..][0..scenes])) continue :pictures;
        }
        unused[n] = entry.key_ptr.*;
        n += 1;
    }
    for (unused[0..n]) |name| atlas.dropPicture(name);
}

fn pictureInUse(seen: []const u64, builds: []const u64) bool {
    for (seen, builds) |at, build| if (at != 0 and at >= build) return true;
    return false;
}

pub export fn ailunia_zui_trim_idle() callconv(.c) void {
    const now = nowNs();
    var it = canvases.first;
    while (it) |node| : (it = node.next) {
        const handle: *Handle = @fieldParentPtr("node", node);
        if (!idleForTrim(handle.last_frame, now)) continue;
        const canvas = handle.canvas orelse continue;
        // Skip unfinished frames rather than waiting on the render thread.
        if (!canvas.target.trim(0)) continue;
        if (handle.release_when_idle and handle.background.presented != null) {
            // Only the wallpaper opts in. Leave the committed wl_surface
            // alone. The shared atlas keeps the device and glyph IDs alive,
            // and ensureCanvas forces a complete redraw on the next submit.
            canvas.close();
            handle.canvas = null;
            // Unseating the wallpaper made its picture buckets reclaimable.
            // zui skips those still used by any live scene. C++ retains the
            // exact upload source for the next transition or output resize.
            handle.atlas.pictureTrim(0);
            trimExactPictures(handle.atlas);
            handle.atlas.trim();
        } else {
            canvas.trim();
        }
        handle.last_frame = null;
    }
}

pub export fn ailunia_zui_memory_info(self: ?*Handle, out_memory: ?*CMemory) callconv(.c) void {
    const handle = self orelse return;
    const out = out_memory orelse return;
    const canvas = handle.canvas orelse {
        out.* = std.mem.zeroes(CMemory);
        return;
    };
    const m = canvas.memory();
    out.* = .{
        .swapchain = m.swapchain,
        .canvas = m.canvas,
        .pictures = m.pictures,
        .glyphs = m.glyphs,
        .paths = m.paths,
        .layers = m.layers,
        .records = m.records,
        .staging = m.staging,
        .images = m.images,
        .chunks = m.chunks,
    };
}

pub export fn ailunia_zui_now_ns() callconv(.c) u64 {
    return nowNs();
}

test "a skipped frame retains the clear colour, while background changes and deferred uploads redraw" {
    const red = CColor{ .r = 1, .g = 0, .b = 0, .a = 1 };
    const green = CColor{ .r = 0, .g = 1, .b = 0, .a = 1 };
    var background: Background = .{};
    try std.testing.expect(background.needsDamage(red));
    background.update(red, true, false);
    background.update(red, false, false);
    try std.testing.expect(!background.needsDamage(red));
    try std.testing.expect(background.needsDamage(green));
    background.update(green, false, false);
    try std.testing.expect(background.needsDamage(green));
    background.update(green, true, true);
    try std.testing.expect(background.needsDamage(green));
    background.update(green, true, false);
    try std.testing.expect(!background.needsDamage(green));
}

test "only the selected Mesa CPU driver needs the library reference" {
    try std.testing.expect(isLavapipe(vk.VK_PHYSICAL_DEVICE_TYPE_CPU, "llvmpipe (LLVM 23.1.5, 256 bits)"));
    try std.testing.expect(!isLavapipe(vk.VK_PHYSICAL_DEVICE_TYPE_CPU, "other software renderer"));
    try std.testing.expect(!isLavapipe(vk.VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU, "llvmpipe"));
    try std.testing.expectEqual(@as(c_int, 0), ailunia_zui_uses_lavapipe(null));
}

test "curve masks fit high-DPI graphs without downsampling ordinary plots" {
    try std.testing.expectEqual(@as(f32, 1.25), pathScale(1.25, 1, 1, 776, 104, 2.5));
    const tall = pathScale(2, 1, 1, 320, 528, 3);
    try std.testing.expect(tall > 1.9 and (528 + 3) * tall < 1024);
    const zoomed = pathScale(1.25, 2, 1, 620, 160, 3);
    try std.testing.expect(zoomed > 0.8 and (622 * 2 + 4.5) * zoomed < 1024);
}

test "an exact picture stays until its final output has advanced" {
    const seen = [_]u64{ 2, 5, 0 };
    try std.testing.expect(pictureInUse(&seen, &.{ 3, 5, 1 }));
    try std.testing.expect(!pictureInUse(&seen, &.{ 3, 6, 1 }));
    try std.testing.expect(!pictureInUse(&.{0}, &.{0}));
}

test "retiring an output preserves prepared keys, even before a dormant canvas reopens" {
    var atlas: zui.Atlas = undefined;
    var device: @TypeOf(atlas.device.*) = undefined;
    device.max_image_dim = 8192;
    const alloc = std.testing.allocator;
    atlas = .{ .gpa = alloc, .device = &device, .textures = try @FieldType(zui.Atlas, "textures").init(alloc) };
    const t = &atlas.textures;
    defer t.deinit();
    var a: Handle = .{ .atlas = &atlas, .surface = undefined, .size = undefined };
    canvases.append(&a.node);
    defer canvases.remove(&a.node);
    const pixel: zui.Pixels = .{ .width = 1, .height = 1, .format = .rgba8, .bytes = "rgba" };
    {
        var b: Handle = .{ .atlas = &atlas, .surface = undefined, .size = undefined };
        canvases.append(&b.node);
        defer canvases.remove(&b.node);
        try std.testing.expectEqual(Status.ok, ailunia_zui_picture_exact(&a, "first", 1, 1, "rgba"));
        try std.testing.expectEqual(Status.ok, ailunia_zui_picture_exact(&b, "next", 1, 1, "rgba"));
        try std.testing.expectEqual(1, ailunia_zui_picture_present(&a, "next"));
        try std.testing.expectEqual(3, a.pending_exact);
        ailunia_zui_picture_drop(&b, "first");
        try std.testing.expectEqual(2, a.pending_exact);
        try std.testing.expectEqual(Status.ok, ailunia_zui_picture_exact(&b, "next", 1, 1, "rgba"));
        try std.testing.expectEqual(1, a.pending_exact);
        try t.storeFullRes("tile", pixel, .{ .repeat = true }, 8192);
        try std.testing.expectEqual(1, ailunia_zui_picture_present(&a, "tile"));
        try std.testing.expectEqual(Status.ok, ailunia_zui_picture_exact(&b, "orphan", 1, 1, "rgba"));
        // A different output may drain these uploads before a has begun a scene.
        while (t.uploads.items.len != 0) t.sent(t.uploads.orderedRemove(0));
    }
    trimExactPictures(&atlas);
    try std.testing.expect(atlas.pictureSize("orphan") == null);
    try std.testing.expect(atlas.pictureSize("next") != null and atlas.pictureSize("tile") != null);
    var target: @TypeOf(atlas.seated[0].?.*) = undefined;
    const seat = atlas.seat(&target).?;
    var scene = zui.Scene.init(alloc, t, 0);
    defer scene.deinit();
    scene.begin();
    scene.item(1, .{ .picture = .{ .key = "tile", .rect = .{ .w = 9, .h = 8 }, .tile_count = .{ 9, 8 } } });
    a.finishScene(&scene);
    try std.testing.expect(!scene.failed and a.pending_exact == 0);
    trimExactPictures(&atlas);
    try std.testing.expect(atlas.pictureSize("next") == null and atlas.pictureSize("tile") != null);
    atlas.unseat(seat, &target);
    trimExactPictures(&atlas);
    try std.testing.expect(atlas.pictureSize("tile") == null);
}

test "only canvases idle for two seconds can release resources" {
    const delay = 2 * std.time.ns_per_s;
    try std.testing.expect(!idleForTrim(null, delay));
    try std.testing.expect(!idleForTrim(3, 2));
    try std.testing.expect(!idleForTrim(1, delay));
    try std.testing.expect(idleForTrim(1, delay + 1));
}

test "C ABI sizes match the public header" {
    try std.testing.expectEqual(@as(usize, 280), @sizeOf(CCommand));
    try std.testing.expectEqual(@as(usize, 32), @sizeOf(CQuad));
    try std.testing.expectEqual(@as(usize, 12), @sizeOf(CFrame));
    try std.testing.expectEqual(@as(usize, 12), @sizeOf(CSize));
}

test "repeat uses the logical period and rejects invalid tiles" {
    var command = std.mem.zeroes(CCommand);
    command.rect = .{ .x = -41, .y = 9, .width = 800, .height = 480 };
    command.clip.width = 400;
    command.clip.height = 240;
    try std.testing.expectEqual([2]f32{ 2, 2 }, tileCount(&command).?);
    command.clip.width = 320;
    try std.testing.expectEqual([2]f32{ 2.5, 2 }, tileCount(&command).?);
    for ([_]f32{ 0, -1, std.math.inf(f32), std.math.nan(f32) }) |v| {
        command.clip.height = v;
        try std.testing.expect(tileCount(&command) == null);
    }
    try std.testing.expectEqual(Status.invalid_argument, ailunia_zui_picture_repeat(null, "tile", 1, 1, "rgba"));
}

test "rect and radii conversion keeps order" {
    const rect: CRect = .{ .x = 1, .y = 2, .width = 3, .height = 4 };
    const converted = toRect(rect);
    try std.testing.expectEqual(@as(f32, 1), converted.x);
    try std.testing.expectEqual(@as(f32, 4), converted.h);

    const radii: CRadii = .{ .top_left = 1, .top_right = 2, .bottom_right = 3, .bottom_left = 4 };
    try std.testing.expectEqual([4]f32{ 1, 2, 3, 4 }, toRadii(radii));
}
