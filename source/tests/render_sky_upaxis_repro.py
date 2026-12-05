#!/usr/bin/env python3
"""Diagnostic repro: where does the procedural sky's "up" land?

Renders the SAME Hosek-Wilkie sky (noon sun, dome prim at identity) in two
stages that differ ONLY in the declared up-axis:

  * yup — USD default, matches the dome-local +Y-up convention
  * zup — what Ruzino.exe authors on every new stage (stage.cpp SetMetadata Z)

Camera sits at the origin and looks toward +X, tilted slightly up along the
STAGE's up axis, with the stage-up as the camera up vector. If the sky dome
honored the stage up-axis, both frames would show the zenith (deep blue) at
the TOP. Where the blue actually lands tells us which world axis the dome's
zenith really points along.

Run from Binaries/Release:

    python ../../source/tests/render_sky_upaxis_repro.py

Outputs land in Binaries/Release/test_output/sky_upaxis_repro/.
"""
import math
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
BIN = ROOT / "Binaries" / "Release"

sys.path.insert(0, str(BIN))
sys.path.insert(0, str(ROOT / "source" / "Core" / "rznode" / "python"))
sys.path.insert(0, str(ROOT / "source" / "Runtime" / "renderer" / "python"))
os.environ["PXR_USD_WINDOWS_DLL_PATH"] = str(BIN)
os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")
os.add_dll_directory(str(BIN))

from pxr import Usd, UsdGeom, UsdLux, Gf, Sdf


def _build_scene(path, up_axis):
    up = Gf.Vec3d(0, 1, 0) if up_axis == "Y" else Gf.Vec3d(0, 0, 1)
    stage = Usd.Stage.CreateNew(str(path))
    UsdGeom.SetStageUpAxis(stage, up_axis)

    cam = UsdGeom.Camera.Define(stage, "/Camera")
    cam.GetFocalLengthAttr().Set(35.0)
    cam.GetHorizontalApertureAttr().Set(36.0)
    cam.GetVerticalApertureAttr().Set(20.25)
    cam.GetClippingRangeAttr().Set((0.1, 1e5))

    eye = Gf.Vec3d(0.0, 0.0, 0.0)
    target = Gf.Vec3d(1.0, 0.0, 0.0) + up * 0.15
    fwd = target - eye
    fwd.Normalize()
    right = Gf.Cross(fwd, up)
    right.Normalize()
    cam_up = Gf.Cross(right, fwd)
    m = Gf.Matrix4d()
    m.SetIdentity()
    m.SetRow(0, Gf.Vec4d(right[0], right[1], right[2], 0.0))
    m.SetRow(1, Gf.Vec4d(cam_up[0], cam_up[1], cam_up[2], 0.0))
    m.SetRow(2, Gf.Vec4d(-fwd[0], -fwd[1], -fwd[2], 0.0))
    m.SetRow(3, Gf.Vec4d(eye[0], eye[1], eye[2], 1.0))
    UsdGeom.Xformable(cam).AddTransformOp().Set(m)

    elev = math.radians(60.0)
    sd = Gf.Vec3f(0.5, math.sin(elev), 0.5)
    dome = UsdLux.DomeLight.Define(stage, "/HosekSky")
    dome.CreateIntensityAttr().Set(1.0)
    dome.GetPrim().CreateAttribute(
        "inputs:shader_path", Sdf.ValueTypeNames.String).Set(
        "callables/eval_dome_light_hosek_wilkie.slang")
    dome.GetPrim().CreateAttribute(
        "inputs:turbidity", Sdf.ValueTypeNames.Float).Set(3.0)
    dome.GetPrim().CreateAttribute(
        "inputs:groundAlbedo", Sdf.ValueTypeNames.Float).Set(0.3)
    dome.GetPrim().CreateAttribute(
        "inputs:sunDirection", Sdf.ValueTypeNames.Float3).Set(sd)

    stage.GetRootLayer().Save()
    return path


