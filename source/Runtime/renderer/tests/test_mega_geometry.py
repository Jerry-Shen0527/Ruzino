"""Trace marked meshes with both hardware switches and portable fallback."""
import numpy as np
from renderer_test_support import _prepare_env, _build_render_graph


def _render(monkeypatch, enabled, tubes=False, irregular=False):
    _, binary = _prepare_env()
    import hd_RUZINO_py as hd
    from pxr import Usd, UsdGeom, UsdLux, UsdShade, Sdf, Gf
    for name in ("RZ_TREE_LSS", "RZ_TERRAIN_CLAS"):
        monkeypatch.setenv(name, str(int(enabled)))
    stage = Usd.Stage.CreateInMemory()
    cam = UsdGeom.Camera.Define(stage, "/Camera")
    cam.AddTranslateOp().Set(Gf.Vec3d(0, 0, 4))
    cam.GetFocalLengthAttr().Set(36.)
    cam.GetHorizontalApertureAttr().Set(36.)
    cam.GetVerticalApertureAttr().Set(36.)
    UsdLux.DistantLight.Define(stage, "/Light").CreateIntensityAttr(3.)
    mesh = UsdGeom.Mesh.Define(stage, "/Shape")
    mesh.CreateSubdivisionSchemeAttr("none")
    api = UsdGeom.PrimvarsAPI(mesh)
    xyz, faces = [], []
    if tubes:
        ends = []
        for x in (-1., 0., 1.):
            offset = len(xyz)
            ends.extend([(x, -1., 0., .32), (x, 1., 0., .095)])
            for j in range(16):
                a = j * np.pi / 8
                for y, r in ((-1., .32), (1., .095)):
                    xyz.append((x + float(np.cos(a))*r, y, float(np.sin(a))*r))
                p, q = offset + 2*j, offset + 2*((j+1)%16)
                faces.extend([p, p+1, q, q, p+1, q+1])
        api.CreatePrimvar("rzLss", Sdf.ValueTypeNames.Float4Array,
                          UsdGeom.Tokens.constant).Set(ends)
    else:
        # Include nonplanar patches with different per-corner normals to
        # catch a wrong tile, stride or triangle mapping in the hit shader.
        for j in range(17):
            for i in range(17):
                xyz.append(((i-8)*.21, (8-j)*.21, ((i+3*j) % 7)*.035))
                if i < 16 and j < 16:
                    p = j*17+i
                    faces.extend([p, p+17, p+1, p+1, p+17, p+18])
        if irregular:
            faces = faces[3:]  # partial final cluster
        api.CreatePrimvar("rzTerrain", Sdf.ValueTypeNames.Int,
                          UsdGeom.Tokens.constant).Set(1)
        normals = [(.1*(k % 10), 0., 1.) for k in range(len(faces)//3) for _ in range(3)]
        mesh.CreateNormalsAttr(normals)
        mesh.SetNormalsInterpolation(UsdGeom.Tokens.faceVarying)
    mesh.CreatePointsAttr(xyz)
    mesh.CreateFaceVertexIndicesAttr(faces)
    mesh.CreateFaceVertexCountsAttr([3]*(len(faces)//3))
    material = UsdShade.Material.Define(stage, "/Material")
    surface = UsdShade.Shader.Define(stage, "/Material/Surface")
    surface.CreateIdAttr("UsdPreviewSurface")
    surface.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(.16,.54,.21))
    material.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(), "surface")
    UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(material)
    renderer = hd.HydraRenderer(stage.GetRootLayer().identifier, 160, 160)
    _build_render_graph(renderer, binary, 4)
    for _ in range(4):
        renderer.render(0)
    return np.asarray(renderer.get_output_texture()).reshape(160,160,4)[:,:,1].copy()


def test_cluster_source_indices(monkeypatch):
    for irregular in (False, True):
        ref = _render(monkeypatch, False, irregular=irregular)
        actual = _render(monkeypatch, True, irregular=irregular)
        assert np.isfinite(actual).all() and ref.mean() > .02
        assert np.abs(actual-ref).mean() < .002


def test_tapered_segments(monkeypatch):
    for enabled in (False, True):
        pixels = _render(monkeypatch, enabled, tubes=True)
        assert np.isfinite(pixels).all() and pixels.max() > .05
        # Each of the three segments has a wider base than its tip.
        mask = pixels > .04*pixels.max()
        for x in (40, 80, 120):
            column = mask[:, x-16:x+16].sum(axis=1)
            assert min(column[51], column[109]) >= 4
            assert abs(int(column[51])-int(column[109])) > 5
            assert column[80] >= 10
            assert not column[:12].any()
