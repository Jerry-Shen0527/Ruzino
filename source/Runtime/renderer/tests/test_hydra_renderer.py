#!/usr/bin/env python3
"""Unified Hydra renderer tests.

Tests both graph construction/rendering and tensor output functionality.
"""

import subprocess
import sys
from pathlib import Path

import numpy as np
import pytest

from renderer_test_support import (
    _build_render_graph,
    _find_test_scene,
    _prepare_env,
)


def test_renderer_shuts_down_device_on_destruction():
    workspace, binary_dir = _prepare_env()
    scene = _find_test_scene(workspace)
    output_dir = binary_dir / "test_output" / "hydra_renderer_shutdown"
    output_dir.mkdir(parents=True, exist_ok=True)
    no_camera = output_dir / "no_camera.usda"
    no_camera.write_text("#usda 1.0\n", encoding="utf-8")

    script = """
import sys
sys.path.insert(0, sys.argv[1])
from renderer_test_support import _build_render_graph, _prepare_env
_, binary_dir = _prepare_env()
from hd_RUZINO_py import HydraRenderer

def render(hydra):
    _build_render_graph(hydra, binary_dir)
    for _ in range(4):
        hydra.render()
    assert max(hydra.get_output_texture()) > 0.001

first = HydraRenderer(sys.argv[2], 64, 64)
try:
    HydraRenderer(sys.argv[3], 64, 64)
except RuntimeError as error:
    assert "No camera" in str(error)
else:
    raise AssertionError("Scene without a camera loaded successfully")
render(first)
del first
render(HydraRenderer(sys.argv[2], 64, 64))
"""
    result = subprocess.run(
        [
            sys.executable,
            "-c",
            script,
            str(Path(__file__).resolve().parent),
            str(scene),
            str(no_camera),
        ],
        cwd=binary_dir,
        capture_output=True,
        text=True,
        timeout=120,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert "Resource leak detected in Program" not in result.stderr, result.stderr
    assert result.stdout.count("RHI shutdown called, reference count: 1") == 1
    assert result.stdout.count("RHI shutdown called, reference count: 0") == 2


def test_hydra_renderer_basic():
    """Test basic render graph construction and rendering."""
    workspace_root, binary_dir = _prepare_env()

    try:
        import hd_RUZINO_py as renderer  # type: ignore
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)

    width, height, samples = 128, 128, 4
    hydra = renderer.HydraRenderer(str(usd_stage), width, height)

    _build_render_graph(hydra, binary_dir, samples)

    # Render
    for _ in range(samples):
        hydra.render()

    hydra.stop()
    texture_data = hydra.get_output_texture()
    assert texture_data, "No texture data returned"
    assert len(texture_data) == width * height * 4, "Unexpected texture length"

    img = np.array(texture_data, dtype=np.float32).reshape(height, width, 4)
    mean_val = float(img[:, :, :3].mean())
    assert mean_val >= 0.0, "Negative mean (invalid)"

    assert mean_val > 1e-3, f"Rendered image appears blank (mean={mean_val:.6f})"

    # Save diagnostic image to Binaries/Release
    try:
        from PIL import Image  # type: ignore
        rgb = img[:, :, :3]
        max_val = max(rgb.max(), 1e-6)
        rgb = (np.clip(rgb / max_val, 0, 1) * 255).astype(np.uint8)
        rgb = np.flipud(rgb)
        Image.fromarray(rgb).save(binary_dir / "output_hydra_basic.png")
    except Exception:
        pass


def test_render_to_tensor():
    """Test rendering with higher sample count and optional tensor conversion."""
    workspace_root, binary_dir = _prepare_env()

    try:
        import hd_RUZINO_py as renderer  # type: ignore
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)

    width, height, samples = 128, 128, 8
    hydra = renderer.HydraRenderer(str(usd_stage), width, height)

    _build_render_graph(hydra, binary_dir, samples)

    # Render
    for _ in range(samples):
        hydra.render()

    hydra.stop()
    texture_data = hydra.get_output_texture()
    assert texture_data, "No texture data returned"
    assert len(texture_data) == width * height * 4, "Unexpected texture length"

    img = np.array(texture_data, dtype=np.float32).reshape(height, width, 4)
    rgb = img[:, :, :3]
    mean_val = float(rgb.mean())
    assert mean_val >= 0.0, "Negative mean (invalid)"

    assert mean_val > 1e-3, f"Rendered image appears blank (mean={mean_val:.6f})"

    # Test tensor conversion if torch available
    try:
        import torch  # type: ignore
        tensor = torch.from_numpy(img)
        assert tensor.shape == (height, width, 4), "Unexpected tensor shape"
        assert tensor.dtype == torch.float32, "Unexpected tensor dtype"
    except ImportError:
        pass  # torch not available, skip this part

    # Save output image to Binaries/Release
    try:
        from PIL import Image  # type: ignore
        max_val = max(rgb.max(), 1e-6)
        out_rgb = (np.clip(rgb / max_val, 0, 1) * 255).astype(np.uint8)
        out_rgb = np.flipud(out_rgb)
        Image.fromarray(out_rgb).save(binary_dir / "output_render_to_tensor.png")
    except Exception:
        pass

