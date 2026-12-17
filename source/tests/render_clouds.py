#!/usr/bin/env python3
"""Render procedural clouds in memory from Binaries/Release.

    python ../../source/tests/render_clouds.py daylight
    python ../../source/tests/render_clouds.py sunset --export

CLOUD_RES, CLOUD_HEIGHT, CLOUD_SPP and CLOUD_FRAME_SLEEP control cost.
Without a case, render sunny and overcast on the same stage.
"""
import os
import sys
import math
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
BIN = ROOT / "Binaries" / os.getenv("RZ_BUILD_TYPE", "Release")

sys.path.insert(0, str(BIN))
sys.path.insert(0, str(ROOT / "source" / "Core" / "rznode" / "python"))
sys.path.insert(0, str(ROOT / "source" / "Runtime" / "renderer" / "python"))
os.environ["PXR_USD_WINDOWS_DLL_PATH"] = str(BIN)
os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")
if os.name == "nt":
    _dll_dir = os.add_dll_directory(str(BIN))


def _locate_render_cfg():
    primary = BIN / "render_nodes.json"
    return primary if primary.exists() else (
        ROOT / "Assets" / "Hd_RUZINO_RendererPlugin" / "render_nodes_save.json")


from pxr import Usd, UsdGeom, UsdLux, UsdShade, UsdVol, Sdf, Gf


def _look_at(eye, target, up_world=(0.0, 1.0, 0.0)):
    eye = Gf.Vec3d(*eye); target = Gf.Vec3d(*target); up_world = Gf.Vec3d(*up_world)
    fwd = target - eye; fwd.Normalize()
    right = Gf.Cross(fwd, up_world); right.Normalize()
    up = Gf.Cross(right, fwd)
    m = Gf.Matrix4d(); m.SetIdentity()
    m.SetRow(0, Gf.Vec4d(right[0], right[1], right[2], 0.0))
    m.SetRow(1, Gf.Vec4d(up[0], up[1], up[2], 0.0))
    m.SetRow(2, Gf.Vec4d(-fwd[0], -fwd[1], -fwd[2], 0.0))
    m.SetRow(3, Gf.Vec4d(eye[0], eye[1], eye[2], 1.0))
    return m


def _ground(stage, half):
    plane = UsdGeom.Mesh.Define(stage, "/Ground")
    DIV = 10
    step = (2.0 * half) / DIV
    pts = []
    idx = []
    for iz in range(DIV + 1):
        for ix in range(DIV + 1):
            pts.append((ix * step - half, 0.0, iz * step - half))
    for iz in range(DIV):
        for ix in range(DIV):
            base = iz * (DIV + 1) + ix
            idx.append(base)
            idx.append(base + 1)
            idx.append(base + (DIV + 1) + 1)
            idx.append(base + (DIV + 1))
    plane.CreatePointsAttr().Set(pts)
    plane.CreateFaceVertexCountsAttr().Set([4] * (DIV * DIV))
    plane.CreateFaceVertexIndicesAttr().Set(idx)
    plane.CreateNormalsAttr().Set([(0, 1, 0)] * len(pts))
    plane.SetNormalsInterpolation("vertex")

    # Procedural checkerboard material (shader-path EVAL callable). The
    # attribute is config:shader_path on the MATERIAL prim — the renderer
    # reads it out of the Hydra material-network config dict (NOT inputs:,
    # which is the dome-light convention) and bypasses MaterialX generation
    # entirely, compiling eval_checkerboard_ground.slang directly.
    ground_mat = UsdShade.Material.Define(stage, "/GroundChecker")
    ground_mat.GetPrim().CreateAttribute(
        "config:shader_path", Sdf.ValueTypeNames.String).Set(
        "callables/checkerboard_ground.slang")
    # A surface output terminal is required for Hydra to treat this as a
    # bound-able material; the network is bypassed when shader_path is valid.
    surface_out = ground_mat.CreateSurfaceOutput()
    dummy = UsdShade.Shader.Define(stage, "/GroundChecker/PreviewSurface")
    dummy.CreateIdAttr("UsdPreviewSurface")
    dummy.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
        Gf.Vec3f(0.5, 0.5, 0.5))
    surface_out.ConnectToSource(dummy.ConnectableAPI(),
                                "surface", UsdShade.AttributeType.Output)
    plane.GetPrim().ApplyAPI("MaterialBindingAPI")
    UsdShade.MaterialBindingAPI(plane).Bind(ground_mat)


