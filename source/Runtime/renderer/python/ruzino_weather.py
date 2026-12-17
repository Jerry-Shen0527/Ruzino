"""USD weather authoring and render graph helpers. Y up, metres, seconds."""

import math

from pxr import Gf, Sdf, UsdGeom, UsdVol


def animate_cloud(prim, *, start, end, seconds, wind=(18, 0, 4), evolution=0.018):
    """Map two USD time codes to elapsed weather seconds on a cloud volume.

    Only the clock is keyed. A different interval on an already keyed clock
    must be explicitly edited by the caller to avoid stale or lost keys.
    """
    if not prim or not prim.IsA(UsdVol.Volume):
        raise ValueError("Expected a UsdVol.Volume prim")
    if len(wind) != 3 or wind[1] != 0:
        raise ValueError("Expected a horizontal (x, 0, z) wind in metres/second")
    if not all(map(math.isfinite, (start, end, seconds, evolution, *wind))):
        raise ValueError("Weather parameters must be finite")
    if end <= start or seconds < 0:
        raise ValueError("Expected end > start and nonnegative weather seconds")
    api = UsdGeom.PrimvarsAPI(prim)
    kind = api.GetPrimvar("volumeType")
    if not kind or kind.Get() not in ("cloud", "cloud_unbiased"):
        raise ValueError("Set volumeType to cloud or cloud_unbiased first")
    clock = api.GetPrimvar("weatherTime")
    if clock and set(clock.GetAttr().GetTimeSamples()) - {start, end}:
        raise ValueError("Existing weatherTime samples outside the requested endpoints")
    types = Sdf.ValueTypeNames
    api.CreatePrimvar("windVelocity", types.Float3).Set(Gf.Vec3f(*wind))
    api.CreatePrimvar("evolutionRate", types.Float).Set(evolution)
    clock = api.CreatePrimvar("weatherTime", types.Float)
    clock.Set(0.0, start)
    clock.Set(float(seconds), end)


def set_precipitation(prim, *, rain=0.0, fog_density=0.0, fog_height=12.0, fog_base=0.0,
                      fog_albedo=0.94, fog_g=0.45, fog_variation=1.0):
    """Author precipitation and height fog on a cloud layer. Units are metres."""
    if not prim or not prim.IsA(UsdVol.Volume):
        raise ValueError("Expected a UsdVol.Volume prim")
    api = UsdGeom.PrimvarsAPI(prim)
    kind = api.GetPrimvar("volumeType")
    if not kind or kind.Get() not in ("cloud", "cloud_unbiased"):
        raise ValueError("Set volumeType to cloud or cloud_unbiased first")
    fields = {"rainIntensity": rain, "fogDensity": fog_density,
              "fogHeight": fog_height, "fogBase": fog_base,
              "fogAlbedo": fog_albedo, "fogPhaseG": fog_g, "fogVariation": fog_variation}
    if not (0 <= fog_albedo <= 1 and -0.99 <= fog_g <= 0.99 and 0 <= fog_variation <= 1):
        raise ValueError("Use albedo and variation in [0, 1], HG g in [-0.99, 0.99]")
    if (not all(map(math.isfinite, fields.values())) or not 0 <= rain <= 1
            or fog_density < 0 or fog_height < 0.01):
        raise ValueError("Use rain in [0, 1], fog density >= 0 and height >= 0.01")
    for name, value in fields.items():
        api.CreatePrimvar(name, Sdf.ValueTypeNames.Float).Set(float(value))


def add_weather_pass(tree, *, color=None, position=None):
    """Insert before tonemapping. Pass output sockets or omit both for sky."""
    if (color is None) != (position is None):
        raise ValueError("Provide Color and Position together")
    node = tree.add_node("weather_composite")
    if node is None:
        raise RuntimeError("Build node_weather_composite and refresh render_nodes.json")
    if color is not None:
        tree.add_link(color, node.get_input_socket("Color"))
        tree.add_link(position, node.get_input_socket("Position"))
    return node
