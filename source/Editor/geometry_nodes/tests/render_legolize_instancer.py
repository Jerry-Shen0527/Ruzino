#!/usr/bin/env python3
"""GPU smoke render for the multi-prototype legolize instancer.

Pipeline: create_cube -> legolize (Output Mode 1) -> write_usd, then the
modifier sidecar is composed with the skeleton stage, a camera and a
distant light are added, and the rasterize -> present_color (albedo)
graph renders one frame. The assertion is structural: the instancer
covers a meaningful share of pixels and uses several prototype colors
(the brick palette).

Run from Binaries/Release:

    python ../../source/Editor/geometry_nodes/tests/render_legolize_instancer.py
"""
import math
import os
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent.parent.parent
BIN = ROOT / "Binaries" / "Release"
OUT = BIN / "test_output" / "legolize"
OUT.mkdir(parents=True, exist_ok=True)

sys.path.insert(0, str(BIN))
sys.path.insert(0, str(ROOT / "source" / "Core" / "rznode" / "python"))
os.environ["PXR_USD_WINDOWS_DLL_PATH"] = str(BIN)
os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")
os.add_dll_directory(str(BIN))


def build_scene():
    from ruzino_graph import RuzinoGraph
    import stage_py

    stage_file = OUT / "lego_instancer_smoke.usdc"
    for suffix in ["", "_modifiers"]:
        f = OUT / f"lego_instancer_smoke{suffix}.usdc"
        if f.exists():
            f.unlink()
    stage = stage_py.Stage(str(stage_file))

    g = RuzinoGraph("LegoSmoke")
    g.loadConfiguration(str(BIN / "geometry_nodes.json"))
    cube = g.createNode("create_cube", name="cube")
    lego = g.createNode("legolize", name="lego")
    w = g.createNode("write_usd", name="w")
    g.addEdge(cube, "Geometry", lego, "Mesh")
    g.addEdge(lego, "Geometry", w, "Geometry")
    g.setGlobalParams(stage_py.create_payload_from_stage(stage, "/LegoInst"))
    g.prepare_and_execute({
        (cube, "width"): 4.0, (cube, "height"): 4.0, (cube, "depth"): 4.0,
        (lego, "Resolution"): 20, (lego, "Seed"): 0,
        (lego, "Shell Thickness"): 2, (lego, "Output Mode"): 1,
        (lego, "Studs"): True, (lego, "Stud Gap"): 0.05,
        (w, "Sub Path"): "bricks",
    }, required_node=w)
    brick_count = g.getOutput(lego, "Brick Count")
    assert stage.save()
    return stage_file, brick_count


PALETTE = [
    (0.90, 0.20, 0.20), (0.95, 0.55, 0.15), (0.95, 0.85, 0.25),
    (0.55, 0.80, 0.25), (0.20, 0.70, 0.35), (0.20, 0.75, 0.70),
    (0.25, 0.65, 0.90), (0.30, 0.40, 0.85), (0.55, 0.30, 0.80),
    (0.85, 0.35, 0.70), (0.55, 0.35, 0.25),
]