def _set_weather(stage, case):
    # Update authored values in place so Hydra sees only property changes.
    dusk = case == "sunset"
    elev = math.radians({"overcast": 40, "sunset": 19, "closeup": 45}.get(case, 55))
    sd = Gf.Vec3f(math.cos(elev), math.sin(elev), -1.15 if dusk else 0.3)
    sd.Normalize()
    rotation = Gf.Rotation(Gf.Vec3d.ZAxis(), Gf.Vec3d(sd))
    stage.GetAttributeAtPath("/Sun.xformOp:transform").Set(Gf.Matrix4d().SetRotate(rotation))
    stage.GetAttributeAtPath("/Sky.inputs:sunDirection").Set(sd)
    # Coverage is a threshold. Lower values give more cloud.
    threshold = {"overcast": 0.08, "closeup": 0.15,
                 "sunset": 0.23, "cumulus": 0.22}.get(case, 0.20)
    density = {"overcast": 0.05, "closeup": 0.2}.get(case, 0.06)
    stage.GetAttributeAtPath("/CloudLayer.primvars:coverage").Set(threshold)
    stage.GetAttributeAtPath("/CloudLayer.primvars:densityScale").Set(density)


def _build_scene(case="daylight", *, unbiased=False):
    """Author one anonymous root layer. The renderer opens the same layer."""
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)
    close = case == "closeup"
    dusk = case == "sunset"
    if case in ("sunny", "overcast", "closeup"):
        _ground(stage, 20000)

    cam = UsdGeom.Camera.Define(stage, "/Camera")
    cam.GetFocalLengthAttr().Set(35.0)
    cam.GetHorizontalApertureAttr().Set(36.0)
    cam.GetVerticalApertureAttr().Set(20.25)
    cam.GetClippingRangeAttr().Set((0.1, 1e5))
    eye, target = (0, 790, 2300), (0, 1550, 0)
    if case in ("sunny", "overcast"):
        eye, target = (0, 200, 1200), (0, 450, 0)
    elif case == "study":
        target = (0, 1260, 0)
    elif close:
        eye, target = (0, 4, 110), (0, 23, 0)
    elif case in ("cumulus", "sunset"):
        eye, target = (0, 220, 3200), (200, 1190, 0)
    cam.AddTransformOp().Set(_look_at(eye, target))

    dome = UsdLux.DomeLight.Define(stage, "/Sky")
    dome.CreateIntensityAttr().Set(0.82 if dusk else 1.0)
    dome.GetPrim().CreateAttribute(
        "inputs:shader_path", Sdf.ValueTypeNames.String).Set(
        "callables/eval_dome_light_hosek_wilkie.slang")
    dome.GetPrim().CreateAttribute("inputs:turbidity", Sdf.ValueTypeNames.Float).Set(
        3.2 if dusk else 3.0)
    dome.GetPrim().CreateAttribute("inputs:groundAlbedo", Sdf.ValueTypeNames.Float).Set(0.3)
    dome.GetPrim().CreateAttribute("inputs:sunDirection", Sdf.ValueTypeNames.Float3)

    sun = UsdLux.DistantLight.Define(stage, "/Sun")
    sun.CreateIntensityAttr().Set(2.5 if close else 2.0)
    sun.CreateAngleAttr().Set(0.53)
    if dusk:
        sun.CreateColorAttr().Set(Gf.Vec3f(1.0, 0.57, 0.28))
    sun.AddTransformOp()

    vol = UsdVol.Volume.Define(stage, "/CloudLayer")
    pv = UsdGeom.PrimvarsAPI(vol)
    pv.CreatePrimvar("volumeType", Sdf.ValueTypeNames.Token).Set(
        "cloud_unbiased" if unbiased else "cloud")
    lo, hi = (-5000, 1000, -5000), (5000, 2500, 5000)
    freq = (10, 3, 10)
    if close:
        lo, hi, freq = (-40, 5, -40), (40, 45, 40), (3, 2, 3)
    detail = freq
    if case in ("cumulus", "sunset"):
        freq, detail = (11, 2, 11), (24, 4, 24)
    for key, value in {"boundsMin": lo, "boundsMax": hi,
                       "noiseFreq": freq, "worleyFreq": detail}.items():
        pv.CreatePrimvar(key, Sdf.ValueTypeNames.Float3).Set(Gf.Vec3f(*value))
    pv.CreatePrimvar("coverage", Sdf.ValueTypeNames.Float)
    pv.CreatePrimvar("densityScale", Sdf.ValueTypeNames.Float)
    scalars = {
        "phaseG": 0.7, "layerTop": 1.0, "layerBottom": 0.0,
        "detailErosion": 0.8 if close else 0.6,
    }
    for key, value in scalars.items():
        pv.CreatePrimvar(key, Sdf.ValueTypeNames.Float).Set(value)
    _set_weather(stage, case)
    return stage


