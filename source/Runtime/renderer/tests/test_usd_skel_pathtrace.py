"""Native UsdSkel animation through the complete path-tracing graph.

The two-triangle emitter also catches primary-ray MIS being incorrectly
weighted against a leaf-only emissive BVH. Run after building with
scripts/run_all_tests.py usd_skel_pathtrace.
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import time

import numpy as np
import pytest

ROOT = Path(__file__).resolve().parents[4]
BINARY = ROOT / "Binaries" / os.environ.get("RZ_BUILD_TYPE", "Release")
OUTPUT = BINARY / "test_output" / "usd_skel_pathtrace"
FRAMES = (0, 0, 1, 1, 0, 0)
WIDTH, HEIGHT, SAMPLES = 96, 64, 8


def _red_mask(image):
    return ((image[..., 0] > 0.2)
            & (image[..., 0] > 2 * image[..., 1])
            & (image[..., 0] > 2 * image[..., 2]))


def _render_child(mode, normal_kind):
    import conftest  # noqa: F401
    from hd_RUZINO_py import HydraRenderer
    from pxr import Usd, UsdShade, UsdSkel
    from test_usd_skel import _author_scene
    from test_animation_render import _emissive_material
    from test_hydra_renderer import _build_render_graph

    dll_directory = os.add_dll_directory(str(BINARY)) if os.name == "nt" else None
    os.environ["PXR_MTLX_STDLIB_SEARCH_PATHS"] = str(BINARY / "libraries")
    OUTPUT.mkdir(parents=True, exist_ok=True)
    label = f"{mode}_{normal_kind}"
    scene = OUTPUT / f"{label}.usda"
    _author_scene(scene, mode, normal_kind)
    stage = Usd.Stage.Open(str(scene))
    material = _emissive_material(stage, "SkelEmission", (1.0, 0.02, 0.02), strength=3.0)
    # Keep a diffuse lobe so the emission test has a valid BSDF continuation.
    UsdShade.Shader(stage.GetPrimAtPath("/SkelEmission/Shader")).GetInput("base").Set(1.0)
    mesh = stage.GetPrimAtPath("/Rig/Mesh")
    UsdShade.MaterialBindingAPI.Apply(mesh).Bind(material)
    if mode == "native":
        assert mesh.GetAttribute("points").GetNumTimeSamples() == 0
    else:
        assert mesh.GetAttribute("points").GetNumTimeSamples() == 2
        assert not mesh.HasAPI(UsdSkel.BindingAPI)
    stage.GetRootLayer().Save()
    del stage

    hydra = HydraRenderer(str(scene), WIDTH, HEIGHT)
    _build_render_graph(hydra, BINARY, samples=SAMPLES)
    # The headless render worker may not have published its first AOV when
    # render() returns, especially with a warm shader cache. Wait only for
    # that startup condition; missing/incorrect measured frames still fail.
    deadline = time.monotonic() + 5.0
    warmup_renders = 0
    while True:
        hydra.render(0.0)
        warmup_renders += 1
        try:
            if len(hydra.get_output_texture()) == WIDTH * HEIGHT * 4:
                break
        except RuntimeError as error:
            if str(error) != "Failed to get output texture":
                raise
        assert time.monotonic() < deadline, "Initial AOV was not published within 5 seconds"
        time.sleep(0.01)
    print(f"INITIAL_AOV_READY renders={warmup_renders}", flush=True)
    images, probes = {}, []
    for index, frame in enumerate(FRAMES):
        hydra.reset_accumulation()
        for _ in range(SAMPLES):
            hydra.render(float(frame))
        image = np.asarray(hydra.get_output_texture(), dtype=np.float32).reshape(HEIGHT, WIDTH, 4)
        assert np.isfinite(image).all(), (label, index)
        mask = _red_mask(image)
        ys, xs = np.where(mask)
        assert len(xs) > 200, (label, index, len(xs))
        images[str(index)] = image
        probes.append({"frame": frame, "coverage": int(mask.sum()),
                       "x": [int(xs.min()), int(xs.max())],
                       "max_red": float(image[..., 0].max())})
        if index in (0, 2, 4):
            try:
                from PIL import Image
                rgb = np.clip(image[..., :3] / 3.0, 0, 1)
                Image.fromarray(np.flipud((rgb * 255).astype(np.uint8))).save(
                    OUTPUT / f"{label}_{index}.png")
            except ImportError:
                pass
    np.savez_compressed(OUTPUT / f"{label}.npz", **images)
    (OUTPUT / f"{label}.json").write_text(json.dumps(probes, indent=2))
    print(json.dumps(probes), flush=True)


def _assert_same_footprint(first, second):
    a, b = _red_mask(first), _red_mask(second)
    iou = float((a & b).sum() / (a | b).sum())
    assert iou > 0.90, iou
    return iou


@pytest.mark.parametrize("normal_kind", ["generated", "vertex", "faceVarying"])
def test_pathtrace_skinning_matches_baked(normal_kind):
    OUTPUT.mkdir(parents=True, exist_ok=True)
    images = {}
    for mode in ("native", "baked"):
        env = os.environ.copy()
        env["USDSKELIMAGING_ENABLE_NORMAL_COMPUTATIONS"] = (
            "0" if normal_kind == "generated" else "1")
        result = subprocess.run(
            [sys.executable, "-B", str(Path(__file__).resolve()), "--render", mode, normal_kind],
            cwd=BINARY, env=env, capture_output=True, text=True, timeout=90)
        (OUTPUT / f"{mode}_{normal_kind}.log").write_text(
            result.stdout + result.stderr, encoding="utf-8")
        assert result.returncode == 0, result.stdout + result.stderr
        with np.load(OUTPUT / f"{mode}_{normal_kind}.npz") as archive:
            images[mode] = [archive[str(i)] for i in range(6)]

    summary = {"result": "PASS", "normal_kind": normal_kind,
               "sequence": FRAMES, "native_vs_baked_iou": [], "repeat_return_iou": {}}
    for mode, sequence in images.items():
        summary["repeat_return_iou"][mode] = [
            _assert_same_footprint(sequence[a], sequence[b])
            for a, b in ((0, 1), (2, 3), (4, 5), (0, 4))]
        masks = [_red_mask(image) for image in sequence]
        assert int(masks[2].sum()) - int(masks[0].sum()) > 300
        assert int((masks[2] & ~masks[0]).sum()) > 300
        # The flat first frame must receive the full camera-visible Le=3.
        np.testing.assert_allclose(sequence[0][..., 0].max(), 3.0, atol=0.02)
    for index in range(6):
        summary["native_vs_baked_iou"].append(
            _assert_same_footprint(images["native"][index], images["baked"][index]))
    (OUTPUT / f"summary_{normal_kind}.json").write_text(json.dumps(summary, indent=2))


if __name__ == "__main__":
    assert sys.argv[1] == "--render"
    _render_child(*sys.argv[2:])
