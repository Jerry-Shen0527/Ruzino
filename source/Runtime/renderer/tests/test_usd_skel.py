"""Native UsdSkel vs USD-baked geometry, through raster and ray tracing.

Each scene runs in its own process because HydraRenderer owns process-global
state. Run via scripts/run_all_tests.py usd_skel after building hd_RUZINO_py.
Artifacts live under test_output/usd_skel_regression/.
"""

import json
import os
from pathlib import Path
import subprocess
import sys

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[4]
BINARY = ROOT / "Binaries" / os.environ.get("RZ_BUILD_TYPE", "Release")
OUTPUT = BINARY / "test_output" / "usd_skel_regression"
FRAMES = (0, 0, 1, 1, 0, 0)
WIDTH, HEIGHT = 96, 64


def _author_scene(path, mode, normal_kind):
    from pxr import Gf, Usd, UsdGeom, UsdSkel, Vt

    stage = Usd.Stage.CreateInMemory()
    stage.SetStartTimeCode(0)
    stage.SetEndTimeCode(1)
    stage.SetTimeCodesPerSecond(1)
    UsdGeom.SetStageUpAxis(stage, UsdGeom.Tokens.y)
    camera = UsdGeom.Camera.Define(stage, "/Camera")
    camera.CreateFocalLengthAttr(35)
    camera.CreateHorizontalApertureAttr(36)
    camera.CreateVerticalApertureAttr(24)
    camera.AddTranslateOp().Set((0, 0, 4))

    root = UsdSkel.Root.Define(stage, "/Rig")
    skeleton = UsdSkel.Skeleton.Define(stage, "/Rig/Skeleton")
    joints = Vt.TokenArray(["root", "root/tip"])
    skeleton.CreateJointsAttr(joints)
    rest = Vt.Matrix4dArray([
        Gf.Matrix4d(1), Gf.Matrix4d(1).SetTranslate(Gf.Vec3d(0.5, 0, 0))
    ])
    skeleton.CreateBindTransformsAttr(rest)
    skeleton.CreateRestTransformsAttr(rest)
    animation = UsdSkel.Animation.Define(stage, "/Rig/Animation")
    animation.CreateJointsAttr(joints)
    animation.CreateTranslationsAttr().Set(
        Vt.Vec3fArray([(0, 0, 0), (0.5, 0, 0)]), 0)
    animation.GetTranslationsAttr().Set(
        Vt.Vec3fArray([(0, 0, 0), (1.9, 0, 0)]), 1)
    animation.CreateRotationsAttr().Set(
        Vt.QuatfArray([Gf.Quatf(1), Gf.Quatf(1)]), 0)
    animation.GetRotationsAttr().Set(Vt.QuatfArray([
        Gf.Quatf(1),
        Gf.Quatf(Gf.Rotation(Gf.Vec3d(0, 1, 0), 50).GetQuat())
    ]), 1)
    animation.CreateScalesAttr(Vt.Vec3hArray([Gf.Vec3h(1)] * 2))
    UsdSkel.BindingAPI.Apply(skeleton.GetPrim()).CreateAnimationSourceRel().SetTargets(
        [animation.GetPath()])

    mesh = UsdGeom.Mesh.Define(stage, "/Rig/Mesh")
    mesh.CreateSubdivisionSchemeAttr(UsdGeom.Tokens.none)
    mesh.CreateDoubleSidedAttr(True)
    mesh.CreateFaceVertexCountsAttr([4])
    mesh.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
    rest_points = Vt.Vec3fArray([
        (-1.2, -0.6, 0), (-0.5, -0.6, 0),
        (-0.5, 0.6, 0), (-1.2, 0.6, 0)
    ])
    mesh.CreatePointsAttr(rest_points)
    mesh.CreateExtentAttr([(-2, -1, -2), (2, 1, 2)])
    binding = UsdSkel.BindingAPI.Apply(mesh.GetPrim())
    binding.CreateSkeletonRel().SetTargets([skeleton.GetPath()])
    binding.CreateGeomBindTransformAttr(Gf.Matrix4d(1))
    binding.CreateJointIndicesPrimvar(False, 1).Set(Vt.IntArray([0, 1, 1, 0]))
    binding.CreateJointWeightsPrimvar(False, 1).Set(Vt.FloatArray([1] * 4))
    rest_normals = Vt.Vec3fArray([(0, 0, 1)] * 4)
    if normal_kind != "generated":
        mesh.CreateNormalsAttr(rest_normals)
        mesh.SetNormalsInterpolation(normal_kind)

    cache = UsdSkel.Cache()
    cache.Populate(root, Usd.PrimDefaultPredicate)
    query = cache.GetSkelQuery(skeleton)
    skinning = cache.GetSkinningQuery(mesh.GetPrim())
    assert query and skinning
    samples = []
    for frame in (0, 1):
        xforms = query.ComputeSkinningTransforms(frame)
        points = Vt.Vec3fArray(rest_points)
        assert skinning.ComputeSkinnedPoints(xforms, points, frame)
        normals = Vt.Vec3fArray(rest_normals)
        normal_xforms = Vt.Matrix3dArray([
            matrix.ExtractRotationMatrix().GetInverse().GetTranspose()
            for matrix in xforms
        ])
        assert UsdSkel.SkinNormals(
            UsdSkel.Tokens.classicLinear, Gf.Matrix3d(1), normal_xforms,
            Vt.IntArray([0, 1, 1, 0]), Vt.FloatArray([1] * 4), 1, normals)
        samples.append((points, normals))
    assert not np.allclose(samples[0][0], samples[1][0])
    assert not np.allclose(samples[0][1], samples[1][1])

    if mode != "native":
        mesh.GetPrim().RemoveAPI(UsdSkel.BindingAPI)
        for name in ("skel:skeleton", "primvars:skel:geomBindTransform",
                     "primvars:skel:jointIndices", "primvars:skel:jointWeights"):
            mesh.GetPrim().RemoveProperty(name)
        stage.RemovePrim(skeleton.GetPath())
        stage.RemovePrim(animation.GetPath())
        if mode == "baked":
            for frame, (points, normals) in enumerate(samples):
                mesh.GetPointsAttr().Set(points, frame)
                if normal_kind != "generated":
                    mesh.GetNormalsAttr().Set(normals, frame)
    else:
        assert mesh.GetPointsAttr().GetNumTimeSamples() == 0
    assert stage.GetRootLayer().Export(str(path))