def compose_with_rig(stage_file: Path) -> Path:
    from pxr import Usd, UsdGeom, UsdLux, UsdShade, Sdf, Gf

    composed = OUT / "lego_instancer_smoke_composed.usda"
    stage = Usd.Stage.CreateInMemory()
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)

    # Layer the modifier (holds the instancer + prototypes) over the
    # skeleton so /LegoInst resolves with real geometry.
    stage.GetRootLayer().subLayerPaths.append(
        str(stage_file).replace(".usdc", "_modifiers.usdc"))
    stage.SetDefaultPrim(stage.DefinePrim("/LegoInst", "Xform"))

    # One UsdPreviewSurface material per brick prototype so the render
    # shows which prototype each instance selected.
    for i, rgb in enumerate(PALETTE):
        mat = UsdShade.Material.Define(stage, f"/Mats/Brick{i}")
        shader = UsdShade.Shader.Define(stage, f"/Mats/Brick{i}/Shader")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(
            Gf.Vec3f(*rgb))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.5)
        mat.CreateSurfaceOutput().ConnectToSource(
            shader.ConnectableAPI(), "surface")
        proto = stage.GetPrimAtPath(f"/LegoInst/bricks/Prototype_{i}")
        if proto and proto.IsA(UsdGeom.Mesh):
            UsdShade.MaterialBindingAPI.Apply(proto).Bind(mat)

    cam = UsdGeom.Camera.Define(stage, "/Camera")
    cam.GetFocalLengthAttr().Set(50.0)
    cam.GetClippingRangeAttr().Set(Gf.Vec2f(0.1, 100.0))
    cam.GetHorizontalApertureAttr().Set(36.0)
    cam.GetVerticalApertureAttr().Set(20.25)
    # Corner beauty shot: above the +x/+z corner looking at the origin,
    # so the stud arrays on the top face read clearly.
    cam.AddTransformOp().Set(Gf.Matrix4d(
        0.894, 0.0, -0.447, 0,
        -0.249, 0.830, -0.498, 0,
        0.371, 0.557, 0.743, 0,
        6, 9, 12, 1))

    # Light from upper-right-front (dirW.Z < 0, see rasterization docs).
    target = Gf.Vec3d(-0.4, -0.5, -0.75).GetNormalized()
    z_axis = Gf.Vec3d(0, 0, 1)
    axis = Gf.Cross(z_axis, target)
    m = Gf.Matrix4d().SetIdentity()
    if axis.GetLength() > 1e-9:
        axis = axis / axis.GetLength()
        angle = math.acos(max(-1.0, min(1.0, Gf.Dot(z_axis, target))))
        m = Gf.Matrix4d().SetRotate(Gf.Rotation(
            axis, math.degrees(angle)))
    light = UsdLux.DistantLight.Define(stage, "/Sun")
    light.GetIntensityAttr().Set(5.0)
    light.GetExposureAttr().Set(0.0)
    light.AddTransformOp().Set(m)

    stage.Export(str(composed))
    return composed


def render(composed: Path, size=512):
    import hd_RUZINO_py as renderer

    hydra = renderer.HydraRenderer(str(composed), size, size)

    node_system = hydra.get_node_system()
    node_system.load_configuration(str(BIN / "render_nodes.json"))
    node_system.init()
    tree = node_system.get_node_tree()
    executor = node_system.get_node_tree_executor()

    raster = tree.add_node("rasterize")
    raster.ui_name = "Rasterize"
    deferred = tree.add_node("deferred_direct_lighting")
    deferred.ui_name = "DeferredLighting"
    present = tree.add_node("present_color")
    present.ui_name = "Present"
    for socket in ["Position", "Texcoords", "DiffuseColor",
                   "MetallicRoughness", "Normal", "MaterialID"]:
        tree.add_link(raster.get_output_socket(socket),
                      deferred.get_input_socket(socket))
    tree.add_link(deferred.get_output_socket("Color"),
                  present.get_input_socket("Color"))
    executor.reset_allocator()
    executor.prepare_tree(tree, present)

    hydra.render()
    data = hydra.get_output_texture()
    return np.array(data, dtype=np.float32).reshape(size, size, 4)


def main():
    stage_file, brick_count = build_scene()
    print(f"[smoke] {brick_count} bricks instanced into {stage_file}")
    composed = compose_with_rig(stage_file)
    img = render(composed)
    out_png = OUT / "lego_instancer_smoke.png"
    try:
        from PIL import Image
        Image.fromarray(
            (np.clip(img, 0, 1) * 255).astype(np.uint8)).save(out_png)
        print(f"[smoke] wrote {out_png}")
    except ImportError:
        pass

    rgb = img[:, :, :3]
    assert np.isfinite(rgb).all(), "NaN/Inf in output"
    lit = rgb.mean(axis=2)
    coverage = float((lit > 0.05).mean())
    print(f"[smoke] coverage {coverage:.3f}, mean {rgb.mean():.4f}")
    # Floor lowered from 0.15: the stud-gap seams intentionally eat a few
    # percent of the frame as black between bricks.
    assert coverage > 0.10, \
        f"instancer barely visible (coverage {coverage:.3f})"
    assert coverage < 0.95, "no depth/background variation — wrong camera?"

    # Several distinct brick-type colors should appear.
    quant = (rgb * 8).astype(np.uint8)
    colors, counts = np.unique(
        quant.reshape(-1, 3), axis=0, return_counts=True)
    significant = int((counts > rgb[:, :, 0].size * 0.002).sum())
    print(f"[smoke] {significant} significant quantized colors")
    assert significant >= 3, \
        f"expected multi-prototype colors, got {significant}"
    print("[smoke] PASS")


if __name__ == "__main__":
    main()
