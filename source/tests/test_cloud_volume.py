"""Small in-memory DXR regression for cloud descriptor updates."""

import numpy as np


def test_cloud_primvar_edits_reach_gpu():
    from render_clouds import _build_render_graph, _build_scene
    from ruzino_weather import animate_cloud
    import hd_RUZINO_py as renderer

    stage = _build_scene("daylight")
    root = stage.GetRootLayer()
    assert root.anonymous
    # Start with the small default box below the camera. Expanding it
    # to the authored cloud layer must update the acceleration structure.
    bounds = [stage.GetAttributeAtPath(f"/CloudLayer.primvars:bounds{axis}")
              for axis in ("Min", "Max")]
    authored = [attr.Get() for attr in bounds]
    for attr in bounds:
        attr.Clear()
    width, height, spp = 96, 54, 4
    hydra = renderer.HydraRenderer(root.identifier, width, height)
    _build_render_graph(hydra, spp)
    density = stage.GetAttributeAtPath("/CloudLayer.primvars:densityScale")
    coverage = stage.GetAttributeAtPath("/CloudLayer.primvars:coverage")
    mode = stage.GetAttributeAtPath("/CloudLayer.primvars:volumeType")

    def render(time_code=0.0):
        hydra.reset_accumulation()
        for _ in range(spp):
            hydra.render(time_code)
        rgba = np.asarray(hydra.get_output_texture()).reshape(height, width, 4)
        assert np.isfinite(rgba).all()
        return rgba[:, :, :3]

    initial = render()
    for attr, value in zip(bounds, authored):
        attr.Set(value)
    cloudy = render()
    density.Set(0.0)
    sky = render()
    assert sky.mean() > 0.05
    assert np.abs(initial - sky).mean() < 0.01
    assert np.abs(cloudy - sky).mean() > 0.04

    # With the same AABB, changing just coverage must restore the gaps.
    density.Set(0.06)
    coverage.Set(1.0)
    clear = render()
    assert np.abs(clear - sky).mean() < 0.01
    coverage.Set(0.2)
    restored = render()
    assert np.abs(restored - cloudy).mean() < np.abs(restored - sky).mean()

    # DXR reads the same weather clock and wind as the raster preview.
    animate_cloud(stage.GetPrimAtPath("/CloudLayer"), start=0, end=1, seconds=45)
    assert np.abs(render(1.0) - restored).mean() > 0.025

    # Delta tracking must also transmit the sky at zero extinction.
    mode.Set("cloud_unbiased")
    density.Set(0.0)
    assert np.abs(render() - sky).mean() < 0.01
    density.Set(0.02)
    assert np.abs(render() - sky).mean() > 0.01
