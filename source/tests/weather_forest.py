"""Deterministic, asset-free USD scene for the rain and height fog demo."""
from math import cos, sin, tau
from random import Random

import numpy as np
from pxr import Gf, Sdf, UsdGeom, UsdLux, UsdShade

from render_clouds import _look_at
from ruzino_weather import animate_cloud, set_precipitation


class Batch:
    """One flat-shaded USD mesh per material, including all repeated parts."""
    def __init__(self):
        self.vertices = []

    def quad(self, a, b, c, d):
        self.vertices.extend((a, b, c, a, c, d))

    def tube(self, x, y, z, r, top, height, sides=8):
        for i in range(sides):
            a, b = tau * i / sides, tau * (i + 1) / sides
            self.quad((x+r*cos(a), y, z+r*sin(a)), (x+top*cos(a), y+height, z+top*sin(a)),
                      (x+top*cos(b), y+height, z+top*sin(b)), (x+r*cos(b), y, z+r*sin(b)))

    def box(self, x, y, z, w, h, d):
        a, b, c = w / 2, h / 2, d / 2
        v = [(x+i*a, y+j*b, z+k*c) for k in (-1, 1) for j in (-1, 1) for i in (-1, 1)]
        for face in ((4,5,7,6), (1,0,2,3), (6,7,3,2), (0,1,5,4), (5,1,3,7), (0,4,6,2)):
            self.quad(*(v[i] for i in face))

    def write(self, stage, name, color, glow=(0, 0, 0), roughness=0.82):
        mesh = UsdGeom.Mesh.Define(stage, "/Forest/" + name)
        pts = np.asarray(self.vertices, dtype=np.float32)
        mesh.CreatePointsAttr().Set(pts)
        mesh.CreateFaceVertexIndicesAttr().Set(np.arange(len(pts), dtype=np.int32))
        mesh.CreateFaceVertexCountsAttr().Set([3] * (len(pts) // 3))
        normal = np.cross(pts[1::3] - pts[::3], pts[2::3] - pts[::3])
        normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-8)
        mesh.CreateNormalsAttr().Set(normal.repeat(3, axis=0))
        mesh.SetNormalsInterpolation("vertex")
        mesh.CreateSubdivisionSchemeAttr().Set("none")
        mesh.CreateDoubleSidedAttr().Set(True)
        mat = UsdShade.Material.Define(stage, "/Looks/" + name)
        shader = UsdShade.Shader.Define(stage, "/Looks/" + name + "/Surface")
        shader.CreateIdAttr("UsdPreviewSurface")
        shader.CreateInput("diffuseColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*color))
        shader.CreateInput("emissiveColor", Sdf.ValueTypeNames.Color3f).Set(Gf.Vec3f(*glow))
        shader.CreateInput("roughness", Sdf.ValueTypeNames.Float).Set(roughness)
        mat.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), "surface")
        UsdShade.MaterialBindingAPI.Apply(mesh.GetPrim()).Bind(mat)


def rain_forest(stage, duration, speed):
    rng = Random(43)
    cloud = stage.GetPrimAtPath("/CloudLayer")
    animate_cloud(cloud, start=0, end=duration, seconds=duration*speed, wind=(2.2, 0, -0.6))
    set_precipitation(cloud, rain=0.87, fog_density=0.047, fog_height=12)
    cloud.GetAttribute("primvars:coverage").Set(0.075)
    stage.GetAttributeAtPath("/Camera.xformOp:transform").Set(
        _look_at((0.28, 1.58, 6.5), (-0.4, 2.0, -17)))
    stage.GetAttributeAtPath("/Camera.focalLength").Set(30)
    stage.GetAttributeAtPath("/Sky.inputs:intensity").Set(0.86)
    stage.GetAttributeAtPath("/Sun.inputs:intensity").Set(0.85)
    stage.GetAttributeAtPath("/Sun.inputs:color").Set(Gf.Vec3f(0.44, 0.67, 0.89))
    bark, leaf, ground, metal, glass = (Batch() for _ in range(5))
    boards = [Batch() for _ in range(3)]
    ground.box(0, -0.43, -66, 200, 0.12, 160)
    for i in range(250):
        boards[rng.randrange(3)].box(0, -0.056, 7 - i * 0.26, 2.84, 0.11, 0.249)
    for side in (-1, 1):
        for i in range(24):
            z = 6 - i * 2.7
            bark.box(1.43*side, 0.2, z, 0.14, 1.64, 0.14)
        for y in (0.41, 0.94):
            bark.box(1.43*side, y, -24, 0.115, 0.105, 64)
        # Staggered firs with separate silhouettes and ragged drooping boughs.
        for k in range(104):
            z = rng.uniform(-88, 3)
            x = side * rng.uniform(3.0, 8.0 + 0.44 * abs(z))
            h = rng.uniform(6.0, 22.0)
            bark.tube(x, -0.4, z, h*0.017, 0.025, h, 7)
            for level in range(10):
                y = h * (0.19 + level * 0.084)
                radius = h * (0.14 - 0.012*level) * rng.uniform(0.8, 1.1)
                phase = rng.random() * tau
                for j in range(13):
                    a = j * tau / 13 + phase
                    r = radius * rng.uniform(0.58, 1.16)
                    tip = (x + r*cos(a), y - r*rng.uniform(0.08, 0.48), z + r*sin(a))
                    def flank(angle):
                        return (x + 0.62*r*cos(angle), y, z + 0.62*r*sin(angle))
                    leaf.quad((x, y + h*0.10, z), flank(a-0.39), tip, flank(a+0.39))
    for i in range(5):
        x, z = (-1.44 if i % 2 == 0 else 1.44), 1.4 - i*8
        metal.tube(x, 0, z, 0.065, 0.041, 2.52)
        metal.tube(x, 2.34, z, 0.16, 0.16, 0.085)
        glass.tube(x, 2.425, z, 0.117, 0.145, 0.36)
        metal.tube(x, 2.785, z, 0.225, 0.015, 0.16)
        metal.tube(x, 2.76, z, 0.229, 0.229, 0.035)
        for sign in (-1, 1):
            metal.tube(x + 0.122*sign, 2.41, z + 0.053, 0.012, 0.013, 0.38)
        lamp = UsdLux.SphereLight.Define(stage, f"/Lantern{i}")
        lamp.AddTranslateOp().Set(Gf.Vec3d(x, 2.60, z))
        lamp.CreateRadiusAttr(0.14)
        lamp.CreateColorAttr(Gf.Vec3f(1.0, 0.49, 0.14))
        lamp.CreateIntensityAttr(44)
    glass.write(stage, "Glass", (0.5, 0.23, 0.06), (1.4, 0.57, 0.13))
    metal.write(stage, "Iron", (0.032, 0.035, 0.038))
    bark.write(stage, "Bark", (0.087, 0.064, 0.049))
    leaf.write(stage, "Needles", (0.022, 0.084, 0.068))
    ground.write(stage, "Soil", (0.024, 0.035, 0.037))
    for i, planks in enumerate(boards):
        planks.write(stage, f"Deck{i}", (0.13 + i*0.018, 0.109 + i*0.015, 0.084 + i*0.011),
                     roughness=0.23 + 0.04*i)
    return stage
