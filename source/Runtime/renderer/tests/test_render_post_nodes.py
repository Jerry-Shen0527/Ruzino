"""Smoke tests for previously-untested post-processing render nodes.

Each test slots one node into the verified rasterize -> present_color path
(or a standalone source for solid_color) and renders a small image through
HydraRenderer. These are end-to-end GPU tests: they verify shader loads,
texture-state handling and output sanity, not exact image equality.

Covered nodes (previously zero test coverage):
  solid_color, tone_mapping (tome_mapping), automatic_tonemapper, blur_2d,
  color_grade_2d, height_to_normal, motion_vec + taa (first-frame path)
"""

import sys
from pathlib import Path

import numpy as np
import pytest

sys.path.insert(0, str(Path(__file__).parent.resolve()))
from test_raster_pipeline import (  # noqa: E402
    _find_test_scene,
    _locate_config,
    _prepare_env,
)


def _build_graph(hydra, binary_dir, nodes, edges, defaults=None, out_node="Present"):
    """Build a graph from explicit specs and prepare the tree.

    nodes: {ui_name: node_id}
    edges: list of (from_ui, from_socket, to_ui, to_socket)
    defaults: {(ui_name, socket_name): value} via socket.set_default_value
    """
    node_system = hydra.get_node_system()
    node_system.load_configuration(str(_locate_config(binary_dir)))
    node_system.init()

    tree = node_system.get_node_tree()
    executor = node_system.get_node_tree_executor()

    handles = {}
    for ui_name, node_id in nodes.items():
        n = tree.add_node(node_id)
        assert n is not None, f"add_node({node_id}) returned None"
        n.ui_name = ui_name
        handles[ui_name] = n

    for (from_ui, from_sock), (to_ui, to_sock) in edges:
        tree.add_link(handles[from_ui].get_output_socket(from_sock),
                      handles[to_ui].get_input_socket(to_sock))

    if defaults:
        for (ui_name, socket_name), value in defaults.items():
            handles[ui_name].get_input_socket(socket_name).set_default_value(value)

    executor.reset_allocator()
    executor.prepare_tree(tree, handles[out_node])


def _render_graph(nodes, edges, defaults=None, out_node="Present", size=64):
    workspace_root, binary_dir = _prepare_env()
    try:
        import hd_RUZINO_py as renderer
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)
    try:
        hydra = renderer.HydraRenderer(str(usd_stage), size, size)
    except TypeError as e:
        if "incompatible function arguments" in str(e):
            pytest.skip("HydraRenderer constructor broken (nanobind type conflict)")
        raise
    _build_graph(hydra, binary_dir, nodes, edges, defaults, out_node)
    hydra.render()
    data = hydra.get_output_texture()
    return np.array(data, dtype=np.float32).reshape(size, size, 4)


def _post_chain(node_id, in_socket, out_socket, node_ui="Chain"):
    """rasterize.DiffuseColor -> node -> present_color, as nodes/edges specs."""
    nodes = {"Rasterize": "rasterize", node_ui: node_id, "Present": "present_color"}
    edges = [
        (("Rasterize", "DiffuseColor"), (node_ui, in_socket)),
        ((node_ui, out_socket), ("Present", "Color")),
    ]
    return nodes, edges


@pytest.fixture(scope="module")
def raster_baseline():
    """rasterize -> present albedo, the reference for identity post nodes."""
    nodes = {"Rasterize": "rasterize", "Present": "present_color"}
    edges = [(("Rasterize", "DiffuseColor"), ("Present", "Color"))]
    img = _render_graph(nodes, edges)
    assert np.isfinite(img).all()
    return img


def test_solid_color_renders_exact_color():
    """solid_color(0.2, 0.4, 0.6) -> present_color is a uniform clear."""
    nodes = {"Solid": "solid_color", "Present": "present_color"}
    edges = [(("Solid", "Color"), ("Present", "Color"))]
    defaults = {("Solid", "R"): 0.2, ("Solid", "G"): 0.4,
                ("Solid", "B"): 0.6, ("Solid", "A"): 1.0}
    img = _render_graph(nodes, edges, defaults)

    assert np.isfinite(img).all()
    mean = img.mean(axis=(0, 1))
    assert abs(mean[0] - 0.2) < 0.02, f"R mean {mean}"
    assert abs(mean[1] - 0.4) < 0.02, f"G mean {mean}"
    assert abs(mean[2] - 0.6) < 0.02, f"B mean {mean}"
    assert img[:, :, :3].std(axis=(0, 1)).max() < 0.01, (
        "solid color must be uniform per channel")


def _linear_to_srgb(rgb):
    """sRGB transfer curve, matching utils/ToneMapping.slang's linearToSRGB."""
    lo = rgb <= 0.0031308
    return np.where(lo, 12.92 * rgb,
                    1.055 * np.power(np.clip(rgb, 0, 1), 1 / 2.4) - 0.055)


def test_tone_mapping_is_srgb_transfer(raster_baseline):
    """tone_mapping (ToneMapping.slang) applies linearToSRGB to the input.

    Full correctness check, not just a smoke test: the output must match the
    sRGB curve of the rasterized albedo pixel by pixel (alpha is forced to 1).
    """
    nodes, edges = _post_chain("tone_mapping", "Texture", "ToneMapped")
    img = _render_graph(nodes, edges)

    assert np.isfinite(img).all(), "NaN/Inf after tone mapping"
    expected = _linear_to_srgb(raster_baseline[:, :, :3])
    err = np.abs(img[:, :, :3] - expected)
    assert err.max() < 0.02, (
        f"tone_mapping deviates from linearToSRGB by {err.max():.4f} "
        f"(mean err {err.mean():.5f})")
    assert np.allclose(img[:, :, 3], 1.0, atol=1e-3), "alpha must be 1"