def _render_child(mode, normal_kind, pipeline, channel):
    # Importing conftest also sets the DLL paths and changes cwd to Binaries.
    import conftest  # noqa: F401
    from hd_RUZINO_py import HydraRenderer
    import nodes_core_py as core

    os.environ["PXR_MTLX_STDLIB_SEARCH_PATHS"] = str(BINARY / "libraries")
    dll_directory = os.add_dll_directory(str(BINARY)) if os.name == "nt" else None
    OUTPUT.mkdir(parents=True, exist_ok=True)
    label = f"{mode}_{normal_kind}_{pipeline}_{channel}"
    scene = OUTPUT / f"{label}.usda"
    _author_scene(scene, mode, normal_kind)
    hydra = HydraRenderer(str(scene), WIDTH, HEIGHT)
    system = hydra.get_node_system()
    system.load_configuration(str(BINARY / "render_nodes.json"))
    system.init()
    tree = system.get_node_tree()
    executor = system.get_node_tree_executor()
    if pipeline == "raster":
        node = tree.add_node("rasterize")
    else:
        rng = tree.add_node("rng_texture")
        rays = tree.add_node("node_render_ray_generation")
        node = tree.add_node("rt_gbuffer")
        tree.add_link(rng.get_output_socket("Random Number"),
                      rays.get_input_socket("random seeds"))
        for name in ("Pixel Target", "Rays"):
            tree.add_link(rays.get_output_socket(name), node.get_input_socket(name))
    present = tree.add_node("present_color")
    tree.add_link(node.get_output_socket(channel), present.get_input_socket("Color"))
    executor.reset_allocator()
    executor.prepare_tree(tree, present)
    if pipeline == "rt":
        for name, value in (("Aperture", 0.0), ("Scatter Rays", False)):
            executor.sync_node_from_external_storage(
                rays.get_input_socket(name), core.to_meta_any(value))

    images = {}
    probes = []
    # Hydra starts its worker on the first render. Warm up before measuring
    # the six-frame sequence (including all repeat and return-frame checks).
    hydra.render(0.0)
    hydra.render(0.0)
    for index, frame in enumerate(FRAMES):
        hydra.render(float(frame))
        key = f"{pipeline}_{channel}_{index}"
        image = np.asarray(hydra.get_output_texture(), dtype=np.float32).reshape(
            HEIGHT, WIDTH, 4)
        assert np.isfinite(image).all(), key
        images[key] = image
        probes.append({"pipeline": pipeline, "index": index, "frame": frame,
                       "coverage": int((image[..., 3] > 0.5).sum())})
    np.savez_compressed(OUTPUT / f"{label}.npz", **images)
    (OUTPUT / f"{label}.json").write_text(json.dumps(probes, indent=2))
    print(json.dumps(probes), flush=True)


