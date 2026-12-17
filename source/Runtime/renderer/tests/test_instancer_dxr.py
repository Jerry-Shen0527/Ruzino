"""All rows of every instance allocation must be visible to DXR."""
import numpy as np
from renderer_test_support import _build_render_graph, _prepare_env


def test_dxr_gathers_all_instances_of_both_prototypes():
    _, binary_dir = _prepare_env()
    import hd_RUZINO_py as renderer
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade

    stage = Usd.Stage.CreateInMemory()
    camera = UsdGeom.Camera.Define(stage, "/Camera")
    camera.AddTranslateOp().Set(Gf.Vec3d(0, 0, 8))
    camera.GetFocalLengthAttr().Set(36.)
    camera.GetHorizontalApertureAttr().Set(36.)
    camera.GetVerticalApertureAttr().Set(12.)
    UsdLux.DistantLight.Define(stage, "/Key").CreateIntensityAttr(3.)
    inst = UsdGeom.PointInstancer.Define(stage, "/Row")
    paths = []
    for i, color in enumerate([(1, .02, .02), (.02, .02, 1)]):
        cube = UsdGeom.Cube.Define(stage, f"/Row/Box{i}")
        cube.GetSizeAttr().Set(.72)
        mat = UsdShade.Material.Define(stage, f"/Look{i}")
        shader = UsdShade.Shader.Define(stage, f"/Look{i}/Surface")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*color))
        mat.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
        UsdShade.MaterialBindingAPI.Apply(cube.GetPrim()).Bind(mat)
        paths.append(cube.GetPath())
    inst.CreatePrototypesRel().SetTargets(paths)
    inst.CreateProtoIndicesAttr().Set([0, 1, 0, 1, 0, 1])
    inst.CreatePositionsAttr().Set([Gf.Vec3f(i-2.5, 0, 0) for i in range(6)])
    w, h = 192, 64
    hydra = renderer.HydraRenderer(stage.GetRootLayer().identifier, w, h)
    _build_render_graph(hydra, binary_dir, 4)
    for _ in range(4):
        hydra.render(0)
    img = np.asarray(hydra.get_output_texture()).reshape(h, w, 4)
    for i in range(6):
        x = round(w/2 + w*(i-2.5)/(8-.36))
        rgb = img[28:36, x-4:x+4, :3].mean(axis=(0,1))
        assert rgb[i%2*2] > max(.02, 2*rgb[1]), (i, rgb)
