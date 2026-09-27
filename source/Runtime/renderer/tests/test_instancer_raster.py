#!/usr/bin/env python3
"""Regression tests for multi-prototype PointInstancer rasterization.

Guards three bugs found with the legolize instancer scene (2026-09-25/26):

1. AB-BA deadlock between execution_launch_mutex and the DeviceMemoryPool
   State::mutex when concurrent Hydra mesh syncs grow the instance pool
   while GPUSceneAssember::fill_instances held the launch lock (the render
   hung forever).
2. fill_instances' compute shader indexed the per-prototype primvar
   buffers with the instancer-wide instance index, walking off the
   batch-sized uploads (transforms corrupted, instances collapsed onto
   one spot). Fixed by gathering translations/rotations/scales/
   instanceTransforms densely in ComputeInstanceTransforms.
3. D3D12 does not add StartInstanceLocation to SV_InstanceID, so the
   rasterize node's multi-draw ExecuteIndirect addressed every draw from
   slot 0 (only the first prototype's brick rendered, N times). Fixed by
   bumping a g_InstanceBase constant between per-draw indirect draws.

A regression shows up as either a hang (suite timeout kills the test) or
one prototype's color missing from the rendered frame.
"""

import os
import sys
from pathlib import Path

import numpy as np
import pytest


def _prepare_env():
    script_dir = Path(__file__).parent.resolve()
    workspace_root = script_dir.parent.parent.parent.parent
    # Honor RZ_BUILD_TYPE like the sibling renderer tests (conftest chdirs
    # to Binaries/<type>); fall back to Release when that dir is absent.
    build_type = os.environ.get("RZ_BUILD_TYPE", "Release")
    binary_dir = workspace_root / "Binaries" / build_type
    if not binary_dir.exists():
        binary_dir = workspace_root / "Binaries" / "Release"

    os.environ.setdefault("PXR_USD_WINDOWS_DLL_PATH", str(binary_dir))
    mtlx_stdlib = binary_dir / "libraries"
    if mtlx_stdlib.exists():
        os.environ.setdefault(
            "PXR_MTLX_STDLIB_SEARCH_PATHS", str(mtlx_stdlib))
    os.environ["PATH"] = (
        str(binary_dir) + os.pathsep + os.environ.get("PATH", ""))
    if hasattr(os, "add_dll_directory"):
        try:
            os.add_dll_directory(str(binary_dir))
        except Exception:
            pass
    if str(binary_dir) not in sys.path:
        sys.path.insert(0, str(binary_dir))

    return workspace_root, binary_dir


BINARY_DIR = _prepare_env()[1]
OUT_DIR = BINARY_DIR / "test_output" / "instancer_raster"


def _write_two_prototype_scene(stage_file: Path):
    """One PointInstancer, two prototypes (blue cube, red sphere), three
    instances each, one UsdPreviewSurface material per prototype."""
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

    stage = Usd.Stage.CreateNew(str(stage_file))
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    UsdGeom.SetStageMetersPerUnit(stage, 1.0)

    inst = UsdGeom.PointInstancer.Define(stage, "/Inst")
    cube = UsdGeom.Cube.Define(stage, "/Inst/Proto_Cube")
    cube.GetSizeAttr().Set(1.0)
    sphere = UsdGeom.Sphere.Define(stage, "/Inst/Proto_Sphere")
    sphere.GetRadiusAttr().Set(0.6)

    for name, rgb, proto in [
        ("Blue", (0.1, 0.2, 0.9), cube),
        ("Red", (0.9, 0.1, 0.1), sphere),
    ]:
        mat = UsdShade.Material.Define(stage, f"/Mats/{name}")
        shader = UsdShade.Shader.Define(stage, f"/Mats/{name}/Shader")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput(
            "diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*rgb))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.5)
        mat.CreateSurfaceOutput().ConnectToSource(
            shader.ConnectableAPI(), "surface")
        UsdShade.MaterialBindingAPI.Apply(proto.GetPrim()).Bind(mat)

    inst.GetPrototypesRel().SetTargets(
        [cube.GetPath(), sphere.GetPath()])
    inst.GetProtoIndicesAttr().Set([0, 1, 0, 1, 0, 1])
    inst.GetPositionsAttr().Set([
        Gf.Vec3f(-1.2, 0.6, 0.0),
        Gf.Vec3f(-1.2, 0.6, 0.0),
        Gf.Vec3f(1.2, 0.6, 0.0),
        Gf.Vec3f(1.2, 0.6, 0.0),
        Gf.Vec3f(0.0, 0.6, -1.2),
        Gf.Vec3f(0.0, 0.6, -1.2),
    ])

    cam = UsdGeom.Camera.Define(stage, "/Camera")
    cam.GetFocalLengthAttr().Set(50.0)
    cam.GetHorizontalApertureAttr().Set(36.0)
    cam.GetVerticalApertureAttr().Set(20.25)
    cam.AddTransformOp().Set(Gf.Matrix4d(
        1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0.5, 7, 1))
    light = UsdLux.DistantLight.Define(stage, "/Sun")
    light.GetIntensityAttr().Set(3.0)
    stage.SetDefaultPrim(stage.GetPrimAtPath("/Inst"))
    stage.Export(str(stage_file))


def _render_rgb(stage_file: Path, size=128) -> np.ndarray:
    try:
        import hd_RUZINO_py as renderer
    except ImportError as exc:
        pytest.skip(f"hd_RUZINO_py not importable from {BINARY_DIR}: {exc}")

    hydra = renderer.HydraRenderer(str(stage_file), size, size)
    try:
        node_system = hydra.get_node_system()
        node_system.load_configuration(str(BINARY_DIR / "render_nodes.json"))
        node_system.init()
        tree = node_system.get_node_tree()
        executor = node_system.get_node_tree_executor()
        raster = tree.add_node("rasterize")
        present = tree.add_node("present_color")
        tree.add_link(
            raster.get_output_socket("DiffuseColor"),
            present.get_input_socket("Color"))
        executor.reset_allocator()
        executor.prepare_tree(tree, present)
        hydra.render()
        data = hydra.get_output_texture()
    finally:
        hydra.stop()
    return np.array(data, dtype=np.float32).reshape(size, size, 4)


def test_two_prototype_instancer_renders_both_materials():
    """Both prototypes' materials must appear, and the render must not
    hang. Before the fixes this rendered one blue rectangle (deadlock or
    collapsed instance transforms) or hung indefinitely."""
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    stage_file = OUT_DIR / "two_proto.usda"
    _write_two_prototype_scene(stage_file)

    rgb = _render_rgb(stage_file)
    lit = rgb[:, :, :3].mean(axis=2)
    covered = rgb[lit > 0.05][:, :3]
    assert covered.shape[0] > 100, "no lit pixels — instancer not rendered"

    # Classify lit pixels by dominant channel: the two prototype materials
    # are saturated blue and saturated red, lighting only scales channels.
    total = covered.shape[0]
    blue = (covered[:, 2] > covered[:, 0]).sum()
    red = (covered[:, 0] > covered[:, 2]).sum()
    assert blue / total > 0.05, (
        f"cube (blue) prototype missing: {blue}/{total} pixels")
    assert red / total > 0.05, (
        f"sphere (red) prototype missing: {red}/{total} pixels")