def _run_scene(mode, normal_kind):
    OUTPUT.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    # USD exposes authored-normal skinning behind this opt-in; the generated
    # case exercises the default configuration and our smooth-normal fallback.
    env["USDSKELIMAGING_ENABLE_NORMAL_COMPUTATIONS"] = (
        "0" if normal_kind == "generated" else "1")
    images = {}
    # The renderer executes the first present node's upstream branch. Keep one
    # present per child so both pipelines get their own uninterrupted sequence.
    for pipeline in ("raster", "rt"):
        for channel in ("Position", "Normal"):
            label = f"{mode}_{normal_kind}_{pipeline}_{channel}"
            result = subprocess.run(
                [sys.executable, "-B", str(Path(__file__).resolve()), "--render",
                 mode, normal_kind, pipeline, channel],
                cwd=BINARY, env=env, capture_output=True, text=True, timeout=60)
            (OUTPUT / f"{label}.log").write_text(
                result.stdout + result.stderr, encoding="utf-8")
            assert result.returncode == 0, result.stdout + result.stderr
            with np.load(OUTPUT / f"{label}.npz") as archive:
                images.update({key: archive[key] for key in archive.files})
    return images


def _assert_same_surface(first, second, pipeline, channel):
    if pipeline == "raster":
        np.testing.assert_allclose(first, second, atol=2e-4)
        return
    # Primary RT rays always jitter within their pixel, even with Scatter Rays
    # disabled. Compare coverage and surface values at common hits instead of
    # requiring equal samples. A changed/stale pose is far outside these bounds.
    mask0 = first[..., 3] > 0.5
    mask1 = second[..., 3] > 0.5
    common = mask0 & mask1
    assert common.sum() > 0.9 * max(mask0.sum(), mask1.sum())
    tolerance = 0.08 if channel == "Position" else 0.05
    np.testing.assert_allclose(first[common, :3], second[common, :3], atol=tolerance)


def _assert_sequence(images, animated):
    for pipeline in ("raster", "rt"):
        masks = [images[f"{pipeline}_Position_{i}"][..., 3] > 0.5 for i in range(6)]
        assert all(mask.sum() > 200 for mask in masks), pipeline
        for channel in ("Position", "Normal"):
            def image(index):
                return images[f"{pipeline}_{channel}_{index}"]
            for first, second in ((0, 1), (2, 3), (4, 5), (0, 4)):
                _assert_same_surface(image(first), image(second), pipeline, channel)
            if not animated:
                _assert_same_surface(image(0), image(2), pipeline, channel)
        if animated:
            assert abs(int(masks[2].sum()) - int(masks[0].sum())) > 200
            common = masks[0] & masks[2]
            normal0 = images[f"{pipeline}_Normal_0"][common, :3]
            normal1 = images[f"{pipeline}_Normal_2"][common, :3]
            assert np.max(np.abs(normal0 - normal1)) > 0.1, pipeline


@pytest.mark.parametrize("normal_kind", ["generated", "vertex", "faceVarying"])
def test_native_skinning_matches_baked(normal_kind):
    native = _run_scene("native", normal_kind)
    baked = _run_scene("baked", normal_kind)
    _assert_sequence(native, animated=True)
    _assert_sequence(baked, animated=True)
    for key in native:
        pipeline, channel, _ = key.split("_")
        _assert_same_surface(native[key], baked[key], pipeline, channel)


def test_plain_mesh_stays_static():
    _assert_sequence(_run_scene("plain", "generated"), animated=False)


if __name__ == "__main__":
    assert sys.argv[1] == "--render"
    _render_child(*sys.argv[2:])
