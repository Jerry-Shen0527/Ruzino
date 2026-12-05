"""Check the diagnostic reports the production BSDF's sampling measure."""

from pathlib import Path

import numpy as np
import pytest

from renderer_test_support import _locate_config, _prepare_env

RESOLUTION = 64
SAMPLE_COUNT = 16_384


@pytest.fixture(scope="module")
def read_analyzer():
    _, binary_dir = _prepare_env()
    import hd_RUZINO_py as renderer
    import nodes_core_py as core
    from pxr import Sdf, Usd, UsdShade

    stage = Usd.Stage.Open(str(Path(__file__).with_name("test_scene.usda")))
    shader = UsdShade.Shader.Get(stage, "/RedMaterial/Shader")
    shader.CreateIdAttr("ND_standard_surface_surfaceshader")
    for name, value in {
        "base": 0.0,
        "specular": 1.0,
        "specular_roughness": 0.4,
        "transmission": 1.0,
    }.items():
        shader.CreateInput(name, Sdf.ValueTypeNames.Float).Set(value)
    ior = shader.CreateInput("specular_IOR", Sdf.ValueTypeNames.Float)
    ior.Set(1.5, 0.0)
    ior.Set(1.0, 1.0)
    output_dir = binary_dir / "test_output" / "material_brdf_analyzer"
    output_dir.mkdir(parents=True, exist_ok=True)
    scene = output_dir / "standard_surface_transmission.usda"
    assert stage.GetRootLayer().Export(str(scene))

    hydra = renderer.HydraRenderer(str(scene), RESOLUTION, RESOLUTION)
    try:
        system = hydra.get_node_system()
        system.load_configuration(str(_locate_config(binary_dir)))
        system.init()
        tree = system.get_node_tree()
        executor = system.get_node_tree_executor()
        analyzer = tree.add_node("material_brdf_analyzer")
        present = tree.add_node("present_color")
        assert analyzer is not None and present is not None
        executor.reset_allocator()
        link = None

        def pixels(socket, *, material=-1, transmission=False, view=(0.0, 0.0, 1.0), time=0.0):
            # Hydra executes the upstream graph of the first Present node.
            nonlocal link
            if link is not None:
                tree.delete_link(link)
            link = tree.add_link(
                analyzer.get_output_socket(socket), present.get_input_socket("Color")
            )
            assert link is not None
            executor.prepare_tree(tree, present)
            for name, value in {
                "Material ID": material,
                "Resolution": RESOLUTION,
                "Num Samples": SAMPLE_COUNT,
                "Transmission": transmission,
                "Incident Direction X": view[0],
                "Incident Direction Y": view[1],
                "Incident Direction Z": view[2],
            }.items():
                executor.sync_node_from_external_storage(
                    analyzer.get_input_socket(name), core.to_meta_any(value)
                )
            # The render thread can miss the first StopRenderer interval
            # while Hydra is still synchronizing the stage.
            for attempt in range(3):
                hydra.render(time)
                try:
                    data = hydra.get_output_texture()
                    break
                except RuntimeError as error:
                    if str(error) != "Failed to get output texture" or attempt == 2:
                        raise
            image = np.asarray(data).reshape(RESOLUTION, RESOLUTION, 4)
            # Hydra stages the entire viewport. The delta texture only populates 2x1.
            if socket == "Delta Events":
                image = image[0, :2]
            assert np.isfinite(image).all(), socket
            return image

        yield pixels
    finally:
        hydra.stop()


def test_brdf_analyzer_pdf_matches_lambertian_samples(read_analyzer):
    cosine = read_analyzer("BRDF Eval")[:, :, 3]
    density = read_analyzer("PDF")[:, :, 0]
    histogram = read_analyzer("Sample Distribution")[:, :, 0]
    np.testing.assert_allclose(density, cosine / np.pi, atol=2e-6)
    np.testing.assert_allclose(density.sum() * 8 / RESOLUTION**2, 1, atol=2e-3)
    assert histogram.sum() == SAMPLE_COUNT
    # A cosine-weighted hemisphere has E[cos(theta)] = 2/3.
    np.testing.assert_allclose(
        (histogram * cosine).sum() / SAMPLE_COUNT, 2 / 3, atol=0.025
    )
    assert not np.any(read_analyzer("Delta Events"))
    assert not np.any(read_analyzer("PDF", transmission=True)[:, :, 0])
    assert not np.any(read_analyzer("Sample Distribution", transmission=True))


def test_standard_surface_rough_transmission_pdf_matches_samples(read_analyzer):
    for side in (1, -1):
        options = dict(material=0, transmission=True, view=(0.35, 0.0, side * 0.93675))
        density = read_analyzer("PDF", **options)[:, :, 0]
        histogram = read_analyzer("Sample Distribution", **options)[:, :, 0]
        assert read_analyzer("BRDF Eval", **options)[:, :, :3].max() > 0.1
        observed = histogram.sum() / SAMPLE_COUNT
        assert observed > 0.8
        # The diagnostic uses an equal-area disk. Each grid cell spans 8 / N² sr.
        np.testing.assert_allclose(density.sum() * 8 / RESOLUTION**2, observed, atol=0.03)


def test_standard_surface_index_matched_transmission_is_delta(read_analyzer):
    options = dict(material=0, transmission=True, time=1.0)
    delta = read_analyzer("Delta Events", **options)
    assert delta[0, 3] == 0
    assert delta[1, 3] == SAMPLE_COUNT
    assert not np.any(read_analyzer("Sample Distribution", **options))
    assert read_analyzer("PDF", **options)[:, :, 0].max() < 1e-6
