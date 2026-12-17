"""Render animated USD weather. Run from Binaries/Release with Python 3.13."""
import argparse
from pathlib import Path
import subprocess
import time

import numpy as np
from PIL import Image

from render_clouds import BIN, _build_render_graph, _build_scene, _locate_render_cfg, _look_at
from ruzino_weather import add_weather_pass, animate_cloud
from pxr import Usd, UsdGeom, UsdVol
import hd_RUZINO_py as hd
import nodes_core_py as core


def make_scene(case, duration, speed, pan):
    stage = _build_scene(case)
    stage.SetStartTimeCode(0)
    stage.SetEndTimeCode(duration)
    stage.SetTimeCodesPerSecond(1)
    if case in ("boardwalk", "boardwalk_low"):
        from weather_boardwalk import boardwalk
        return boardwalk(stage, duration, speed, low=case == "boardwalk_low")
    if case == "rain":
        from weather_forest import rain_forest
        return rain_forest(stage, duration, speed)
    animate_cloud(stage.GetPrimAtPath("/CloudLayer"), start=0, end=duration,
                  seconds=duration * speed)
    if pan:
        # Use quaternion interpolation between shots, keeping the view rigid.
        camera = UsdGeom.Xformable(stage.GetPrimAtPath("/Camera"))
        start = camera.GetLocalTransformation()
        end = _look_at((-75, 245, 3200), (35, 1280, 0))
        camera.ClearXformOpOrder()
        camera.GetPrim().RemoveProperty("xformOp:transform")
        translate = camera.AddTranslateOp()
        orient = camera.AddOrientOp(UsdGeom.XformOp.PrecisionDouble)
        for t, pose in ((0, start), (duration, end)):
            translate.Set(pose.ExtractTranslation(), t)
            orient.Set(pose.ExtractRotationQuat(), t)
    return stage


