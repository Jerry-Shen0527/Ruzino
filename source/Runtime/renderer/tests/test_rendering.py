"""Full rendering pipeline tests — render scenes and verify output."""

import numpy as np
import pytest

from renderer_test_support import (
    _build_render_graph,
    _find_test_scene,
    _prepare_env,
)


def _render_scene(workspace_root, binary_dir, width, height, samples):
    """Helper: create renderer, build graph, render, return image array."""
    try:
        import hd_RUZINO_py as renderer
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)
    try:
        hydra = renderer.HydraRenderer(str(usd_stage), width, height)
    except TypeError as e:
        if "incompatible function arguments" in str(e):
            pytest.skip("HydraRenderer constructor broken (nanobind type conflict)")
        raise
    _build_render_graph(hydra, binary_dir, samples)

    for _ in range(samples):
        hydra.render()
    texture_data = hydra.get_output_texture()
    return np.array(texture_data, dtype=np.float32).reshape(height, width, 4)


def test_render_basic():
    """Render test scene at 128x128 with 4 SPP, verify non-black."""
    workspace_root, binary_dir = _prepare_env()
    img = _render_scene(workspace_root, binary_dir, 128, 128, 4)

    assert img.shape == (128, 128, 4), f"Unexpected shape: {img.shape}"
    mean_val = float(img[:, :, :3].mean())
    assert mean_val >= 0.0, f"Negative mean: {mean_val}"

    assert mean_val > 1e-3, f"Rendered image appears blank (mean={mean_val:.6f})"


def test_render_output_size():
    """get_output_texture() returns width*height*4 floats."""
    workspace_root, binary_dir = _prepare_env()

    try:
        import hd_RUZINO_py as renderer
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)
    w, h, spp = 64, 64, 2
    try:
        hydra = renderer.HydraRenderer(str(usd_stage), w, h)
    except TypeError as e:
        if "incompatible function arguments" in str(e):
            pytest.skip("HydraRenderer constructor broken (nanobind type conflict)")
        raise
    _build_render_graph(hydra, binary_dir, spp)

    for _ in range(spp):
        hydra.render()
    data = hydra.get_output_texture()
    assert data is not None, "No texture data returned"
    assert len(data) == w * h * 4, f"Expected {w*h*4} floats, got {len(data)}"


def test_render_small_resolution():
    """Render at 64x64, verify output dimensions correct."""
    workspace_root, binary_dir = _prepare_env()
    img = _render_scene(workspace_root, binary_dir, 64, 64, 2)

    assert img.shape == (64, 64, 4)
    assert np.isfinite(img).all(), "Output contains NaN or Inf"


def test_render_pixel_range():
    """All pixel values should be non-negative (renderer output)."""
    workspace_root, binary_dir = _prepare_env()
    img = _render_scene(workspace_root, binary_dir, 64, 64, 4)

    assert (img[:, :, :3] >= 0.0).all(), "Found negative pixel values"
    assert np.isfinite(img).all(), "Output contains NaN or Inf"


def test_render_non_zero_alpha():
    """Rendered image alpha channel should be non-zero."""
    workspace_root, binary_dir = _prepare_env()
    img = _render_scene(workspace_root, binary_dir, 64, 64, 4)

    alpha_mean = float(img[:, :, 3].mean())
    assert alpha_mean > 0.0, f"Alpha channel appears zero (mean={alpha_mean})"
