"""The four TreeGen masks must punch matching holes with and without OMM."""
import numpy as np
from renderer_test_support import _prepare_env, _build_render_graph


def test_needle_primary_coverage(monkeypatch):
    _, binary_dir = _prepare_env()
    import hd_RUZINO_py as renderer
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

    def render(mode):
        monkeypatch.setenv("RZ_FOLIAGE_OMM", mode)
        stage = Usd.Stage.CreateInMemory()
        cam = UsdGeom.Camera.Define(stage, "/Camera")
        cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 4))
        cam.GetFocalLengthAttr().Set(36.)
        cam.GetHorizontalApertureAttr().Set(36.)
        cam.GetVerticalApertureAttr().Set(9.)
        UsdLux.DistantLight.Define(stage, "/Key").CreateIntensityAttr(3.)
        mesh = UsdGeom.Mesh.Define(stage, "/Sprays")
        mesh.CreatePointsAttr([Gf.Vec3f(i+x, y, 0) for i in range(-2, 2)
                               for x, y in [(.05, -.45), (.95, -.45), (.05, .45)]])
        mesh.CreateFaceVertexIndicesAttr(list(range(12)))
        mesh.CreateFaceVertexCountsAttr([3]*4)
        mesh.CreateSubdivisionSchemeAttr("none")
        UsdGeom.PrimvarsAPI(mesh).CreatePrimvar("rzNeedles", Sdf.ValueTypeNames.Int,
                                                UsdGeom.Tokens.constant).Set(1)
        mat = UsdShade.Material.Define(stage, "/Green")
        shader = UsdShade.Shader.Define(stage, "/Green/Surface")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(.01,.8,.01))
        mat.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)
        hydra = renderer.HydraRenderer(stage.GetRootLayer().identifier, 512, 128)
        _build_render_graph(hydra, binary_dir, 4)
        for _ in range(4):
            hydra.render(0)
        return np.asarray(hydra.get_output_texture()).reshape(128,512,4)[:, :, 1].copy()

    fallback = render("0")
    native = render("1")
    for image in (fallback, native):
        assert np.isfinite(image).all() and image.max() > .05
        for patch in np.split(image, 4, axis=1):
            # A solid triangle would cover 40.5% of the tile.
            coverage = np.mean(patch / image.max())
            assert .05 < coverage < .33, coverage
    assert np.mean(np.abs(fallback-native)) < .001