def _build_render_graph(hydra, samples, hdr_max=2.0, *, aperture=0.0, focus_distance=2.0):
    import nodes_core_py as core
    node_system = hydra.get_node_system()
    node_system.load_configuration(str(_locate_render_cfg()))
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
    # NOTE: no gamma_correction node here. LPM already applies the display
    # gamma (color^(1/2.2)) in LDR mode (Display Mode=0), so chaining a
    # second gamma_correction would apply gamma twice and wash the image out.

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
        (ray_gen, "Aperture"): aperture, (ray_gen, "Focus Distance"): focus_distance,
        (ray_gen, "Scatter Rays"): False,
        (accumulate, "Max Samples"): samples,
        (lpm, "HDR Max"): hdr_max, (lpm, "LPM Exposure"): 2.0,
        (lpm, "Contrast"): 1.0, (lpm, "Shoulder"): 1.0,
        (lpm, "Shoulder Contrast"): 1.0, (lpm, "Soft Gap"): 0.0,
        (lpm, "Color Space"): 0, (lpm, "Display Mode"): 0,
        (lpm, "Display Max Luminance"): 1000.0, (lpm, "Display Min Luminance"): 0.0,
    }
    for (node, sn), val in scalar_params.items():
        socket = node.get_input_socket(sn)
        executor.sync_node_from_external_storage(socket, core.to_meta_any(val))
    for (node, sn), val in vec_params.items():
        node.get_input_socket(sn).set_default_value(val)


def main(*, unbiased=False, default_cases=("sunny", "overcast")):
    import argparse
    import numpy as np
    from PIL import Image
    import hd_RUZINO_py as renderer

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", nargs="?", choices=(
        "cumulus", "daylight", "sunset", "study", "sunny", "overcast", "closeup"))
    parser.add_argument("--export", action="store_true", help="also write the USDA scene")
    args = parser.parse_args()
    cases = (args.case,) if args.case else default_cases
    width = int(os.getenv("CLOUD_RES", "640"))
    height = int(os.getenv("CLOUD_HEIGHT", str(round(width * 9 / 16))))
    samples = int(os.getenv("CLOUD_SPP", "64" if unbiased else "24"))
    pause = float(os.getenv("CLOUD_FRAME_SLEEP", "0.015"))
    if min(width, height, samples) < 1 or pause < 0:
        parser.error("Resolution and sample count must be positive and pause nonnegative")

    folder = "cloud_unbiased" if unbiased else "clouds"
    out = BIN / "test_output" / folder
    out.mkdir(parents=True, exist_ok=True)
    # The default pair shares its camera, lights and volume topology.
    # Reuse the renderer and graph, updating just the weather parameters.
    stage = _build_scene(cases[0], unbiased=unbiased)
    layer = stage.GetRootLayer()
    hydra = renderer.HydraRenderer(layer.identifier, width, height)
    _build_render_graph(hydra, samples, hdr_max=4.0 if cases[0] == "closeup" else 2.0)
    for i, case in enumerate(cases):
        if i:
            _set_weather(stage, case)
            hydra.reset_accumulation()
        name = "closeup" if case == "closeup" else f"cloud_{'unbiased_' if unbiased else ''}{case}"
        if args.export:
            layer.Export(str(out / f"{name}.usda"))
        for _ in range(samples):
            hydra.render()
            if pause:
                time.sleep(pause)
        img = np.asarray(hydra.get_output_texture(), dtype=np.float32).reshape(height, width, 4)
        if not np.isfinite(img).all():
            raise ValueError(f"{case} contains NaN/Inf")
        rgb = np.clip(img[::-1, :, :3], 0, 1)
        path = out / f"{name}.png"
        Image.fromarray((rgb * 255).astype(np.uint8)).save(path)
        print(f"{path} ({width}x{height}, {samples} spp, mean={rgb.mean():.4f})")


if __name__ == "__main__":
    main()
