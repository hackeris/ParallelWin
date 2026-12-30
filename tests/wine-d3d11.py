#!/usr/bin/env python3
"""Build selected Wine D3D11 conformance tests as Windows executables."""

import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

REV = "d234818bb65b8dd15b5225025cc4f38839543b07"
ARCHIVE_SHA = "9f6fc0a38e2504839e5e23caf0f6add5549b0520066cc1a92cd8d982796497e2"
URL = "https://codeload.github.com/The412Banner/proton-wine/tar.gz/" + REV
OUT = Path(__file__).resolve().parents[1] / "out/wine-d3d11"
ARCHES = ("aarch64", "x86_64", "i386")
GROUPS = {
    "render": ("blend", "independent_blend", "dual_source_blend", "depth_stencil_sampling",
               "sample_c_lz", "instanced_draw", "multiple_render_targets", "multiple_viewports",
               "layered_rendering", "multisample_resolve"),
    "texture": ("texture", "cube_maps", "resource_map", "update_subresource",
                "copy_subresource_region", "texture_compressed_3d", "generate_mips"),
    "compute": ("uav_load", "cs_uav_store", "uav_counters", "clear_image_unordered_access_view",
                "compute_shader_registers", "occlusion_query", "pipeline_statistics_query",
                "timestamp_query"),
    "state": ("scissor", "clear_state", "clear_during_render", "clear_render_target_view_1d",
              "clear_render_target_view_2d", "clear_render_target_view_3d", "clear_depth_stencil_view",
              "clear_buffer_unordered_access_view", "initial_depth_stencil_state"),
    "raster": ("face_culling", "line_antialiasing_blending", "depth_bias", "fractional_viewports",
               "negative_viewports", "early_depth_stencil", "conservative_depth_output", "depth_clip"),
    "msaa": ("alpha_to_coverage", "unbound_multisample_texture", "sample_shading", "sample_mask",
             "standard_pattern", "sample_attached_rtv", "sampleinfo_instruction",
             "check_multisample_quality_levels"),
    "texture_formats": ("texture1d", "initial_texture_data", "copy_subresource_region_1d",
                        "copy_subresource_region_3d", "render_a8", "color_mask", "rtv_depth_slice",
                        "render_target_views", "compressed_format_compatibility",
                        "format_compatibility"),
    "sample": ("null_sampler", "unbind_shader_resource_view", "immediate_constant_buffer",
               "resinfo_instruction", "gather", "gather_c", "filter_minmax"),
    "vertex": ("il_append_aligned", "vertex_id", "fragment_coords", "create_input_layout",
               "input_layout_alignment", "input_assembler", "index_buffer_offset", "primitive_restart",
               "unbound_streams", "vertex_formats"),
    "shader": ("shader_stage_input_output_matching", "shader_interstage_interface",
               "sm4_if_instruction", "sm4_breakc_instruction", "sm4_continuec_instruction",
               "sm4_discard_instruction", "sm5_swapc_instruction", "sm4_ret_instruction",
               "sm5_bufinfo_instruction", "ddy"),
    "geometry": ("geometry_shader", "quad_tessellation", "clip_distance",
                 "combined_clip_and_cull_distances", "stencil_separate"),
    "stream": ("stream_output", "fl10_stream_output_desc", "stream_output_resume",
               "stream_output_components", "stream_output_vs", "so_statistics_query"),
    "uav": ("uav_store_immediate_constant", "ps_cs_uav_binding", "atomic_instructions", "tgsm",
            "dispatch_indirect", "unaligned_raw_buffer_access"),
    "staging": ("staging_buffers", "buffer_srv", "cb_relative_addressing",
                "vs_input_relative_addressing", "constant_buffer_offset", "draw_depth_only",
                "draw_uav_only", "dynamic_map_synchronization"),
    "deferred": ("create_deferred_context", "deferred_context_state", "deferred_context_swap_state",
                 "deferred_context_rendering", "deferred_context_map", "deferred_context_queries"),
    "limits": ("shader_input_registers_limits", "high_resource_count", "uint_shader_instructions",
               "fp_specials", "fl9_draw"),
    "access": ("resource_access", "device_context_state"),
    "presentation": ("swapchain_formats", "swapchain_views", "swapchain_flip", "check_feature_support",
                     "format_support", "logic_op", "user_defined_annotation", "device_removed_reason"),
    "creation": ("create_device", "device_interfaces", "immediate_context", "private_data",
                 "state_refcounting"),
    "storage": ("create_buffer", "create_texture1d", "create_texture2d", "create_texture3d",
                "texture1d_interfaces", "texture2d_interfaces", "texture3d_interfaces"),
    "objects": ("create_blend_state", "create_depthstencil_state", "create_sampler_state",
                "create_rasterizer_state", "create_query", "create_shader"),
    "views": ("create_depthstencil_view", "create_shader_resource_view", "create_rendertarget_view",
              "create_unordered_access_view", "depthstencil_view_interfaces"),
    "interop": ("dxgi_resources", "getdc", "desktop_window", "render_target_device_mismatch"),
    "images": ("stencil_export", "nv12"),
    "sharing": ("shared_resource", "keyed_mutex"),
}
# The rendering driver does not implement a hardware decoder. Keep the
# decoder contract separately runnable, including its original assertions.
VIDEO = {"video": ("h264_decoder",)}


