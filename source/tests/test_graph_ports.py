"""Stage ports, composed USD inputs and incremental graph execution."""
from pathlib import Path

from conftest import TEST_OUTPUT_DIR
from pxr import Gf, Sdf, Usd
import stage_py
from ruzino_graph import RuzinoGraph


def graph():
    return (RuzinoGraph().loadConfiguration("geometry_nodes.json")
            .loadConfiguration("basic_nodes.json"))


def publish(g, node, pin, name, legacy=False):
    sink = g.createNode("publish_geometry" if legacy else "publish_output",
                        {"Port": name})
    g.addEdge(node, pin, sink, "Geometry" if legacy else "Value")
    return sink


def reader(source, name, *, legacy=False):
    g = graph()
    node = g.createNode("object_info" if legacy else "get_output",
                        {"Prim Path": source, "Port": name})
    publish(g, node, "Geometry" if legacy else "Value", "result")
    return g


def create_stage(name, programs):
    directory = Path(TEST_OUTPUT_DIR) / "graph_ports"
    directory.mkdir(exist_ok=True, parents=True)
    path = directory / (name + ".usdc")
    stage = Usd.Stage.CreateInMemory()
    for key, program in programs.items():
        prim = stage.DefinePrim("/" + key, "Xform")
        prim.CreateAttribute("node_json", Sdf.ValueTypeNames.String).Set(program.serialize())
        prim.CreateAttribute("graph:static", Sdf.ValueTypeNames.Bool).Set(True)
        prim.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)
    assert stage.GetRootLayer().Export(str(path))
    driver = stage_py.Stage(str(path))
    driver.save_on_destruct = False
    return driver


def counts(driver, *paths):
    return tuple(driver.graph_cook_count("/" + p) for p in paths)


def test_parameter_edits_invalidate_only_consumed_ports():
    g = graph()
    level = g.createNode("float", {"in_value": .5})
    publish(g, level, "out_value", "level")
    curve = g.createNode("geometry_formula", {"X": "a*u", "A": 1.0})
    publish(g, curve, "Geometry", "line")
    driver = create_stage("independent", {
        "Source": g,
        "Scalar": reader("/Source", "level"),
        "Curve": reader("/Source", "line", legacy=True),
        "Chain": reader("/Scalar", "result"),
    })
    stage = driver.get_pxr_stage()
    source = stage.GetAttributeAtPath("/Source.node_json")

    def step(expected):
        driver.tick(1 / 60)
        for name in ("Source", "Scalar", "Curve", "Chain"):
            assert not driver.graph_cook_error("/" + name)
        assert counts(driver, "Source", "Scalar", "Curve", "Chain") == expected
        return driver.graph_outputs("/Source")

    first = step((1, 1, 1, 1))
    assert first["level"]["can_export"] and not first["line"]["can_export"]
    assert step((1, 1, 1, 1)) == first
    g.setSocketDefault(level, "in_value", .75)
    source.Set(g.serialize())
    second = step((2, 2, 1, 2))
    assert second["line"] == first["line"] and second["level"] != first["level"]
    g.setSocketDefault(curve, "A", 2.)
    source.Set(g.serialize())
    third = step((3, 2, 2, 2))
    assert third["level"] == second["level"] and third["line"] != second["line"]
    # Explicit export is a snapshot. It neither feeds back nor authors
    # intermediate geometry, and respects the current USD edit target.
    assert not driver.export_graph_output("/Source", "line", "outputs:line")
    assert not driver.export_graph_output("/Source", "level", "inputs:level")
    assert not stage.GetAttributeAtPath("/Source.outputs:level")
    with Usd.EditContext(stage, stage.GetSessionLayer()):
        assert driver.export_graph_output("/Chain", "result", "outputs:level")
    assert stage.GetAttributeAtPath("/Chain.outputs:level").Get() == .75
    assert not stage.GetRootLayer().GetAttributeAtPath("/Chain.outputs:level")
    step((3, 2, 2, 2))


