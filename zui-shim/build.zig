// Copyright (c) 2026 Ailunia contributors
// SPDX-License-Identifier: MIT
const std = @import("std");

const xdg_shell_xml = "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml";

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{ .preferred_optimize_mode = .ReleaseFast });

    const zui_dep = b.dependency("zui", .{ .target = target, .optimize = optimize });
    const zui_mod = zui_dep.module("zui");

    const shim_mod = b.createModule(.{
        .root_source_file = b.path("src/shim.zig"),
        .target = target,
        .optimize = optimize,
        .link_libc = true,
        .imports = &.{
            .{ .name = "zui", .module = zui_mod },
            .{ .name = "vulkan", .module = zui_mod.import_table.get("vulkan").? },
        },
    });

    const lib = b.addLibrary(.{
        .name = "ailunia_zui",
        .root_module = shim_mod,
        .linkage = .static,
    });
    b.installArtifact(lib);
    b.installFile("include/ailunia_zui.h", "include/ailunia_zui.h");

    const tests = b.addTest(.{ .root_module = shim_mod });
    const run_tests = b.addRunArtifact(tests);
    const test_step = b.step("test", "Run shim unit tests");
    test_step.dependOn(&run_tests.step);

    const smoke = add_smoke(b, target, optimize, lib);
    b.installArtifact(smoke);
    const smoke_step = b.step("smoke", "Build the standalone Wayland rectangle smoke test");
    smoke_step.dependOn(&smoke.step);
}

fn add_smoke(
    b: *std.Build,
    target: std.Build.ResolvedTarget,
    optimize: std.builtin.OptimizeMode,
    lib: *std.Build.Step.Compile,
) *std.Build.Step.Compile {
    const header = b.addSystemCommand(&.{ "wayland-scanner", "client-header" });
    header.addFileArg(.{ .cwd_relative = xdg_shell_xml });
    const header_file = header.addOutputFileArg("xdg-shell-client-protocol.h");

    const code = b.addSystemCommand(&.{ "wayland-scanner", "private-code" });
    code.addFileArg(.{ .cwd_relative = xdg_shell_xml });
    const code_file = code.addOutputFileArg("xdg-shell-client-protocol.c");

    const smoke_mod = b.createModule(.{
        .target = target,
        .optimize = optimize,
        .link_libc = true,
    });
    smoke_mod.addIncludePath(b.path("include"));
    smoke_mod.addIncludePath(header_file.dirname());
    smoke_mod.addCSourceFiles(.{
        .files = &.{"examples/smoke.c"},
        .flags = &.{ "-std=c11", "-Wall", "-Wextra", "-Wno-unused-parameter" },
    });
    smoke_mod.addCSourceFile(.{
        .file = code_file,
        .flags = &.{"-std=c11"},
    });
    smoke_mod.linkSystemLibrary("wayland-client", .{});
    smoke_mod.linkLibrary(lib);

    return b.addExecutable(.{
        .name = "ailunia-zui-smoke",
        .root_module = smoke_mod,
    });
}
