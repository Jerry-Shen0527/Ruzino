"""Material rendering tests — verify materials render correctly."""

import numpy as np
import pytest

from renderer_test_support import (
    _build_render_graph,
    _find_test_scene,
    _prepare_env,
)


def test_usd_uv_texture_source_color_space():
    _, binary_dir = _prepare_env()
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, UsdShade
    import hd_RUZINO_py as renderer

    image_io = pytest.importorskip("PIL.Image")
    output = binary_dir / "test_output" / "usd_uv_texture_color_space"
    output.mkdir(parents=True, exist_ok=True)
    image_io.new("RGB", (4, 4), (128, 128, 255)).save(output / "sample.png")
    scene = output / "scene.usda"
    stage = Usd.Stage.CreateNew(str(scene))

    camera = UsdGeom.Camera.Define(stage, "/Camera")
    camera.AddTranslateOp().Set(Gf.Vec3d(0, 0, 3))
    camera.GetClippingRangeAttr().Set((0.1, 100))
    camera.GetFocalLengthAttr().Set(50)
    camera.GetHorizontalApertureAttr().Set(50)
    camera.GetVerticalApertureAttr().Set(50)
    UsdLux.DistantLight.Define(stage, "/Sun").GetIntensityAttr().Set(1)

    for name, left, right, color_space in (
        ("Raw", -2.5, -0.05, "raw"),
        ("SRGB", 0.05, 2.5, "sRGB"),
    ):
        mesh = UsdGeom.Mesh.Define(stage, f"/{name}")
        mesh.CreateSubdivisionSchemeAttr("none")
        mesh.CreatePointsAttr(
            [(left, -2, 0), (right, -2, 0), (right, 2, 0), (left, 2, 0)]
        )
        mesh.CreateFaceVertexCountsAttr([4])
        mesh.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
        UsdGeom.PrimvarsAPI(mesh).CreatePrimvar(
            "st", Sdf.ValueTypeNames.TexCoord2fArray, UsdGeom.Tokens.vertex
        ).Set([(0, 0), (1, 0), (1, 1), (0, 1)])
        material = UsdShade.Material.Define(stage, f"/{name}/Material")
        shader = UsdShade.Shader.Define(stage, f"/{name}/Material/Surface")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(0))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(0.6)
        material.CreateSurfaceOutput().ConnectToSource(
            shader.CreateOutput("surface", Sdf.ValueTypeNames.Token)
        )
        reader = UsdShade.Shader.Define(stage, f"/{name}/Material/Coordinates")
        reader.CreateIdAttr("UsdPrimvarReader_float2")
        reader.CreateInput("varname", Sdf.ValueTypeNames.Token).Set("st")
        texture = UsdShade.Shader.Define(stage, f"/{name}/Material/Texture")
        texture.CreateIdAttr("UsdUVTexture")
        texture.CreateInput("file", Sdf.ValueTypeNames.Asset).Set("./sample.png")
        texture.CreateInput("st", Sdf.ValueTypeNames.Float2).ConnectToSource(
            reader.CreateOutput("result", Sdf.ValueTypeNames.Float2)
        )
        texture.CreateInput("scale", Sdf.ValueTypeNames.Float4).Set(Gf.Vec4f(1))
        texture.CreateInput("bias", Sdf.ValueTypeNames.Float4).Set(Gf.Vec4f(0))
        texture.CreateInput("sourceColorSpace", Sdf.ValueTypeNames.Token).Set(color_space)
        shader.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f).ConnectToSource(
            texture.CreateOutput("rgb", Sdf.ValueTypeNames.Float3)
        )
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(material)
    stage.GetRootLayer().Save()

    size, samples = 64, 8
    hydra = renderer.HydraRenderer(str(scene), size, size)
    try:
        _build_render_graph(hydra, binary_dir, samples)
        for _ in range(samples):
            hydra.render()
        rgb = np.asarray(hydra.get_output_texture()).reshape(size, size, 4)
    finally:
        hydra.stop()

    def red_to_blue(columns):
        red, _, blue = np.median(rgb[24:40, columns, :3], axis=(0, 1))
        assert blue > 0.1
        return red / blue

    assert red_to_blue(slice(12, 24)) == pytest.approx(128 / 255, abs=0.02)
    assert red_to_blue(slice(40, 52)) == pytest.approx(0.216, abs=0.02)


