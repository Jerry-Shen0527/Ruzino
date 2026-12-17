"""Rain and fog can be enabled independently on a live USD weather layer."""
import numpy as np
import pytest

from render_weather import make_scene, preview_graph
from render_clouds import _look_at
from ruzino_weather import animate_cloud, set_precipitation
import hd_RUZINO_py as hd


def test_rain_and_fog_are_independent():
    stage = make_scene("cumulus", 2, 1, False)
    layer = stage.GetPrimAtPath("/CloudLayer")
    stage.GetAttributeAtPath("/Camera.xformOp:transform").Set(_look_at((0, 1, 5), (0, 2, 0)))
    layer.GetAttribute("primvars:densityScale").Set(0.0)
    animate_cloud(layer, start=0, end=2, seconds=2, wind=(2, 0, 0))
    with pytest.raises(ValueError):
        set_precipitation(layer, fog_height=0)
    set_precipitation(layer)
    w, h = 192, 108
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    preview_graph(renderer)

    def draw(t):
        renderer.render(t)
        pixels = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        assert np.isfinite(pixels).all()
        return pixels[:, :, :3]

    clear = draw(0)
    layer.GetAttribute("primvars:rainIntensity").Set(1.0)
    rain = draw(0)
    assert np.count_nonzero(np.abs(rain - clear).max(axis=2) > 0.01) > 50
    assert np.abs(draw(0.25) - rain).max() > 0.05
    np.testing.assert_allclose(draw(0), rain, atol=1e-5)
    set_precipitation(layer, fog_density=0.055, fog_height=6.0)
    fog = draw(0)
    assert np.abs(fog - clear).mean() > 0.025
    layer.GetAttribute("primvars:fogBase").Set(-1000.0)
    np.testing.assert_allclose(draw(0), clear, atol=1e-5)