def add_selector(source):
    """Keep Wine's device setup, feature-level choices and test bodies intact."""
    original = source.read_text()
    anchor = "    print_adapter_info();\n\n    queue_test(test_create_device);"
    if original.count(anchor) != 1:
        raise ValueError("Review the D3D11 test dispatcher in this Wine revision")
    body = original[original.index("START_TEST(d3d11)"):]
    calls = re.findall(r"^    ((?:queue_\w+\([^;]*?\)|test_\w+\(\));)", body, re.M)
    selections = []
    names = set()
    for call in calls:
        name, = re.findall(r"\btest_\w+", call)
        if name in names:
            raise ValueError(f"Ambiguous test {name}")
        names.add(name)
        selections.append(f'if (!strcmp(argv[j], "{name}")) {{ {call} }}')
    missing = {"test_" + test for tests in (*GROUPS.values(), *VIDEO.values()) for test in tests} - names
    if missing:
        raise ValueError(f"Unknown test functions {sorted(missing)}")
    code = r'''
    for (i = 2; i < argc; ++i)
    {
        unsigned int j;
        if (strcmp(argv[i], "--select")) continue;
        use_mt = FALSE;
        if (i + 1 == argc) ok(0, "Empty D3D11 selection.\n");
        for (j = i + 1; j < argc; ++j)
        {
            printf("D3D11 BEGIN %s\n", argv[j]);
            fflush(stdout);
            winetest_push_context("%s", argv[j]);
@SELECT@
            else ok(0, "Unknown D3D11 test %s.\n", argv[j]);
            run_queued_tests();
            mt_test_count = 0;
            winetest_pop_context();
            printf("D3D11 END %s\n", argv[j]);
            fflush(stdout);
        }
        return;
    }
'''
    code = code.replace("@SELECT@", "            " + "\n            else ".join(selections))
    source.write_text(original.replace(anchor, anchor.replace("\n\n", "\n" + code + "\n")))


def commands(warp, video=False):
    lines = ["@echo off", "setlocal", 'cd /d "%~dp0"', "set WINETEST_INTERACTIVE=0",
             "set WINETEST_DEBUG=1", "echo WINE_D3D11 > report.txt"]
    for arch in ARCHES:
        for group, names in (VIDEO if video else GROUPS).items():
            tests = " ".join("test_" + name for name in names)
            option = "--warp " if warp else ""
            lines += [f"echo BEGIN {arch} {group} >> report.txt",
                      f"d3d11-{arch}.exe d3d11 {option}--select {tests} >> report.txt 2>&1",
                      "echo END %errorlevel% >> report.txt"]
    lines.append("echo FINISHED >> report.txt")
    return ("\r\n".join(lines) + "\r\n").encode("ascii")


def build(archive, jobs):
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        tmp = Path(temp)
        if not archive:
            archive = tmp / "wine.tar.gz"
            subprocess.run(["curl", "-fsSL", "--retry", "3", "-o", archive, URL], check=True)
        digest = hashlib.sha256()
        with archive.open("rb") as inp:
            for block in iter(lambda: inp.read(1024 * 1024), b""):
                digest.update(block)
        if digest.hexdigest() != ARCHIVE_SHA:
            raise SystemExit("Wine source archive checksum mismatch")
        src = tmp / "src"
        src.mkdir()
        subprocess.run(["tar", "-xf", archive, "-C", src, "--strip-components=1"], check=True)
        add_selector(src / "dlls/d3d11/tests/d3d11.c")
        env = os.environ.copy()
        env.update({arch + "_CC": "clang" for arch in ARCHES})
        subprocess.run(["./autogen.sh"], cwd=src, env=env, check=True)
        subprocess.run([src / "configure", "--enable-archs=" + ",".join(ARCHES),
                        "--without-freetype", "--without-x"], cwd=tmp, env=env, check=True)
        targets = {a: f"dlls/d3d11/tests/{a}-windows/d3d11_test.exe" for a in ARCHES}
        subprocess.run(["make", "-j", str(jobs), *targets.values()], cwd=tmp, env=env, check=True)
        for arch, exe in targets.items():
            shutil.copyfile(tmp / exe, OUT / f"d3d11-{arch}.exe")
        for warp in (True, False):
            (OUT / ("warp.cmd" if warp else "run.cmd")).write_bytes(commands(warp))
            (OUT / ("video-warp.cmd" if warp else "video.cmd")).write_bytes(commands(warp, video=True))


