"""Exercise the real preview shader, including history validity and layer lifetime."""
import numpy as np
import pytest

from render_weather import make_scene, preview_graph
from ruzino_weather import animate_cloud
from pxr import Gf, Usd, UsdGeom
import hd_RUZINO_py as hd
import nodes_core_py as core


def test_clock_round_trip():
    stage = make_scene("cumulus", 10, 6, True)
    layer = stage.GetRootLayer()
    clone = Usd.Stage.CreateInMemory()
    assert clone.GetRootLayer().ImportFromString(layer.ExportToString())
    cloud = clone.GetPrimAtPath("/CloudLayer")
    clock = cloud.GetAttribute("primvars:weatherTime")
    assert clock.GetTimeSamples() == [0, 10]
    assert clock.Get(2.5) == pytest.approx(15)
    assert cloud.GetAttribute("primvars:windVelocity").Get() == (18, 0, 4)
    with pytest.raises(ValueError):
        animate_cloud(cloud, start=0, end=10, seconds=3, wind=(1, 1, 1))
    clock.Set(5.0, 2)
    with pytest.raises(ValueError):
        animate_cloud(cloud, start=0, end=10, seconds=3)
    assert clock.Get(2) == 5.0


def test_reprojection_and_skip():
    stage = make_scene("cumulus", 30, 1, False)
    w, h = 128, 72
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    node = preview_graph(renderer, diagnostics=True, layer="/CloudLayer")
    executor = renderer.get_node_system().get_node_tree_executor()

    def draw(t, reset=False):
        if reset:
            renderer.reset_accumulation()
        renderer.render(t)
        data = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        assert np.isfinite(data).all()
        return data

    first = draw(0)
    assert first[:, :, 0].max() > 800
    assert first[:, :, 2].max() == 0
    assert first[:, :, 3].mean() > 0.01
    assert draw(0.2)[:, :, 2].mean() > 0.05
    np.testing.assert_allclose(draw(0), first, atol=1e-4)
    later = draw(10)
    assert later[:, :, 2].max() == 0
    assert np.abs(later[:, :, 1] - first[:, :, 1]).mean() > 0.04

    executor.sync_node_from_external_storage(
        node.get_input_socket("Empty Space Skipping"), core.to_meta_any(False))
    reference = draw(0, reset=True)
    assert reference[:, :, 3].max() == 0
    np.testing.assert_allclose(reference[:, :, :3], first[:, :, :3], atol=1e-4)

    wind = stage.GetAttributeAtPath("/CloudLayer.primvars:windVelocity")
    evolution = stage.GetAttributeAtPath("/CloudLayer.primvars:evolutionRate")
    wind.Set(Gf.Vec3f(0))
    evolution.Set(0.0)
    still = draw(1)
    assert still[:, :, 2].max() == 0
    np.testing.assert_allclose(draw(10), still, atol=1e-4)
    evolution.Set(0.03)
    assert np.abs(draw(10)[:, :, 1] - still[:, :, 1]).mean() > 0.01
    evolution.Set(0.0)
    wind.Set(Gf.Vec3f(18, 0, 4))
    assert np.abs(draw(10)[:, :, 1] - still[:, :, 1]).mean() > 0.04

    # Keep weather fixed so a difference can only come from the camera.
    wind.Set(Gf.Vec3f(0))
    transform = stage.GetAttributeAtPath("/Camera.xformOp:transform")
    eye = transform.Get()
    transform.Set(eye, 0)
    transform.Set(eye.SetTranslateOnly(Gf.Vec3d(400, 220, 3200)), 10)
    draw(9.8, reset=True)
    assert draw(9.9)[:, :, 2].mean() > 0.05
    moved = draw(10, reset=True)
    assert np.abs(moved[:, :, 1] - still[:, :, 1]).mean() > 0.05
    assert draw(10.2)[:, :, 2].mean() > 0.05
    cloud = UsdGeom.Imageable(stage.GetPrimAtPath("/CloudLayer"))
    cloud.MakeInvisible()
    assert draw(10.3).max() == 0
    cloud.MakeVisible()
    restored = draw(10.4)
    assert restored[:, :, 1].mean() > 0.1
    assert restored[:, :, 2].max() == 0
    stage.RemovePrim("/CloudLayer")
    assert draw(11).max() == 0