def test_usd_composition_relationship_retarget_time_and_recovery():
    g = graph()
    for name in ("rain", "wind"):
        value = g.createNode("usd_input", {"Attribute": "inputs:" + name})
        publish(g, value, "Value", name)
    drv = create_stage("composed", {
        "A": g, "B": g,
        "Rain": reader("graph:source:weather", "rain"),
        "Wind": reader("/A", "wind"),
    })
    s = drv.get_pxr_stage()
    for name, level in (("A", .25), ("B", .75)):
        prim = s.GetPrimAtPath("/" + name)
        prim.CreateAttribute("inputs:rain", Sdf.ValueTypeNames.Float).Set(level)
        prim.CreateAttribute("inputs:wind", Sdf.ValueTypeNames.Float3).Set(Gf.Vec3f(1, 2, 3))
    rel = s.GetPrimAtPath("/Rain").CreateRelationship("graph:source:weather")
    rel.SetTargets(["/A"])
    rain = s.GetAttributeAtPath("/A.inputs:rain")

    def step(expected):
        drv.tick(1 / 60)
        assert counts(drv, "A", "B", "Rain", "Wind") == expected

    step((1, 1, 1, 1))
    assert drv.export_graph_output("/Wind", "result", "outputs:direction")
    assert s.GetAttributeAtPath("/Wind.outputs:direction").Get() == Gf.Vec3f(1, 2, 3)
    with Usd.EditContext(s, s.GetSessionLayer()):
        rain.Set(.5)
    step((2, 1, 2, 1))
    rain.Set(.1)  # masked by the stronger session layer
    step((2, 1, 2, 1))
    with Usd.EditContext(s, s.GetSessionLayer()):
        rain.Clear()
    step((3, 1, 3, 1))
    rel.SetTargets(["/B"])
    step((3, 1, 4, 1))
    assert drv.export_graph_output("/Rain", "result", "outputs:rain")
    assert s.GetAttributeAtPath("/Rain.outputs:rain").Get() == .75
    s.GetAttributeAtPath("/B.inputs:rain").Set(.75, 0.)
    s.GetAttributeAtPath("/B.inputs:rain").Set(.25, 2.)
    drv.set_render_time(1.)
    step((3, 2, 5, 1))
    assert s.GetAttributeAtPath("/Rain.outputs:rain").Get() == .75
    assert drv.export_graph_output("/Rain", "result", "outputs:rain")
    assert s.GetAttributeAtPath("/Rain.outputs:rain").Get() == .5
    rel.SetTargets(["/A", "/B"])
    step((3, 2, 5, 1))
    assert "exactly one" in drv.graph_cook_error("/Rain")
    assert not drv.graph_outputs("/Rain")
    rel.SetTargets(["/A"])
    step((3, 2, 6, 1))
    assert not drv.graph_cook_error("/Rain")


def test_port_presence_type_safety_and_atomic_recovery():
    producer = graph()
    n = producer.createNode("float", {"in_value": .125})
    sink = publish(producer, n, "out_value", "amount")
    other = producer.createNode("string", {"in_value": "rain"})
    text = publish(producer, other, "out_value", "label")
    consumer = graph()
    src = consumer.createNode("get_output", {"Prim Path": "/Weather", "Port": "amount"})
    typed = consumer.createNode("float")
    consumer.addEdge(src, "Value", typed, "in_value")
    publish(consumer, typed, "out_value", "result")
    drv = create_stage("failure", {"Weather": producer, "View": consumer})
    s = drv.get_pxr_stage()
    description = s.GetAttributeAtPath("/Weather.node_json")
    drv.tick(.01)
    assert counts(drv, "Weather", "View") == (1, 1)
    producer.setSocketDefault(sink, "Port", "unused")
    description.Set(producer.serialize())
    drv.tick(.01)
    assert "Unpublished output" in drv.graph_cook_error("/View")
    assert not drv.graph_outputs("/View")
    producer.setSocketDefault(text, "Port", "amount")
    description.Set(producer.serialize())
    drv.tick(.01)
    assert "does not match" in drv.graph_cook_nodes("/View")[src.node_id]["error"]
    assert not drv.export_graph_output("/View", "result", "outputs:bad")
    producer.setSocketDefault(sink, "Port", "amount")
    description.Set(producer.serialize())
    drv.tick(.01)
    assert "unique" in drv.graph_cook_error("/Weather")
    assert "Upstream graph failed" in drv.graph_cook_error("/View")
    assert not drv.graph_outputs("/Weather")
    producer.setSocketDefault(text, "Port", "label")
    description.Set(producer.serialize())
    drv.tick(.01)
    assert counts(drv, "Weather", "View") == (4, 2)
    assert drv.export_graph_output("/View", "result", "outputs:recovered")
    assert s.GetAttributeAtPath("/View.outputs:recovered").Get() == .125
    description.Set("{")
    drv.tick(.01)
    assert drv.graph_cook_error("/Weather") and not drv.graph_outputs("/View")
    description.Set(producer.serialize())
    drv.tick(.01)
    assert not drv.graph_cook_error("/View")