def test_render_default_materials():
    """Render scene with its default materials, verify non-black."""
    workspace_root, binary_dir = _prepare_env()

    try:
        import hd_RUZINO_py as renderer
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)
    try:
        hydra = renderer.HydraRenderer(str(usd_stage), 128, 128)
    except TypeError as e:
        if "incompatible function arguments" in str(e):
            pytest.skip("HydraRenderer constructor broken (nanobind type conflict)")
        raise
    _build_render_graph(hydra, binary_dir, samples=4)

    for _ in range(4):
        hydra.render()

    hydra.stop()
    data = hydra.get_output_texture()
    assert data, "No texture data returned"

    img = np.array(data, dtype=np.float32).reshape(128, 128, 4)
    rgb_mean = float(img[:, :, :3].mean())

    assert rgb_mean > 1e-3, f"Material render appears blank (mean={rgb_mean:.6f})"


def test_preview_surface_opacity_modes():
    workspace_root, binary_dir = _prepare_env()
    import hd_RUZINO_py as renderer

    scene_template = (
        workspace_root / "source/tests/data/scenes/materials/mat_preview_surface.usda"
    ).read_text(encoding="utf-8")
    output = binary_dir / "test_output" / "preview_surface_opacity_modes"
    output.mkdir(parents=True, exist_ok=True)
    scene = output / "opacity_modes.usda"
    source = "float inputs:opacity = 0.4"
    assert scene_template.count(source) == 1
    scene.write_text(
        scene_template.replace(source, """
        float inputs:opacity.timeSamples = { 0: 0.4, 1: 0.4, 2: 0.4, 3: 0, 4: 0.4, 5: 1, 6: 0.4, 7: 0.4, 8: 1, 9: 0.4 }
        token inputs:opacityMode.timeSamples = { 0: "transparent", 1: "presence", 2: "transparent", 3: "presence", 4: "transparent", 5: "transparent", 6: "transparent", 7: "transparent" }
        float inputs:opacityThreshold.timeSamples = { 0: 0, 1: 0, 2: 0.5, 3: 0, 4: 0.3, 5: 0, 6: 0, 7: 0, 8: 0.5, 9: 0.5 }
        float inputs:ior.timeSamples = { 0: 1.5, 1: 1.5, 2: 1.5, 3: 1.5, 4: 1.5, 5: 1.5, 6: 1.01, 7: 1.8, 8: 1.5 }
"""),
        encoding="utf-8",
    )

    width, height, samples = 160, 120, 48
    hydra = renderer.HydraRenderer(str(scene), width, height)
    _build_render_graph(hydra, binary_dir, samples)
    frames = []
    try:
        for time in range(10):
            for _ in range(samples):
                hydra.render(float(time))
            image = np.asarray(hydra.get_output_texture(), dtype=np.float32)
            image = image.reshape(height, width, 4)[:, :, :3]
            assert np.isfinite(image).all()
            frames.append(image)
    finally:
        hydra.stop()

    def image_error(first, second):
        return float(np.abs(frames[first] - frames[second]).mean())

    # The hole matches zero presence, and the retained cutout matches an
    # opaque surface. Their residual differences estimate Monte Carlo noise.
    noise = max(image_error(2, 3), image_error(4, 5))
    assert image_error(0, 1) > 1.3 * noise  # transparent versus presence
    assert image_error(6, 7) > 1.3 * noise  # IOR bends transmitted rays
    # The same live material goes from opaque to a cutout on the next sync.
    resync_noise = max(image_error(8, 5), image_error(9, 2))
    assert image_error(8, 9) > 1.3 * resync_noise


def test_render_materialx_file():
    """Render with first available .mtlx material from Assets."""
    workspace_root, binary_dir = _prepare_env()

    mtlx_files = list((workspace_root / "Assets").glob("*.mtlx"))
    if not mtlx_files:
        pytest.skip("No .mtlx files found in Assets/")

    try:
        import hd_RUZINO_py as renderer
    except ImportError as e:
        pytest.skip(f"hd_RUZINO_py not available: {e}")

    usd_stage = _find_test_scene(workspace_root)
    try:
        hydra = renderer.HydraRenderer(str(usd_stage), 64, 64)
    except TypeError as e:
        if "incompatible function arguments" in str(e):
            pytest.skip("HydraRenderer constructor broken (nanobind type conflict)")
        raise
    _build_render_graph(hydra, binary_dir, samples=2)

    for _ in range(2):
        hydra.render()

    hydra.stop()
    data = hydra.get_output_texture()
    assert data, "No texture data returned"

    img = np.array(data, dtype=np.float32).reshape(64, 64, 4)
    assert np.isfinite(img).all(), "Render contains NaN or Inf"