def check(report, warp, video=False):
    lines = iter(line.rstrip() for line in report.read_text(errors="replace").splitlines())
    if next(lines, None) != "WINE_D3D11":
        raise SystemExit("Missing report header")
    failed = False
    for arch in ARCHES:
        count = skips = failures = 0
        device = None
        for group, names in (VIDEO if video else GROUPS).items():
            label = f"{arch} {group}"
            if next(lines, None) != "BEGIN " + label:
                raise SystemExit("Missing " + label)
            markers, summary, adapters = [], [], []
            child_seen = False
            for line in lines:
                if line.startswith("END "):
                    failed |= line != "END 0"
                    break
                if line.startswith("D3D11 "):
                    markers.append(line)
                adapter = re.search(r'Adapter: L".*", ([0-9a-fA-F]+):([0-9a-fA-F]+)\.', line)
                if adapter:
                    adapters.append(tuple(int(n, 16) for n in adapter.groups()))
                if "tests executed" in line:
                    # test_create_device starts a second process to check
                    # swap-chain creation without a window. Require both
                    # results, and only accept the child during that test.
                    if markers[-1:] == ["D3D11 BEGIN test_create_device"]:
                        result = re.search(r"([1-9]\d*) tests executed .*?, 0 failures\), 0 skipped\.", line)
                        if child_seen or not result:
                            raise SystemExit("Unexpected create_device child result in " + label)
                        child_seen = True
                        count += int(result[1])
                        continue
                    if len(markers) != len(names) * 2:
                        raise SystemExit("Premature summary in " + label)
                    summary.append(line)
                if "Test failed:" in line or "Tests skipped:" in line:
                    print(line)
                    failed |= "Test failed:" in line
            else:
                raise SystemExit("Incomplete " + label)
            expected = [f"D3D11 {k} test_{n}" for n in names for k in ("BEGIN", "END")]
            if child_seen != ("create_device" in names):
                raise SystemExit("Missing create_device child result in " + label)
            if markers != expected or len(summary) != 1 or len(adapters) != 1:
                raise SystemExit("Unexpected selection, adapter or summary in " + label)
            if device is None:
                device = adapters[0]
                print(f"{arch} adapter {device[0]:04x}:{device[1]:04x}")
            if adapters[0] != device or (device == (0x1414, 0x008c)) != warp:
                raise SystemExit("Unexpected adapter in " + label + ". Use --warp for software reports.")
            results = re.search(r"(\d+) tests? executed .*?, (\d+) failures?\), (\d+) skipped\.", summary[0])
            if not results or not int(results[1]):
                raise SystemExit("Missing assertion counts in " + label)
            count += int(results[1])
            failures += int(results[2])
            skips += int(results[3])
            print(label, summary[0])
        print(f"{arch} {count} assertions, {failures} failures, {skips} skipped")
        failed |= bool(failures)
    if next(lines, None) != "FINISHED" or any(lines):
        raise SystemExit("Incomplete or concatenated report")
    raise SystemExit(int(failed))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="action", required=True)
    cmd = sub.add_parser("build")
    cmd.add_argument("--archive", type=Path, help="Local copy of " + URL)
    cmd.add_argument("-j", "--jobs", type=int, default=6)
    verify = sub.add_parser("check")
    verify.add_argument("report", type=Path)
    verify.add_argument("--warp", action="store_true", help="Expect the Microsoft software adapter")
    verify.add_argument("--video", action="store_true", help="Check the separate H.264 decoder report")
    args = parser.parse_args()
    if args.action == "build":
        build(args.archive, args.jobs)
    else:
        check(args.report, args.warp, args.video)
