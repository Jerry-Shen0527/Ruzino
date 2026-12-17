"""Two material slots may share a callable, even with a dome and MaterialX."""

import tempfile
import time
from pathlib import Path

import numpy as np

from renderer_test_support import _build_render_graph, _prepare_env


def test_shared_callable_and_compile_recovery(capfd):
    root, binary_dir = _prepare_env()
    from hd_RUZINO_py import HydraRenderer
    from pxr import Usd, UsdShade

    folder = binary_dir / "test_output" / "shared_material_shader"
    folder.mkdir(parents=True, exist_ok=True)
    shaders = root / "source/Runtime/renderer/nodes/shaders/callables"
    original = shaders / "custom_checkerboard_material.slang"
    # Unique path keeps successful on-disk DXIL from masking the failing case.
    with tempfile.TemporaryDirectory(dir=folder) as temp:
        shader = Path(temp) / original.name
        shader.write_text("#error deliberate_shared_callable_error\n", encoding="utf-8")
        scene = Path(temp) / "shared.usda"
        cornell = root / "source/tests/data/scenes/cornell_box.usda"
        text = cornell.read_text(encoding="utf-8")
        for name in ("RedWall", "GreenWall"):
            decl = f'def Material "{name}"\n{{'
            assert decl in text
            config = f'\n    string config:shader_path = "{shader.as_posix()}"'
            text = text.replace(decl, decl + config)
        text += """
def DomeLight "Sky"
{
    float inputs:intensity = 1.0
    string inputs:shader_path = "callables/eval_dome_light_hosek_wilkie.slang"
}
"""
        scene.write_text(text, encoding="utf-8")
        renderer = HydraRenderer(str(scene), 64, 64)
        try:
            _build_render_graph(renderer, binary_dir, samples=16)
            tree = renderer.get_node_system().get_node_tree()
            pt = next(n for n in tree.nodes if n.type_id == "path_tracing")
            attempts = []
            for _ in range(4):
                renderer.render()
                assert pt.execution_failed
                out, err = capfd.readouterr()
                attempts.append((out + err).count("Failed to create shader path_tracing"))
            assert attempts == [1, 0, 0, 0]

            # Editing the file should unblock the existing graph without a
            # material reassignment or a restart, even in a Release build.
            # Tint the checker red to distinguish it from the white walls.
            source = original.read_text(encoding="utf-8")
            checker = "lerp(color1, color2, checker)"
            assert checker in source
            shader.write_text(
                source.replace(checker, checker + " * float3(1, 0, 0)"),
                encoding="utf-8",
            )
            time.sleep(0.55)

            def render_rgb():
                for _ in range(16):
                    renderer.render()
                    assert not pt.execution_failed, pt.execution_failed
                pixels = np.asarray(renderer.get_output_texture()).reshape(64, 64, 4)
                assert np.isfinite(pixels).all()
                assert np.ptp(pixels[..., :3]) > 0.001
                # Measure the walls and blocks, excluding the visible light
                # panel, whose color is independent of any mesh material.
                return pixels[16:48, 16:48, :3].mean(axis=(0, 1))

            before = render_rgb()
            stage = Usd.Stage.Open(str(scene))
            meshes = ("BackWall", "Floor", "Ceiling", "ShortBlock", "TallBlock")
            for i, mesh in enumerate(meshes):
                prim = stage.GetPrimAtPath("/World/" + mesh)
                binding = UsdShade.MaterialBindingAPI(prim)
                name = ("/RedWall", "/GreenWall")[i % 2]
                material = UsdShade.Material.Get(stage, name)
                assert binding.Bind(material)
            after = render_rgb()
            assert before[1] > 0.001 and after[1] < before[1] * 0.5, (before, after)
        finally:
            renderer.stop()
        del renderer
        out, err = capfd.readouterr()
        # One successful compile after the fix, none for reassignment.
        assert (out + err).count("Creating path tracing shader program") == 1
        for message in ("redefinition of", "[error] nvrhi:", "D3D12 ERROR"):
            assert message not in out + err
