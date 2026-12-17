"""An opaque foreground mesh must clip the volume march at its world position."""
import numpy as np

from render_weather import make_scene, preview_graph
from pxr import UsdGeom
import hd_RUZINO_py as hd


def test_foreground_blocks_clouds():
    stage = make_scene("cumulus", 1, 1, False)
    # Separate draws must use distinct instance slots, even when the same
    # descriptor set stays bound. Leave an opening between the two walls.
    for path, a, b in (("/Left", -200, -13), ("/Right", 25, 200)):
        wall = UsdGeom.Mesh.Define(stage, path)
        wall.CreatePointsAttr().Set([(a, 150, 3100), (b, 150, 3100),
                                     (b, 370, 3100), (a, 370, 3100)])
        wall.CreateFaceVertexCountsAttr().Set([4])
        wall.CreateFaceVertexIndicesAttr().Set([0, 1, 2, 3])
        wall.CreateDoubleSidedAttr().Set(True)
        wall.CreateNormalsAttr().Set([(0, 0, 1)] * 4)
        wall.SetNormalsInterpolation("vertex")
    width, height = 128, 72
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, width, height)
    preview_graph(renderer, raster=True, diagnostics=True)
    renderer.render(0)
    data = np.asarray(renderer.get_output_texture()).reshape(height, width, 4)
    assert np.isfinite(data).all()
    assert data[:, :32, 1].max() == 0
    assert data[:, -32:, 1].max() == 0
    assert data[:, 48:80, 1].mean() > 0.1
