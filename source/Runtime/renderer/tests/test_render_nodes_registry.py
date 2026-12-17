"""Registry-level smoke tests for every node registered in render_nodes.json.

No GPU needed: load the real render-node plugin via nodes_system_py, then
instantiate every registered node id in a NodeTree and verify its declared
input/output socket names against the contract below. This catches the two
cheapest-to-break failure modes without a render device:

  * a node that no longer registers (add_node returns None), and
  * a socket rename that silently breaks every hand-authored graph.

The CONTRACT mirrors the NODE_DECLARATION_FUNCTION blocks in
source/Runtime/renderer/nodes/*.cpp — update both sides together. Sockets
added dynamically at execution time (e.g. path_tracing's "Max Bounces"
socket group) are not listed; only declaration-time sockets are asserted.
"""

import json
import os
import sys
from pathlib import Path

import pytest

TESTS_DIR = Path(__file__).parent.resolve()
WORKSPACE = TESTS_DIR.parent.parent.parent.parent

# node id -> (exact set of input socket names, exact set of output socket names)
CONTRACT = {
    "accumulate": ({"Texture", "Max Samples"}, {"Accumulated"}),
    "automatic_tonemapper": ({"InputTexture", "Scale"}, {"OutputTexture"}),
    "blit_to_present": ({"Tex"}, {"Tex"}),
    "blur_2d": ({"Input", "Radius", "Passes"}, {"Blurred"}),
    "color_grade_2d": (
        {"Input", "Brightness", "Contrast", "Saturation", "Tint"},
        {"Graded"}),
    "create_empty_texture": (set(), {"Texture"}),
    "cuda_to_nvrhi": ({"Buffer", "Width", "Height"}, {"Texture"}),
    "debug_info": ({"Variable"}, set()),
    "deferred_direct_lighting": (
        {"Position", "Texcoords", "DiffuseColor", "MetallicRoughness",
         "Normal", "MaterialID"},
        {"Color"}),
    "gamma_correction": ({"Texture", "Gamma"}, {"Corrected"}),
    "height_to_normal": ({"Height Map", "Strength"}, {"Normal Map"}),
    "lighting_2d": (
        {"Normal Map", "Base Color", "Light Direction", "Light Color",
         "Ambient"},
        {"Lit Color"}),
    "lpm": (
        {"Input Color", "Shoulder", "Soft Gap", "HDR Max", "LPM Exposure",
         "Contrast", "Shoulder Contrast", "Saturation", "Crosstalk",
         "Color Space", "Display Mode", "Display Min Luminance",
         "Display Max Luminance", "Display Red Primary",
         "Display Green Primary", "Display Blue Primary",
         "Display White Point"},
        {"Output Color"}),
    "material_brdf_analyzer": (
        {"Incident Direction X", "Incident Direction Y",
         "Incident Direction Z", "UV X", "UV Y", "Material ID", "Resolution",
         "Num Samples", "Transmission"},
        {"BRDF Eval", "PDF", "Sample Distribution", "Importance Test", "Delta Events"}),
    "material_eval_sample_pdf": (
        {"PixelTarget", "HitInfo", "Random Seeds", "Buffer Size"},
        {"PixelTarget", "Eval", "Sample", "Weight", "Pdf"}),
    "motion_vec": ({"World Position"}, {"Motion Vector"}),
    "node_render_ray_generation": (
        {"random seeds", "Aperture", "Focus Distance", "Scatter Rays"},
        {"Pixel Target", "Rays"}),
    "nvrhi_to_cuda": ({"Texture"}, {"Buffer"}),
    "path_tracing": (
        {"Pixel Target", "Rays", "Random Seeds", "Use Sampled Spectrum"},
        {"Output"}),
    "present_color": ({"Color"}, set()),
    "present_depth": ({"Depth"}, set()),
    "rasterize": (
        set(),
        {"Position", "Depth", "Texcoords", "DiffuseColor",
         "MetallicRoughness", "Normal", "MaterialID"}),
    "ray_marching": ({"Pixel Target", "Rays", "Random Seeds"}, {"Output"}),
    "rayleigh_sommerfeld": (set(), set()),  # stub node, no sockets
    "rng_buffer": (set(), {"Random Number"}),
    "rng_texture": (set(), {"Random Number"}),
    "rt_gbuffer": (
        {"Pixel Target", "Rays"},
        {"Normal", "Position", "Texcoords", "Tangent"}),
    "scatter_contribution": (
        {"PixelTarget", "Eval", "Buffer Size", "Source Texture"},
        {"Result Texture"}),
    "scene_ray_launch": (
        {"Pixel Target", "Rays"},
        {"Pixel Target", "Hit Objects", "Buffer Size"}),
    "solid_color": ({"R", "G", "B", "A"}, {"Color"}),
    "taa": (
        {"Previous Frame", "Current Frame", "Motion Vector"},
        {"Output Frame"}),
    "test_socket": ({"tt"}, {"tt"}),
    "weather_composite": (
        {"Color", "Position", "Layer", "Steps", "History", "Air Density",
         "Empty Space Skipping"},
        {"Color", "Diagnostics"}),
    "tone_mapping": ({"Texture"}, {"ToneMapped"}),
    "translation_orientation_to_transforms": (
        {"World Position", "World Direction"},
        {"Transforms", "Buffer Size"}),
    "volumetric_fog_composite": (
        {"Color", "Position", "Density", "Height Falloff", "Ground Height",
         "Phase G", "Scattering Albedo", "Max Distance", "Sky Background"},
        {"Color"}),
}


