"""A sky selection must show up on the next frame without moving the dome."""

import tempfile
from pathlib import Path

import numpy as np

from renderer_test_support import _build_render_graph, _prepare_env


def test_live_dome_switch_uses_one_pipeline(capfd):
    _, binary_dir = _prepare_env()
    from hd_RUZINO_py import HydraRenderer
    from pxr import Sdf, Usd

    folder = binary_dir / "test_output" / "dome_shader_switch"
    folder.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=folder) as temp:
        scene = Path(temp) / "dome.usda"
        # Match older editor-created DomeLights, including the bare path.
        scene.write_text(
            """#usda 1.0
(
    upAxis = "Y"
)
def Camera "Camera" {}
def DomeLight "Sky"
{
    float inputs:intensity = 1.0
    string shader_path = "callables/eval_dome_light_hosek_wilkie.slang"
}
""",
            encoding="utf-8",
        )
        renderer = HydraRenderer(str(scene), 64, 64)
        try:
            _build_render_graph(renderer, binary_dir, samples=64)
            nodes = renderer.get_node_system().get_node_tree().nodes

            def frame():
                renderer.render()
                for node in nodes:
                    assert not node.execution_failed, (node.type_id, node.execution_failed)
                rgb = np.asarray(renderer.get_output_texture()).reshape(64, 64, 4)
                assert np.isfinite(rgb).all()
                return rgb[..., :3].copy()

            initial = frame()
            frame()  # Accumulate some history before changing the sky.
            stage = Usd.Stage.Open(str(scene))
            dome = stage.GetPrimAtPath("/Sky")
            attr = dome.CreateAttribute("inputs:shader_path", Sdf.ValueTypeNames.String, False)
            assert attr.Set(dome.GetAttribute("shader_path").Get())

            def switch(name):
                path = f"callables/eval_dome_light_{name}.slang" if name else ""
                assert attr.Set(path)
                return frame()

            default = switch("default")
            np.testing.assert_allclose(default, 1.0, atol=1e-5)
            assert np.mean(np.abs(initial - default)) > 0.05
            procedural = switch("procedural_sky")
            assert np.mean(np.abs(procedural - default)) > 0.05
            spectral = switch("procedural_sky_full_spec")
            assert np.mean(np.abs(spectral - procedural)) > 0.05
            np.testing.assert_allclose(switch(""), default, atol=1e-5)
            restored = switch("hosek_wilkie")
            assert np.mean(np.abs(restored - initial)) < 0.02
        finally:
            renderer.stop()
        del renderer
        out, err = capfd.readouterr()
        assert (out + err).count("Creating path tracing shader program") == 1
        for error in ("[error] nvrhi:", "D3D12 ERROR", "Resource leak detected"):
            assert error not in out + err