def test_existing_types_and_usd_snapshot_round_trip():
    g = graph()
    values = {"int": 5, "bool": True, "string": "雨林"}
    for kind, value in values.items():
        publish(g, g.createNode(kind, {"in_value": value}), "out_value", kind)
    publish(g, g.createNode("create_float3f", {"X": 1., "Y": 2., "Z": 3.}),
            "Buffer", "direction")
    values["direction"] = Gf.Vec3f(1., 2., 3.)
    drv = create_stage("roundtrip", {"Source": g, **{
        kind: reader("/Source", kind) for kind in values}})
    drv.tick(.01)
    s = drv.get_pxr_stage()
    for kind, value in values.items():
        assert not drv.graph_cook_error("/" + kind)
        assert drv.export_graph_output("/" + kind, "result", "outputs:snapshot")
        assert s.GetAttributeAtPath(f"/{kind}.outputs:snapshot").Get() == value
    # A pre-existing animated destination must never be overwritten.
    keyed = s.GetPrimAtPath("/int").CreateAttribute("outputs:keyed", Sdf.ValueTypeNames.Int)
    keyed.Set(8, 1.)
    assert not drv.export_graph_output("/int", "result", "outputs:keyed")
    assert keyed.Get(1.) == 8 and keyed.Get() is None
    copy = Path(TEST_OUTPUT_DIR) / "graph_ports" / "reloaded.usdc"
    assert s.GetRootLayer().Export(str(copy))
    other = stage_py.Stage(str(copy))
    other.save_on_destruct = False
    other.tick(.01)
    for kind, value in values.items():
        assert other.graph_cook_count("/" + kind) == 1
        assert other.get_pxr_stage().GetAttributeAtPath(
            f"/{kind}.outputs:snapshot").Get() == value


def test_subtree_resync_and_fresh_driver_same_path():
    source = graph()
    value = source.createNode("int", {"in_value": 3})
    publish(source, value, "out_value", "value")
    driver = create_stage("resync", {
        "Group/Source": source, "View": reader("/Group/Source", "value")})
    s = driver.get_pxr_stage()
    driver.tick(.01)
    first = driver.graph_outputs("/Group/Source")["value"]["revision"]
    assert s.RemovePrim("/Group")
    driver.tick(.01)
    assert "Missing static graph" in driver.graph_cook_error("/View")
    assert not driver.graph_outputs("/View")
    prim = s.DefinePrim("/Group/Source", "Xform")
    prim.CreateAttribute("graph:static", Sdf.ValueTypeNames.Bool).Set(True)
    prim.CreateAttribute("Animatable", Sdf.ValueTypeNames.Bool).Set(True)
    desc = prim.CreateAttribute("node_json", Sdf.ValueTypeNames.String)
    driver.tick(.01)
    assert "Missing node_json" in driver.graph_cook_error("/Group/Source")
    desc.Set(source.serialize())
    driver.tick(.01)
    assert driver.graph_outputs("/Group/Source")["value"]["revision"] != first
    assert counts(driver, "Group/Source", "View") == (1, 2)
    assert not driver.graph_cook_error("/View")