def _binary_dir() -> Path:
    build_type = os.environ.get("RZ_BUILD_TYPE", "Release")
    binary_dir = WORKSPACE / "Binaries" / build_type
    if not binary_dir.exists():
        binary_dir = WORKSPACE / "Binaries" / "Release"
    return binary_dir


@pytest.fixture(scope="module")
def node_system():
    binary_dir = _binary_dir()
    config = binary_dir / "render_nodes.json"
    if not config.exists():
        pytest.skip("No render node configuration found")

    # The render-node DLLs depend on nvrhi/spdlog next to them; make them
    # resolvable without importing hd_RUZINO_py first.
    os.environ["PATH"] = str(binary_dir) + os.pathsep + os.environ.get("PATH", "")
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(str(binary_dir))
    if str(binary_dir) not in sys.path:
        sys.path.insert(0, str(binary_dir))

    import nodes_system_py as system

    sys_ = system.create_dynamic_loading_system()
    assert sys_.load_configuration(str(config)), f"load_configuration failed: {config}"
    sys_.init()
    return sys_


@pytest.fixture(scope="module")
def registered_ids():
    config = _binary_dir() / "render_nodes.json"
    data = json.loads(config.read_text(encoding="utf-8"))
    return sorted({i for group in data["nodes"].values() for i in group})


def test_lpm_vector_defaults_round_trip(node_system):
    """USD vectors must retain their declared type when saving a weather graph."""
    tree = node_system.get_node_tree()
    tree.clear()
    try:
        socket = tree.add_node("lpm").get_input_socket("Crosstalk")
        expected = [0.471, 0.49, 0.504]
        socket.set_default_value(expected)
        declared = socket.declared_type
        saved = tree.serialize()
        tree.deserialize(saved)
        restored = tree.nodes[0].get_input_socket("Crosstalk")
        assert restored.declared_type == declared
        assert restored.get_raw_value().simple_value() == pytest.approx(expected)
    finally:
        tree.clear()


def test_every_registered_id_instantiates(node_system, registered_ids):
    """All node ids in render_nodes.json must instantiate in a NodeTree."""
    tree = node_system.get_node_tree()
    failed = [nid for nid in registered_ids if tree.add_node(nid) is None]
    assert not failed, f"add_node returned None for: {failed}"


def test_contract_covers_every_registered_id(registered_ids):
    """CONTRACT must stay in sync with render_nodes.json (both directions)."""
    contract_ids = set(CONTRACT)
    registered = set(registered_ids)
    assert contract_ids == registered, (
        f"registry/contract drift — missing from CONTRACT: "
        f"{sorted(registered - contract_ids)}, "
        f"stale in CONTRACT: {sorted(contract_ids - registered)}")


@pytest.mark.parametrize("node_id", sorted(CONTRACT))
def test_node_socket_contract(node_system, node_id):
    """Declared sockets must match the contract exactly (catches renames)."""
    tree = node_system.get_node_tree()
    node = tree.add_node(node_id)
    assert node is not None, f"add_node({node_id}) returned None"

    expected_in, expected_out = CONTRACT[node_id]
    actual_in = {s.ui_name for s in node.inputs}
    actual_out = {s.ui_name for s in node.outputs}
    assert actual_in == expected_in, (
        f"{node_id} inputs differ — missing: {sorted(expected_in - actual_in)}, "
        f"unexpected: {sorted(actual_in - expected_in)}")
    assert actual_out == expected_out, (
        f"{node_id} outputs differ — missing: {sorted(expected_out - actual_out)}, "
        f"unexpected: {sorted(actual_out - expected_out)}")


def test_nodes_have_unique_socket_names(node_system):
    """No duplicate socket names within a node (breaks get_input_socket)."""
    tree = node_system.get_node_tree()
    for node_id, _ in sorted(CONTRACT.items()):
        node = tree.add_node(node_id)
        in_names = [s.ui_name for s in node.inputs]
        out_names = [s.ui_name for s in node.outputs]
        assert len(in_names) == len(set(in_names)), f"{node_id} dup inputs"
        assert len(out_names) == len(set(out_names)), f"{node_id} dup outputs"
