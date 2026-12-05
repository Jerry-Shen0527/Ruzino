"""Shared setup for renderer tests and standalone render diagnostics."""

import os
import sys
from pathlib import Path

_dll_directories = {}


def _prepare_env():
    workspace_root = Path(__file__).resolve().parents[4]
    binaries = workspace_root / "Binaries"
    binary_dir = binaries / os.environ.get("RZ_BUILD_TYPE", "Release")
    if not binary_dir.is_dir():
        binary_dir = binaries / "Release"

    path = str(binary_dir)
    os.environ.setdefault("PXR_USD_WINDOWS_DLL_PATH", path)
    libraries = binary_dir / "libraries"
    if libraries.is_dir():
        os.environ.setdefault("PXR_MTLX_STDLIB_SEARCH_PATHS", str(libraries))

    search_path = os.environ.get("PATH", "")
    if search_path.split(os.pathsep, 1)[0] != path:
        os.environ["PATH"] = path + os.pathsep + search_path
    if hasattr(os, "add_dll_directory") and binary_dir.is_dir() and binary_dir not in _dll_directories:
        try:
            _dll_directories[binary_dir] = os.add_dll_directory(path)
        except OSError:
            pass
    if path not in sys.path:
        sys.path.insert(0, path)
    return workspace_root, binary_dir


def _find_test_scene(workspace_root):
    script_dir = Path(__file__).parent.resolve()
    builtin = script_dir / "test_scene.usda"
    if builtin.exists():
        return builtin
    for candidate in ["shader_ball.usdc", "cornell_box_stage.usdc"]:
        path = workspace_root / "Assets" / candidate
        if path.exists():
            return path
    import pytest

    pytest.skip("No test USD scene found")


def _locate_config(binary_dir: Path) -> Path:
    primary = binary_dir / "render_nodes.json"
    fallback = binary_dir.parent.parent / "Assets" / "Hd_RUZINO_RendererPlugin" / "render_nodes_save.json"
    if primary.exists():
        return primary
    if fallback.exists():
        return fallback
    import pytest

    pytest.skip("No render node configuration found")


def _build_render_graph(hydra, binary_dir: Path, samples: int = 4):
    """Build the standard path tracing render graph."""
    import nodes_core_py as core

    node_system = hydra.get_node_system()
    node_system.load_configuration(str(_locate_config(binary_dir)))
    node_system.init()

    tree = node_system.get_node_tree()
    executor = node_system.get_node_tree_executor()

    rng = tree.add_node("rng_texture")
    rng.ui_name = "RNG"
    ray_gen = tree.add_node("node_render_ray_generation")
    ray_gen.ui_name = "RayGen"
    path_trace = tree.add_node("path_tracing")
    path_trace.ui_name = "PathTracer"
    accumulate = tree.add_node("accumulate")
    accumulate.ui_name = "Accumulate"
    rng_buffer = tree.add_node("rng_buffer")
    rng_buffer.ui_name = "RNGBuffer"
    present = tree.add_node("present_color")
    present.ui_name = "Present"

    tree.add_link(rng.get_output_socket("Random Number"), ray_gen.get_input_socket("random seeds"))
    tree.add_link(ray_gen.get_output_socket("Pixel Target"), path_trace.get_input_socket("Pixel Target"))
    tree.add_link(ray_gen.get_output_socket("Rays"), path_trace.get_input_socket("Rays"))
    tree.add_link(rng_buffer.get_output_socket("Random Number"), path_trace.get_input_socket("Random Seeds"))
    tree.add_link(path_trace.get_output_socket("Output"), accumulate.get_input_socket("Texture"))
    tree.add_link(accumulate.get_output_socket("Accumulated"), present.get_input_socket("Color"))

    executor.reset_allocator()
    executor.prepare_tree(tree, present)

    params = {
        (ray_gen, "Aperture"): 0.0,
        (ray_gen, "Focus Distance"): 2.0,
        (ray_gen, "Scatter Rays"): False,
        (accumulate, "Max Samples"): samples,
    }
    for (node, socket_name), value in params.items():
        socket = node.get_input_socket(socket_name)
        meta = core.to_meta_any(value)
        executor.sync_node_from_external_storage(socket, meta)
