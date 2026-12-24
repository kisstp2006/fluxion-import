// SPDX-License-Identifier: MIT OR Apache-2.0

const std = @import("std");

/// The C core, its C3 module and its C# binding, where the engine keeps its
/// plugins; their tests beside the engine's.
const module_dir = "Code/EnginePlugins/Import";
const tests_dir = "UnitTests/EnginePluginsTest/Import";

/// The C core's files, each a part of the reading or of what is made.
const sources = [_][]const u8{
    "import_core.c",
    "import_json.c",
    "import_gltf.c",
    "import_vrm.c",
    "import_inflate.c",
    "import_fbx_parse.c",
    "import_fbx_scene.c",
    "import_meshlets.c",
    "import_toon.c",
    "import_bc.c",
    "import_images.c",
    "import_names.c",
    "import_clips.c",
};

const c_flags = [_][]const u8{ "-std=c11", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off" };
/// After Zig's own flags, so they win: the C core as a release build compiles
/// it, as fluxion-image's is. A Debug build of the program around it is for
/// stepping through that program; the core at -O0 with UBSan reads a model
/// ten times slower.
const c_optimised = [_][]const u8{ "-O2", "-fno-sanitize=undefined", "-fno-stack-protector", "-Wno-unused-command-line-argument" };

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{ .default_target = oldestProcessor(b) });
    const optimize = b.standardOptimizeOption(.{});
    const c_debug = b.option(bool, "c-debug", "Build the C core as the Zig is, -O0 and UBSan in Debug, rather than optimised") orelse false;

    // zig build native: the C core as a shared library (what C# loads) and a
    // static one, with its header.
    const static = b.addLibrary(.{ .name = "fluxion_import_static", .linkage = .static, .root_module = cModule(b, target, optimize, cFlags(b, optimize, c_debug, &.{})) });
    const shared = b.addLibrary(.{ .name = "fluxion_import", .linkage = .dynamic, .root_module = cModule(b, target, optimize, cFlags(b, optimize, c_debug, &.{ "-DFX_IMPORT_SHARED", "-DFX_IMPORT_BUILD" })) });
    shared.installHeader(b.path(module_dir ++ "/fluxion_import.h"), "fluxion_import.h");
    shared.installHeader(b.dependency("fluxion_foundation", .{}).path("Code/Foundation/Basics/fluxion_basics.h"), "fluxion_basics.h");
    const install_shared = b.addInstallArtifact(shared, .{});
    const install_static = b.addInstallArtifact(static, .{});
    const native_step = b.step("native", "Build the C core as a shared and a static library");
    native_step.dependOn(&install_shared.step);
    native_step.dependOn(&install_static.step);
    b.getInstallStep().dependOn(native_step);

    // zig build test: the C API from C, against the static library. Most
    // models it reads it writes itself; Blender's FBX test set is in
    // Data/UnitTests/Import, and FLUXION_TEST_VRM names an avatar from
    // outside, where it is set.
    const c_test_mod = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true });
    c_test_mod.addIncludePath(b.path(module_dir));
    c_test_mod.addIncludePath(b.path(tests_dir));
    c_test_mod.addIncludePath(b.dependency("fluxion_image", .{}).path("Code/Foundation/Image"));
    useFoundation(b, c_test_mod);
    c_test_mod.addCSourceFile(.{ .file = b.path(tests_dir ++ "/import_c.c"), .flags = &.{ "-std=c11", "-Wall", "-Wextra", "-Werror" } });
    c_test_mod.linkLibrary(static);
    const c_tests = b.addExecutable(.{ .name = "fluxion-import-c-tests", .root_module = c_test_mod });
    const run_c_tests = b.addRunArtifact(c_tests);
    run_c_tests.addDirectoryArg(b.path("Data/UnitTests/Import"));
    run_c_tests.has_side_effects = true;
    run_c_tests.expectExitCode(0);
    const test_step = b.step("test", "Run the C API tests");
    test_step.dependOn(&run_c_tests.step);

    // zig build bench -- [--summary <dir>] <model>...: models read and timed,
    // and what was read set beside another importer's summary of them;
    // zig build bench -- --fbx <file.fbx> <file.glb>: an FBX set beside
    // Blender's glTF of it.
    const tool_optimize: std.lang.Optimize = if (optimize == .debug) .ReleaseFast else optimize;
    const tool_static = b.addLibrary(.{ .name = "fluxion_import_tool", .linkage = .static, .root_module = cModule(b, target, tool_optimize, &c_flags) });
    const bench_mod = b.createModule(.{ .target = target, .optimize = tool_optimize, .link_libc = true });
    bench_mod.addIncludePath(b.path(module_dir));
    bench_mod.addIncludePath(b.path(tests_dir));
    bench_mod.addIncludePath(b.dependency("fluxion_image", .{}).path("Code/Foundation/Image"));
    useFoundation(b, bench_mod);
    bench_mod.addCSourceFile(.{ .file = b.path("bench/import_bench.c"), .flags = &c_flags });
    bench_mod.linkLibrary(tool_static);
    const bench = b.addExecutable(.{ .name = "fluxion-import-bench", .root_module = bench_mod });
    b.installArtifact(bench);
    const run_bench = b.addRunArtifact(bench);
    run_bench.addPassthruArgs();
    b.step("bench", "Time reading models, and set them beside another importer's summaries").dependOn(&run_bench.step);

    // zig build test-managed: the shared library, and the C# binding's tests
    // run against it (.NET 10).
    const dotnet = b.option([]const u8, "dotnet", "Path to the .NET SDK executable") orelse "dotnet";
    const managed = b.addSystemCommand(&.{ dotnet, "run", "--project" });
    managed.addFileArg(b.path(tests_dir ++ "/Fluxion.Import.Tests/Fluxion.Import.Tests.csproj"));
    managed.addArgs(&.{ "--configuration", "Release", "-m:2" });
    managed.addDirectoryArg2(.{ .relative = .{ .base = if (target.result.os.tag == .windows) .install_bin else .install_lib } }, .{ .prefix = "--property:FluxionImportNativeDir=" });
    managed.step.dependOn(&install_shared.step);
    managed.has_side_effects = true;
    b.step("test-managed", "Build the shared library and run the C# tests against it").dependOn(&managed.step);

    // zig build test-c3: the C3 module's tests, linked against the static
    // library. c3c is looked for on PATH unless -Dc3c says where.
    const c3c = b.option([]const u8, "c3c", "Path to the C3 compiler (c3c)") orelse "c3c";
    const c3 = b.addSystemCommand(&.{ c3c, "compile-test", "--test-quiet" });
    c3.addFileArg2(b.path(module_dir ++ "/C3/fluxion_import.c3"), .{ .make_absolute = true });
    c3.addFileArg2(b.path(tests_dir ++ "/import_test.c3"), .{ .make_absolute = true });
    // c3c links with the MSVC toolchain on Windows, whose stack probe is
    // __chkstk, not MinGW's ___chkstk_ms: there the library is built for it.
    const c3_static = if (target.result.os.tag == .windows and target.result.abi != .msvc) msvc: {
        var query = target.query;
        query.abi = .msvc;
        break :msvc b.addLibrary(.{ .name = "fluxion_import_static", .linkage = .static, .root_module = cModule(b, b.resolveTargetQuery(query), optimize, cFlags(b, optimize, c_debug, &.{})) });
    } else static;
    c3.addArg("-l");
    c3.addFileArg2(c3_static.getEmittedBin(), .{ .make_absolute = true });
    c3.addArg("--obj-out");
    _ = c3.addOutputDirectoryArg2("c3-obj", .{ .make_absolute = true });
    c3.addArg("-o");
    _ = c3.addOutputFileArg2("fluxion-import-c3-tests", .{ .make_absolute = true });
    // c3c leaves a build/ directory wherever it runs; somewhere that is not
    // the source tree.
    const c3_scratch = b.addWriteFiles();
    _ = c3_scratch.add("README", "c3c working directory");
    c3.setCwd(c3_scratch.getDirectory());
    b.step("test-c3", "Build the static library and run the C3 module's tests against it").dependOn(&c3.step);
}