def preview_graph(renderer, *, steps=80, diagnostics=False, raster=False,
                  layer="", history=0.90, air=0.00006, skip=True):
    system = renderer.get_node_system()
    system.load_configuration(str(_locate_render_cfg()))
    system.init()
    tree = system.get_node_tree()
    executor = system.get_node_tree_executor()
    inputs = {}
    if raster:
        gbuffer = tree.add_node("rasterize")
        lighting = tree.add_node("deferred_direct_lighting")
        for name in ("Position", "Texcoords", "DiffuseColor", "MetallicRoughness",
                     "Normal", "MaterialID"):
            tree.add_link(gbuffer.get_output_socket(name), lighting.get_input_socket(name))
        inputs = dict(color=lighting.get_output_socket("Color"),
                      position=gbuffer.get_output_socket("Position"))
    node = add_weather_pass(tree, **inputs)
    settings = [(node, {"Steps": steps, "History": history, "Air Density": air,
                        "Empty Space Skipping": skip, "Layer": layer})]
    if diagnostics:
        output = node.get_output_socket("Diagnostics")
    else:
        lpm = tree.add_node("lpm")
        tree.add_link(node.get_output_socket("Color"), lpm.get_input_socket("Input Color"))
        lpm.get_input_socket("Crosstalk").set_default_value([0.471, 0.49, 0.504])
        settings.append((lpm, {"HDR Max": 2.0, "LPM Exposure": 2.0, "Contrast": 1.0,
                               "Shoulder": 1.0, "Shoulder Contrast": 1.0, "Soft Gap": 0.0,
                               "Color Space": 0, "Display Mode": 0,
                               "Display Max Luminance": 1000.0, "Display Min Luminance": 0.0}))
        output = lpm.get_output_socket("Output Color")
    present = tree.add_node("present_color")
    tree.add_link(output, present.get_input_socket("Color"))
    executor.reset_allocator()
    executor.prepare_tree(tree, present)
    for target, values in settings:
        for name, value in values.items():
            executor.sync_node_from_external_storage(
                target.get_input_socket(name), core.to_meta_any(value))
    return node


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", choices=("cumulus", "sunset", "daylight", "rain",
                                         "boardwalk", "boardwalk_low"), nargs="?",
                        default="cumulus")
    parser.add_argument("--scene", type=Path, help="read an existing USD instead of a preset")
    parser.add_argument("--trace", action="store_true", help="use DXR path tracing with fresh accumulation per frame")
    parser.add_argument("--stochastic-clouds", action="store_true",
                        help="with --trace, sample free flights and scattering directions in clouds")
    parser.add_argument("--raster", action="store_true", help="render opaque geometry too")
    parser.add_argument("--layer", default="", help="cloud volume prim path")
    parser.add_argument("--width", type=int, default=640)
    parser.add_argument("--frames", type=int, help="default: scene duration or 120; 1 for a PNG")
    parser.add_argument("--fps", type=int, default=24)
    parser.add_argument("--steps", type=int, default=96)
    parser.add_argument("--samples", type=int, help="preview updates or DXR samples per frame")
    parser.add_argument("--checkpoints", action="store_true",
                        help="also save power-of-two SPP images of the first traced frame")
    parser.add_argument("--speed", type=float, help="weather seconds per second")
    parser.add_argument("--locked", action="store_true", help="keep camera still")
    parser.add_argument("--out", type=Path, default=BIN / "test_output" / "weather_demo")
    args = parser.parse_args()
    if args.samples is None:
        args.samples = 16 if args.trace else 2
    if args.trace and (args.layer or args.raster):
        parser.error("--trace includes all visible layers and geometry. Omit --layer and --raster")
    if args.stochastic_clouds and not args.trace:
        parser.error("--stochastic-clouds requires --trace")
    if args.checkpoints and not args.trace:
        parser.error("--checkpoints requires --trace")
    if args.trace and args.frames is None:
        args.frames = 1
    if args.scene:
        scene = Usd.Stage.Open(str(args.scene.resolve()))
        if args.frames is None:
            duration = (scene.GetEndTimeCode() - scene.GetStartTimeCode()) / scene.GetTimeCodesPerSecond()
            args.frames = max(1, round(duration * args.fps))
    elif args.frames is None:
        args.frames = 120
    if args.width < 32 or args.width % 2 or min(args.frames, args.samples, args.fps) < 1:
        parser.error("Use an even width >=32 and positive frames, samples and fps")
    if not 8 <= args.steps <= 192:
        parser.error("Steps must be in [8, 192]")
    w, h = args.width, 2 * round(args.width * 9 / 32)
    args.out.mkdir(parents=True, exist_ok=True)
    suffix = "_preview" if args.scene else ""
    if args.trace:
        suffix = "_dxr_scatter" if args.stochastic_clouds else "_dxr"
    base = args.out / ((args.scene.stem if args.scene else args.case) + suffix)
    if not args.scene:
        ground_scene = args.case in ("rain", "boardwalk", "boardwalk_low")
        if args.speed is None:
            args.speed = 1 if ground_scene else 6
        args.raster |= ground_scene
        scene = make_scene(args.case, args.frames / args.fps, args.speed, not args.locked)
    if args.stochastic_clouds:
        # The renderer opens the same root layer. Do not save an input USD.
        for prim in scene.Traverse():
            if prim.IsA(UsdVol.Volume):
                kind = prim.GetAttribute("primvars:volumeType")
                if kind and kind.Get() == "cloud":
                    kind.Set("cloud_unbiased")
    if not args.scene:
        scene.GetRootLayer().Export(str(base.with_suffix(".usdc" if args.raster else ".usda")))
    renderer = hd.HydraRenderer(scene.GetRootLayer().identifier, w, h)
    first = scene.GetStartTimeCode()
    if args.trace:
        camera = next(UsdGeom.Camera(p) for p in scene.Traverse() if p.IsA(UsdGeom.Camera))
        f_stop = camera.GetFStopAttr().Get(first)
        focus = camera.GetFocusDistanceAttr().Get(first)
        # USD lens lengths are tenths of a scene unit, focus is in scene units.
        diameter = (0.1 * camera.GetFocalLengthAttr().Get(first) / f_stop
                    if f_stop > 0 and focus > 0 else 0.0)
        _build_render_graph(renderer, args.samples, aperture=diameter,
                            focus_distance=focus if diameter else 2.0)
    else:
        preview_graph(renderer, steps=args.steps, raster=args.raster, layer=args.layer)
    stride = scene.GetTimeCodesPerSecond() / args.fps
    if not args.trace:
        for _ in range(12):
            renderer.render(first)
    encoder = None
    if args.frames > 1:
        encoder = subprocess.Popen([
            "ffmpeg", "-loglevel", "error", "-y", "-f", "rawvideo", "-pixel_format",
            "rgb24", "-video_size", f"{w}x{h}", "-framerate", str(args.fps), "-i", "-",
            "-an", "-c:v", "libx264", "-crf", "15", "-pix_fmt", "yuv420p",
            "-movflags", "+faststart", str(base) + ".mp4"], stdin=subprocess.PIPE)
    start = time.perf_counter()
    def read_frame():
        rgba = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        if args.trace:
            rgba = rgba[::-1]
        if not np.isfinite(rgba).all():
            raise ArithmeticError("Non-finite render output")
        return np.rint(255 * np.clip(rgba[:, :, :3], 0, 1)).astype(np.uint8)

    try:
        for i in range(args.frames):
            if args.trace:
                renderer.reset_accumulation()
            for spp in range(1, args.samples + 1):
                renderer.render(first + i * stride)
                if (args.checkpoints and i == 0 and 16 <= spp < args.samples
                        and (spp & (spp - 1)) == 0):
                    path = args.out / f"{base.name}_{spp:05d}spp.png"
                    Image.fromarray(read_frame()).save(path)
                    print(f"{spp} spp in {time.perf_counter() - start:.2f}s", flush=True)
                if args.trace:
                    time.sleep(0.015)
            rgb = read_frame()
            if i in (0, args.frames // 2, args.frames - 1):
                Image.fromarray(rgb).save(args.out / f"{base.name}_{i:04}.png")
            if encoder:
                encoder.stdin.write(rgb.tobytes())
            time.sleep(0.01)
    finally:
        if encoder:
            encoder.stdin.close()
            if encoder.wait():
                raise RuntimeError("ffmpeg failed")
    print(f"{base}: {args.frames} frames in {time.perf_counter() - start:.2f}s")


if __name__ == "__main__":
    main()
