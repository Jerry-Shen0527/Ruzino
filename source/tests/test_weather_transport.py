"""DXR must clip a cloud to an interior surface and shadow emitter samples."""
import numpy as np

from render_clouds import _build_render_graph, _build_scene, _look_at
from ruzino_weather import animate_cloud, set_precipitation
from weather_forest import Batch
from pxr import Gf
import hd_RUZINO_py as hd


def test_inside_cloud_and_emitter_occlusion():
    stage = _build_scene("cumulus")
    stage.RemovePrim("/Sun")
    stage.RemovePrim("/Sky")
    stage.GetAttributeAtPath("/Camera.xformOp:transform").Set(_look_at((0, 0, 8), (0, 0, 0)))
    volume = stage.GetPrimAtPath("/CloudLayer")
    for side, bound in (("Min", -12), ("Max", 12)):
        volume.GetAttribute("primvars:bounds" + side).Set(Gf.Vec3f(bound))
    volume.GetAttribute("primvars:coverage").Set(1.0)
    # A wall inside the volume is lit only by an overhead luminous panel.
    receiver = Batch()
    receiver.quad((-5, -3, 0), (5, -3, 0), (5, 3, 0), (-5, 3, 0))
    receiver.write(stage, "Receiver", (0.65, 0.65, 0.65))
    panel = Batch()
    panel.quad((-2, 3, 1), (2, 3, 1), (2, 3, 3), (-2, 3, 3))
    panel.write(stage, "Panel", (0, 0, 0), (3, 3, 3))
    blocker = Batch()
    blocker.box(0, 2.4, 2, 12, 0.1, 6)
    blocker.write(stage, "Blocker", (0, 0, 0))

    w, h, spp = 80, 46, 12
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(renderer, spp)

    def measure():
        renderer.reset_accumulation()
        for _ in range(spp):
            renderer.render(0)
        image = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        assert np.isfinite(image).all()
        return image[14:32, 20:60, :3].mean()

    dark = measure()
    stage.RemovePrim("/Forest/Blocker")
    lit = measure()
    assert lit > 0.04, (dark, lit)
    assert dark < 0.12 * lit, (dark, lit)
    volume.GetAttribute("primvars:densityScale").Set(0.0)
    assert abs(measure() - lit) < 0.04


def test_dxr_weather_on_a_dark_background():
    # A distant light illuminates the medium but is invisible on misses.
    # Without geometry, cloud extinction or a dome, the clear image is black.
    stage = _build_scene("cumulus")
    stage.RemovePrim("/Sky")
    stage.GetAttributeAtPath("/Camera.xformOp:transform").Set(_look_at((0, 1, 5), (0, 1, 0)))
    layer = stage.GetPrimAtPath("/CloudLayer")
    layer.GetAttribute("primvars:densityScale").Set(0.0)
    animate_cloud(layer, start=0, end=1, seconds=1, wind=(1, 0, 0))
    set_precipitation(layer)
    w, h = 160, 90
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(renderer, 4)

    def sample(t):
        renderer.reset_accumulation()
        for _ in range(4):
            renderer.render(t)
        image = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        assert np.isfinite(image).all()
        return image[:, :, :3]

    clear = sample(0)
    assert clear.max() < 0.005
    set_precipitation(layer, rain=1)
    rain = sample(0)
    assert np.count_nonzero(rain.max(axis=2) > 0.01) > 20
    assert np.max(np.abs(sample(0.25) - rain)) > 0.02
    set_precipitation(layer, fog_density=0.06)
    assert sample(0).mean() > 0.02
    set_precipitation(layer)
    np.testing.assert_allclose(sample(0), clear, atol=1e-5)
