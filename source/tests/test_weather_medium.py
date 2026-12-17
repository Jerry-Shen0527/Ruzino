"""Measure DXR extinction and scattering in linear radiance."""
import math
from pathlib import Path

import numpy as np
from pxr import Gf, UsdGeom, UsdLux, UsdVol, Sdf
import hd_RUZINO_py as hd

from render_clouds import BIN, _build_scene, _look_at
from ruzino_weather import set_precipitation
from weather_forest import Batch


def test_absorbing_layers_obey_beer_lambert(monkeypatch):
    monkeypatch.syspath_prepend(str(Path(__file__).parents[1] / "Runtime/renderer/tests"))
    from renderer_test_support import _build_render_graph

    stage = _build_scene("cumulus")
    stage.RemovePrim("/Sun")
    stage.RemovePrim("/Sky")
    camera = stage.GetPrimAtPath("/Camera")
    camera.GetAttribute("xformOp:transform").Set(_look_at((0, 1, 10), (0, 1, 0)))
    camera.GetAttribute("focalLength").Set(450.0)  # near-normal 10 m path
    panel = Batch()
    panel.quad((-3, -2, 0), (3, -2, 0), (3, 4, 0), (-3, 4, 0))
    panel.write(stage, "Emitter", (0, 0, 0), (1, 1, 1))
    layer = stage.GetPrimAtPath("/CloudLayer")
    layer.GetAttribute("primvars:densityScale").Set(0.0)
    extra = UsdVol.Volume.Define(stage, "/Mist").GetPrim()
    pv = UsdGeom.PrimvarsAPI(extra)
    pv.CreatePrimvar("volumeType", Sdf.ValueTypeNames.Token).Set("cloud")
    pv.CreatePrimvar("densityScale", Sdf.ValueTypeNames.Float).Set(0.0)
    w, h, spp = 64, 36, 24
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(renderer, BIN, spp)

    def measure():
        renderer.reset_accumulation()
        for _ in range(spp):
            renderer.render(0)
        rgb = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)[:, :, :3]
        assert np.isfinite(rgb).all()
        return float(rgb.mean())

    dry = measure()
    assert dry > 0.1
    for prim, density, tau in ((layer, 0.07, 0.7), (extra, 0.04, 1.1)):
        set_precipitation(prim, fog_density=density, fog_base=3, fog_variation=0, fog_albedo=0)
        np.testing.assert_allclose(measure() / dry, math.exp(-tau), atol=0.018)
    # Remove one field. The camera sits one scale height above the base.
    stage.RemovePrim("/Mist")
    set_precipitation(layer, fog_density=0.07, fog_base=-9, fog_height=10,
                      fog_variation=0, fog_albedo=0)
    np.testing.assert_allclose(measure() / dry, math.exp(-0.7 / math.e), atol=0.018)

    # The two central rays cross the same exponential/constant boundary
    # in opposite directions. Both integrals have a closed form.
    set_precipitation(layer, fog_density=0.07, fog_base=1, fog_height=1,
                      fog_variation=0, fog_albedo=0)
    tau = 0.07 * math.hypot(10, 4) * (2 + 1 - math.exp(-2)) / 4
    for eye, target in ((3, -1), (-1, 3)):
        camera.GetAttribute("xformOp:transform").Set(
            _look_at((0, eye, 10), (0, target, 0)))
        np.testing.assert_allclose(measure() / dry, math.exp(-tau), atol=0.018)


def test_volume_light_connection_respects_blocker(monkeypatch):
    monkeypatch.syspath_prepend(str(Path(__file__).parents[1] / "Runtime/renderer/tests"))
    from renderer_test_support import _build_render_graph

    stage = _build_scene("cumulus")
    stage.RemovePrim("/Sun")
    stage.RemovePrim("/Sky")
    stage.GetAttributeAtPath("/Camera.xformOp:transform").Set(
        _look_at((0, 1, 8), (0, 1, 0)))
    layer = stage.GetPrimAtPath("/CloudLayer")
    layer.GetAttribute("primvars:densityScale").Set(0.0)
    set_precipitation(layer, fog_density=.08, fog_base=10, fog_variation=0, fog_g=0)
    lamp = UsdLux.SphereLight.Define(stage, "/Lamp")
    lamp.AddTranslateOp().Set(Gf.Vec3d(3, 1, 4))
    lamp.CreateRadiusAttr(.25)
    lamp.CreateIntensityAttr(400)
    wall = Batch()
    wall.box(1.4, 0, 0, .14, 160, 180)
    wall.write(stage, "Wall", (0, 0, 0))
    w, h, spp = 48, 30, 16
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(renderer, BIN, spp)

    def radiance():
        renderer.reset_accumulation()
        for _ in range(spp):
            renderer.render(0)
        image = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        return float(image[:, w//3:2*w//3, :3].mean())

    blocked = radiance()
    stage.RemovePrim("/Forest/Wall")
    lit = radiance()
    assert lit > 0.001 and blocked < 0.05 * lit, (blocked, lit)


def test_ground_absorption_attenuates_cloud_scattering(monkeypatch):
    monkeypatch.syspath_prepend(str(Path(__file__).parents[1] / "Runtime/renderer/tests"))
    from renderer_test_support import _build_render_graph

    # Without a dome, the only visible light comes from the sun scattering
    # inside the cloud. Keep fog active in both shots to exercise the same
    # integrator for an ordinary cloud, without the cloud_unbiased override.
    stage = _build_scene("cumulus")
    stage.RemovePrim("/Sky")
    layer = stage.GetPrimAtPath("/CloudLayer")
    layer.GetAttribute("primvars:coverage").Set(0.08)
    w, h, spp = 64, 36, 12
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(renderer, BIN, spp)

    def measure(density):
        set_precipitation(layer, fog_density=density, fog_base=220, fog_height=10,
                          fog_variation=0, fog_albedo=0)
        renderer.reset_accumulation()
        for _ in range(spp):
            renderer.render(0)
        image = np.asarray(renderer.get_output_texture()).reshape(h, w, 4)
        return float(image[:, :, :3].mean())

    thin = measure(0.0001)
    # The camera is 780 m below the cloud base. Even the vertical ray
    # traverses at least four optical depths of this absorbing ground fog.
    thick = measure(0.4)
    assert thin > 0.001 and thick < 0.05 * thin, (thin, thick)