@pytest.mark.xfail(
    reason="automatic_tonemapper loads shader 'tonemapper.slang', which does "
           "not exist anywhere in the repo (only ToneMapping.slang, with a "
           "different binding contract: gInputTexture/gOutputTexture vs "
           "SourceTexture/MappedTexture) — the node renders black. Found by "
           "this suite on 2026-09-23.",
    strict=False)
def test_automatic_tonemapper_bounded(raster_baseline):
    """automatic_tonemapper output stays finite, non-black, display-bounded."""
    nodes, edges = _post_chain(
        "automatic_tonemapper", "InputTexture", "OutputTexture")
    img = _render_graph(nodes, edges)

    assert np.isfinite(img).all(), "NaN/Inf after automatic tonemapper"
    assert img[:, :, :3].mean() > 0.005, "tonemapped image is black"
    assert img[:, :, :3].max() <= 1.5, (
        f"tonemapper output exceeds display range: {img.max()}")


def test_blur_2d_placeholder_is_copy(raster_baseline):
    """blur_2d currently copies input to output (TODO shader): mean preserved."""
    nodes, edges = _post_chain("blur_2d", "Input", "Blurred")
    img = _render_graph(nodes, edges)

    assert np.isfinite(img).all(), "NaN/Inf after blur_2d"
    m = img[:, :, :3].mean()
    b = raster_baseline[:, :, :3].mean()
    assert abs(m - b) < 0.01 * max(b, 1e-6), (
        f"blur_2d copy should preserve mean: {m:.4f} vs baseline {b:.4f}")
    # when the real shader lands this tight assertion will fail and must be
    # replaced by a blur-specific check (e.g. variance decreases)


# The color_grade_2d "Tint" socket is a GfVec3f input declared WITHOUT a
# default_val. Such sockets cannot be fed from Python today:
#   * socket.set_default_value((1,1,1)) throws "Cannot set vec value on
#     empty socket" (the in-place write needs an existing typed value), and
#   * executor.sync_node_from_external_storage() only fills the executor-side
#     state, not the socket's dataField, so prepare_params still flags
#     "missing required input [Tint]" and the node is skipped.
# Until the binding can construct a socket's default value from its
# registered type, the node is untestable from Python — pinned as xfail.
pytestmark_color_grade = pytest.mark.xfail(
    reason="GfVec3f sockets without a declaration default cannot be set "
           "from Python (set_default_value rejects empty sockets, executor "
           "sync does not fill socket.dataField) — node skipped: missing "
           "required input [Tint]. Found by this suite on 2026-09-23.",
    strict=False)


@pytestmark_color_grade
def test_color_grade_2d_neutral_is_identity(raster_baseline):
    """color_grade_2d with neutral settings passes the image through."""
    nodes, edges = _post_chain("color_grade_2d", "Input", "Graded")
    img = _render_graph(nodes, edges,
                        defaults={("Chain", "Tint"): (1.0, 1.0, 1.0)})

    assert np.isfinite(img).all(), "NaN/Inf after color_grade_2d"
    m = img[:, :, :3].mean()
    b = raster_baseline[:, :, :3].mean()
    assert abs(m - b) < 0.05 * max(b, 1e-6), (
        f"neutral grade should preserve mean: {m:.4f} vs baseline {b:.4f}")


@pytestmark_color_grade
def test_color_grade_2d_brightness_lifts():
    """color_grade_2d Brightness=0.5 must lift the image measurably."""
    nodes, edges = _post_chain("color_grade_2d", "Input", "Graded")
    neutral = _render_graph(nodes, edges,
                            defaults={("Chain", "Tint"): (1.0, 1.0, 1.0)})
    lifted = _render_graph(
        nodes, edges,
        defaults={("Chain", "Tint"): (1.0, 1.0, 1.0),
                  ("Chain", "Brightness"): 0.5})
    assert lifted[:, :, :3].mean() > neutral[:, :, :3].mean() + 0.02, (
        "Brightness=0.5 did not lift the image")


def test_height_to_normal_runs():
    """height_to_normal consumes a height texture and outputs a finite map."""
    nodes, edges = _post_chain(
        "height_to_normal", "Height Map", "Normal Map")
    img = _render_graph(nodes, edges)

    assert np.isfinite(img).all(), "NaN/Inf after height_to_normal"


def test_motion_vec_taa_first_frame():
    """motion_vec -> taa renders a finite first frame (history = current).

    Wiring: rasterize.Position -> motion_vec (world positions), its Motion
    Vector plus the albedo (as both history and current frame) -> taa.
    """
    nodes = {"Rasterize": "rasterize", "MotionVec": "motion_vec",
             "TAA": "taa", "Present": "present_color"}
    edges = [
        (("Rasterize", "Position"), ("MotionVec", "World Position")),
        (("MotionVec", "Motion Vector"), ("TAA", "Motion Vector")),
        (("Rasterize", "DiffuseColor"), ("TAA", "Previous Frame")),
        (("Rasterize", "DiffuseColor"), ("TAA", "Current Frame")),
        (("TAA", "Output Frame"), ("Present", "Color")),
    ]
    img = _render_graph(nodes, edges)

    assert np.isfinite(img).all(), "NaN/Inf after taa"