/// The C core's flags: optimised in a Debug build unless `c_debug`, and `extra`.
fn cFlags(b: *std.Build, optimize: std.lang.Optimize, c_debug: bool, extra: []const []const u8) []const []const u8 {
    const optimised: []const []const u8 = if (optimize == .debug and !c_debug) &c_optimised else &.{};
    return std.mem.concat(b.allocator, []const u8, &.{ &c_flags, optimised, extra }) catch @panic("out of memory");
}

/// The C core, with fluxion-image's compiled in: its API not exported, so
/// a program that loads both has one of each.
fn cModule(b: *std.Build, target: std.Build.ResolvedTarget, optimize: std.lang.Optimize, flags: []const []const u8) *std.Build.Module {
    const m = b.createModule(.{ .target = target, .optimize = optimize, .link_libc = true, .pic = true });
    m.addIncludePath(b.path(module_dir));
    useFoundation(b, m);
    const image = b.dependency("fluxion_image", .{});
    m.addIncludePath(image.path("Code/Foundation/Image"));
    m.addCSourceFiles(.{ .root = b.path(module_dir ++ "/Implementation"), .files = &sources, .flags = flags });
    const image_flags = std.mem.concat(b.allocator, []const u8, &.{ flags, &.{"-UFX_IMPORT_SHARED"} }) catch @panic("out of memory");
    m.addCSourceFile(.{ .file = image.path("Code/Foundation/Image/Implementation/fluxion_image.c"), .flags = image_flags });
    return m;
}

/// The Fluxion Foundation's headers: fluxion_basics.h, which the C header
/// includes, and fluxion_test.h, which the C tests do.
fn useFoundation(b: *std.Build, m: anytype) void {
    const foundation = b.dependency("fluxion_foundation", .{});
    m.addIncludePath(foundation.path("Code/Foundation/Basics"));
    m.addIncludePath(foundation.path("Code/Foundation/Testing"));
}

/// The oldest processor the library runs on, stated so that it does not depend
/// on the building computer's own: x86-64-v3 (AVX2 and FMA), as the games
/// compiled ahead of time are for. `-Dcpu` names another. A computer of another
/// kind builds for itself.
fn oldestProcessor(b: *std.Build) std.Target.Query {
    if (b.graph.host.result.cpu.arch != .x86_64) return .{};
    return .{ .cpu_model = .{ .explicit = &std.Target.x86.cpu.x86_64_v3 } };
}
