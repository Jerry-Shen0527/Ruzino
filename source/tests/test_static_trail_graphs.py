"""Exercise native Stage scheduling and USD snapshots with real node DLLs."""
import json
from pathlib import Path

import numpy as np
import pytest
from pxr import UsdGeom
from conftest import TEST_OUTPUT_DIR
from procedural_trail import build, graph_stage, partition, new_graph
from test_procedural_trail import mesh


def update_input(scene, owner, label, name, value):
    attr = scene.GetAttributeAtPath(f"/Trail/{owner}.node_json")
    data = json.loads(attr.Get())
    key = next(k for k, v in data["labels"].items() if v == label)
    node = data["nodes_info"][key]
    inputs = [data["sockets_info"][str(k)] for k in node["inputs"].values()]
    next(p for p in inputs if p["identifier"] == name)["value"] = value
    attr.Set(json.dumps(data))


def test_stage_dag_incremental_cycle_and_recovery():
    folder = Path(TEST_OUTPUT_DIR)/"static_trail_graphs"
    folder.mkdir(parents=True, exist_ok=True)
    graphs = partition(build(trees=24))
    assert len(graphs) == 11
    driver = graph_stage(graphs, folder)
    live = driver.get_pxr_stage()

    def counts():
        return {name: driver.graph_cook_count("/Trail/"+name) for name in graphs}

    def recook():
        before = counts()
        driver.tick(1./60)
        return {k for k, v in counts().items() if v != before[k]}

    def points():
        return np.array(live.GetAttributeAtPath("/Trail/Boardwalk/Deck.points").Get())

    assert set(counts().values()) == {1}
    assert recook() == set()
    assert np.max(points()[:, 0]) > 5.
    rail = UsdGeom.Mesh.Get(live, "/Trail/Railings/RailL")
    normals = np.asarray(rail.GetNormalsAttr().Get()).reshape(-1,4,3)
    assert (np.linalg.norm(normals[:, 0]-normals[:, 3], axis=1) > .02).all()
    assert live.GetAttributeAtPath("/Trail/Forest/Leaf0/Prototype.primvars:rzNeedles").Get() == 1
    update_input(live, "Trees0", "Spruce 0", "Fullness", 1.2)
    assert recook() == {"Trees0", "Forest"}
    update_input(live, "Guide", "Trail centreline", "A", 0.)
    assert recook() == {"Guide", "Boardwalk", "Railings", "Lanterns", "Terrain", "Forest"}
    assert np.abs(points()[:, 0]).max() < 1.23
    # A bad reference must neither use yesterday's cache nor recurse forever.
    port = "Trail centreline / Geometry"
    for bad, reason in [("/Trail/Boardwalk", "cycle"), ("/Missing", "Missing")]:
        update_input(live, "Boardwalk", port, "Prim Path", bad)
        assert recook() == set()
        assert reason in driver.graph_cook_error("/Trail/Boardwalk")
    update_input(live, "Boardwalk", port, "Prim Path", "/Trail/Guide")
    assert recook() == {"Boardwalk"}
    assert not driver.graph_cook_error("/Trail/Boardwalk")