def _build_render_graph(hydra, samples):
    import nodes_core_py as core

    node_system = hydra.get_node_system()
    node_system.load_configuration(str(BIN / "render_nodes.json"))
    node_system.init()

    tree = node_system.get_node_tree()
    executor = node_system.get_node_tree_executor()

    rng = tree.add_node("rng_texture")
    ray_gen = tree.add_node("node_render_ray_generation")
    path_trace = tree.add_node("path_tracing")
    accumulate = tree.add_node("accumulate")
    rng_buffer = tree.add_node("rng_buffer")
    lpm = tree.add_node("lpm")
    present = tree.add_node("present_color")

    tree.add_link(rng.get_output_socket("Random Number"),
                  ray_gen.get_input_socket("random seeds"))
    tree.add_link(ray_gen.get_output_socket("Pixel Target"),
                  path_trace.get_input_socket("Pixel Target"))
    tree.add_link(ray_gen.get_output_socket("Rays"),
                  path_trace.get_input_socket("Rays"))
    tree.add_link(rng_buffer.get_output_socket("Random Number"),
                  path_trace.get_input_socket("Random Seeds"))
    tree.add_link(path_trace.get_output_socket("Output"),
                  accumulate.get_input_socket("Texture"))
    tree.add_link(accumulate.get_output_socket("Accumulated"),
                  lpm.get_input_socket("Input Color"))
    tree.add_link(lpm.get_output_socket("Output Color"),
                  present.get_input_socket("Color"))

    vec_params = {(lpm, "Crosstalk"): [0.471, 0.49, 0.504]}
    for (node, sn), val in vec_params.items():
        node.get_input_socket(sn).set_default_value(val)

    executor.reset_allocator()
    executor.prepare_tree(tree, present)

    scalar_params = {
        (ray_gen, "Aperture"): 0.0,
        (ray_gen, "Focus Distance"): 2.0,
        (ray_gen, "Scatter Rays"): False,
        (accumulate, "Max Samples"): samples,
        (lpm, "HDR Max"): 1.5,
        (lpm, "LPM Exposure"): 1.5,
        (lpm, "Contrast"): 1.0,
        (lpm, "Shoulder"): 1.0,
        (lpm, "Shoulder Contrast"): 1.0,
        (lpm, "Soft Gap"): 0.0,
        (lpm, "Color Space"): 0,
        (lpm, "Display Mode"): 0,
        (lpm, "Display Max Luminance"): 1000.0,
        (lpm, "Display Min Luminance"): 0.0,
    }
    for (node, sn), val in scalar_params.items():
        socket = node.get_input_socket(sn)
        meta = core.to_meta_any(val)
        executor.sync_node_from_external_storage(socket, meta)


def _region_means(rgb):
    h, w = rgb.shape[:2]
    out = {}
    out["top"] = float(rgb[: h // 2].mean())
    out["bottom"] = float(rgb[h // 2:].mean())
    out["left"] = float(rgb[:, : w // 2].mean())
    out["right"] = float(rgb[:, w // 2:].mean())
    # Blue-ness (b - luminance) per half: the zenith is the bluest region.
    b = rgb[:, :, 2]
    lum = rgb.mean(axis=2)
    out["top_blue"] = float((b - lum)[: h // 2].mean())
    out["bot_blue"] = float((b - lum)[h // 2:].mean())
    out["left_blue"] = float((b - lum)[:, : w // 2].mean())
    out["right_blue"] = float((b - lum)[:, w // 2:].mean())
    return out


def main():
    import numpy as np
    import hd_RUZINO_py as renderer

    out_dir = BIN / "test_output" / "sky_upaxis_repro"
    out_dir.mkdir(parents=True, exist_ok=True)

    WIDTH, HEIGHT, SPP = 320, 240, 32

    for up_axis in ("Y", "Z"):
        scene = out_dir / f"sky_{up_axis}up.usda"
        if scene.exists():
            scene.unlink()
        _build_scene(scene, up_axis)

        hydra = renderer.HydraRenderer(str(scene), WIDTH, HEIGHT)
        _build_render_graph(hydra, SPP)
        for _ in range(SPP):
            hydra.render()
        tex = hydra.get_output_texture()
        img = np.array(tex, dtype=np.float32).reshape(HEIGHT, WIDTH, 4)
        img = np.flipud(img)
        rgb = np.clip(img[:, :, :3], 0, 1)

        try:
            from PIL import Image
            Image.fromarray((rgb * 255).astype(np.uint8)).save(
                out_dir / f"sky_{up_axis}up.png")
        except ImportError:
            pass

        stats = _region_means(rgb)
        print(f"[{up_axis}-up stage]")
        for k, v in stats.items():
            print(f"  {k:11s} = {v:+.4f}")

    print(f"\nDone. PNGs in {out_dir}")


if __name__ == "__main__":
    main()