def test_boardwalk_editor_execution_and_diagnostics():
    folder = Path(TEST_OUTPUT_DIR) / "static_trail_graphs" / "editor"
    folder.mkdir(parents=True, exist_ok=True)
    graphs = partition(build(trees=24))
    driver = graph_stage({k: graphs[k] for k in ("Guide", "Boardwalk")}, folder)
    scene = driver.get_pxr_stage()
    guide, deck = "/Trail/Guide", "/Trail/Boardwalk"
    port = "Trail centreline / Geometry"
    attr = scene.GetAttributeAtPath(deck + ".node_json")
    source = attr.Get()
    original = json.loads(source)
    reader = int(next(k for k, v in original["labels"].items() if v == port))

    def tick():
        driver.tick(1. / 60)
        return driver.graph_cook_nodes(deck)

    def counts():
        return driver.graph_cook_count(guide), driver.graph_cook_count(deck)

    states = tick()
    assert states[reader]["upstream"] == guide and states[reader]["port"] == port
    assert all(n["required"] and not n["error"] for n in states.values())
    assert not any(n["error"] for n in driver.graph_cook_nodes(guide).values())

    # Editor reload renumbers links. Moving the canvas or selecting a node
    # cannot invalidate the geometry cache, even on that first save.
    editor = new_graph().deserialize(source)
    layout = json.loads(editor.serialize())
    layout["view"] = {"zoom": 1.5}
    attr.Set(json.dumps(layout))
    assert tick() == states
    assert counts() == (1, 1)

    extra = editor.createNode("object_info", {"Prim Path": "/Missing"})
    attr.Set(editor.serialize())
    assert not tick()[extra.node_id]["required"]
    assert not driver.graph_cook_error(deck)
    attr.Set(source)
    assert tick() == states
    assert counts() == (1, 3)

    assert driver.request_graph_cook(deck)
    assert tick() == states and counts() == (1, 4)
    assert driver.request_graph_cook(guide)
    assert tick() == states and counts() == (2, 5)
    assert not driver.request_graph_cook("/Trail")

    # A real port error marks Object Info, not the first downstream array.
    update_input(scene, "Boardwalk", port, "Port", "Unknown")
    broken = tick()
    assert "Unpublished geometry" in broken[reader]["error"]
    assert broken[reader]["primary_error"]
    assert sum(n["missing_input"] for n in broken.values()) == 6
    assert "Object Info" in driver.graph_cook_error(deck)
    assert tick() == broken and counts() == (2, 5)

    # A scheduler error replaces the old execution errors, then clears.
    update_input(scene, "Boardwalk", port, "Prim Path", deck)
    blocked = tick()
    assert "cycle" in blocked[reader]["error"]
    assert sum(bool(n["error"]) for n in blocked.values()) == 1
    attr.Set(source)
    assert tick() == states and counts() == (2, 6)

    # An upstream failure must not leave yesterday's published port usable.
    update_input(scene, "Guide", port, "Port", "")
    blocked = tick()
    assert guide in blocked[reader]["error"]
    assert driver.graph_cook_error(guide)
    assert counts() == (2, 6)
    update_input(scene, "Guide", port, "Port", port)
    assert tick() == states and counts() == (3, 7)
    assert not driver.graph_cook_error(deck)


@pytest.mark.parametrize("mode", ["auto", "smooth", "flat", "preserve"])
def test_shading_angle(mode):
    g = new_graph()
    sheet = g.createNode("geometry_formula", {
        "Mode": "mesh", "U Count": 3, "V Count": 2, "X": "min(i,1)",
        "Z": "max(i-1,0)", "Y": "v"})
    node = g.createNode("mesh_shading", {"Mode": mode, "Angle": 40.})
    g.addEdge(sheet, "Geometry", node, "Mesh")
    m = mesh(g, node)
    normals = np.asarray(m.get_normals())
    if mode == "preserve":
        assert not normals.size
        return
    assert len(normals) == 8
    np.testing.assert_allclose(np.linalg.norm(normals, axis=1), 1., atol=1e-6)
    ids = np.asarray(m.get_face_vertex_indices())
    common = normals[ids == 1]
    assert len(common) == 2
    assert np.allclose(*common) == (mode == "smooth")


def test_tree_coverage_tag_and_legacy_mode():
    g = new_graph()
    n = g.createNode("tree_conifer", {"Seed": 72, "Detail": 2})
    cards = mesh(g, n, "Leaf Mesh")
    assert len(cards.get_vertex_scalar_quantity("rzNeedles")) == len(cards.get_vertices())
    count = len(cards.get_face_vertex_counts())
    g.setSocketDefault(n, "Needle Cards", False)
    legacy = mesh(g, n, "Leaf Mesh")
    assert not len(legacy.get_vertex_scalar_quantity("rzNeedles"))
    assert len(legacy.get_face_vertex_counts()) > count
