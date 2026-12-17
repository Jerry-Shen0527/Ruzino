"""Native Ruzino geometry graph tests. No rendering or external assets."""
import json

import geometry_py
import numpy as np
import pytest
from pxr import UsdGeom

from procedural_trail import build, cook, new_graph, shade


def mesh(graph, node, pin="Mesh"):
    graph.prepare_and_execute(required_node=node)
    assert not node.execution_failed
    result = graph.getOutput(node, pin)
    return geometry_py.extract_geometry_from_meta_any(result).get_mesh_component()


def test_formula_modifies_native_mesh_and_roundtrips():
    g = new_graph()
    shape = g.createNode("geometry_formula", {
        "Mode": "mesh", "U Count": 4, "V Count": 3,
        "X": "a*cos(tau*u)", "Y": "v", "Z": "a*sin(tau*u)",
        "Wrap U": True, "A": 2.0})
    deform = g.createNode("geometry_formula", {"X": "z", "Y": "y+1", "Z": "x"})
    g.addEdge(shape, "Geometry", deform, "Geometry")
    saved = g.serialize()
    m = mesh(g, deform, "Geometry")
    assert len(m.get_face_vertex_counts()) == 8
    points = m.get_vertices().copy()
    np.testing.assert_allclose(points[0], [0, 1, 2], atol=1e-5)
    np.testing.assert_allclose(points[-1], [-2, 2, 0], atol=1e-5)
    again = new_graph()
    again.deserialize(saved)
    target = next(n for n in again.nodes if n.node_id == deform.node_id)
    np.testing.assert_array_equal(mesh(again, target, "Geometry").get_vertices(), points)


@pytest.mark.parametrize("expr", ["unknown(u)", "sqrt(-1)", "while(1){x:=1}"])
def test_invalid_formula_fails_without_geometry(expr):
    g = new_graph()
    n = g.createNode("geometry_formula", {"X": expr})
    g.prepare_and_execute(required_node=n)
    assert n.execution_failed


@pytest.mark.parametrize("closed", [True, False])
def test_sweep_disjoint_guides_repeated_vertices_and_open_profile(closed):
    g = new_graph()
    guide = g.createNode("geometry_formula", {
        "U Count": 5, "V Count": 2, "X": "j*4", "Y": "max(0,i-1)"})
    profile = g.createNode("geometry_formula", {
        "U Count": 6, "Wrap U": closed, "X": "cos(4*u)", "Y": "sin(4*u)"})
    sweep = g.createNode("curve_to_mesh")
    g.addEdge(guide, "Geometry", sweep, "Curve")
    g.addEdge(profile, "Geometry", sweep, "Profile Curve")
    m = mesh(g, sweep)
    assert len(m.get_vertices()) == 48
    assert len(m.get_face_vertex_counts()) == 2*3*(6 if closed else 5)
    faces = np.array(m.get_face_vertex_indices()).reshape(-1,4)
    assert (np.ptp(faces//24, axis=1) == 0).all()
    np.testing.assert_allclose(np.linalg.norm(m.get_normals(), axis=1), 1., atol=1e-5)


def test_closed_sweep_keeps_the_frame_continuous_at_the_seam():
    g = new_graph()
    guide = g.createNode("geometry_formula", {
        "U Count": 128, "Wrap U": True, "X": "3*cos(tau*u)",
        "Y": ".5*sin(3*tau*u)", "Z": "2*sin(tau*u)"})
    profile = g.createNode("geometry_formula", {
        "U Count": 8, "Wrap U": True, "X": ".1*cos(tau*u)", "Y": ".1*sin(tau*u)"})
    sweep = g.createNode("curve_to_mesh")
    g.addEdge(guide, "Geometry", sweep, "Curve")
    g.addEdge(profile, "Geometry", sweep, "Profile Curve")
    m = mesh(g, sweep)
    faces = np.asarray(m.get_face_vertex_indices()).reshape(128, 8, 4)
    np.testing.assert_array_equal(faces[-1, :, 1], np.arange(8))
    rings = m.get_vertices().reshape(128, 8, 3)
    spokes = rings - rings.mean(axis=1, keepdims=True)
    alignment = (spokes * np.roll(spokes, 1, axis=0)).sum(axis=2)
    assert alignment.min() > .0095


def test_array_uses_arclength_and_updates():
    g = new_graph()
    guide = g.createNode("geometry_formula", {"U Count": 12, "X": "0", "Z": "-4*u^2"})
    patch = g.createNode("geometry_formula", {"Mode": "mesh", "U Count": 2, "V Count": 2})
    n = g.createNode("curve_array", {"Spacing": 1., "Side": 3.})
    g.addEdge(guide,"Geometry",n,"Curve")
    g.addEdge(patch,"Geometry",n,"Mesh")
    pts = mesh(g,n).get_vertices().copy()[::4]
    np.testing.assert_allclose(pts[:,0], 3.)
    np.testing.assert_allclose(pts[:,2], -np.arange(5), atol=1e-5)
    g.setSocketDefault(n,"Spacing",2.)
    assert len(mesh(g,n).get_vertices()) == 12


def test_grading_sets_height_and_scatter_band():
    g = new_graph()
    hf = g.createNode("terrain_heightfield", {"Size": 32., "Resolution": 33, "Height": .1})
    guide = g.createNode("geometry_formula", {"X": "0", "Y": "1", "Z": "16-32*u"})
    grade = g.createNode("terrain_grade", {"Half Width": 2., "Falloff": 3., "Offset": -.4})
    g.addEdge(hf,"Height Field",grade,"Height Field")
    g.addEdge(guide,"Geometry",grade,"Curve")
    m = mesh(g,grade,"Height Field")
    cols = m.get_vertices().reshape(33,33,3)
    np.testing.assert_allclose(cols[:,14:19,1], .6, atol=1e-5)
    mask = np.array(m.get_vertex_scalar_quantity("path_mask")).reshape(33,33)
    assert (mask[:,16]==1).all() and (mask[:,22]==0).all()
    scatter = g.createNode("terrain_scatter_points", {
        "Mask Field": "path_distance", "Mask Min": 3., "Count": 40, "Min Distance": 1.})
    g.addEdge(grade,"Height Field",scatter,"Height Field")
    g.prepare_and_execute(required_node=scatter)
    raw = g.getOutput(scatter,"Points")
    pts = geometry_py.extract_geometry_from_meta_any(raw).get_points_component()
    positions = pts.get_vertices()
    assert len(positions) == 40
    assert all(abs(p.x) >= 3. - 1e-5 for p in positions)


def test_conifer_detail_keeps_skeleton():
    g = new_graph()
    tree = g.createNode("tree_conifer", {"Seed": 17, "Detail": 1})
    original = mesh(g,tree,"Branch Mesh").get_vertices().copy()
    sparse = len(mesh(g,tree,"Leaf Mesh").get_vertices())
    g.setSocketDefault(tree,"Detail",3)
    np.testing.assert_array_equal(mesh(g,tree,"Branch Mesh").get_vertices(),original)
    assert len(mesh(g,tree,"Leaf Mesh").get_vertices())>sparse
    g.setSocketDefault(tree,"Seed",19)
    assert not np.array_equal(mesh(g,tree,"Branch Mesh").get_vertices(),original)


def test_cook_from_serialized_nodes():
    graph = build(trees=24)
    stage = cook(graph)
    shade(stage)
    assert json.loads(stage.GetAttributeAtPath("/Trail.node_json").Get()) == graph
    assert len(stage.GetPrimAtPath("/Trail").GetChildren()) == 29
    leaves = UsdGeom.PointInstancer.Get(stage,"/Trail/Leaf1")
    bark = UsdGeom.PointInstancer.Get(stage,"/Trail/Branch1")
    assert len(leaves.GetPositionsAttr().Get()) == 24
    assert leaves.GetPositionsAttr().Get() == bark.GetPositionsAttr().Get()
    ends = np.asarray(stage.GetAttributeAtPath("/Trail/Branch1/Prototype.primvars:rzLss").Get())
    assert ends.ndim == 2 and ends.shape[1] == 4 and len(ends) % 2 == 0
    assert np.isfinite(ends).all() and (ends[:,3] > 0).all()
    assert stage.GetAttributeAtPath("/Trail/Ground.primvars:rzTerrain").Get() == 1
    assert stage.GetAttributeAtPath("/Trail/Deck.points").Get()
    assert stage.GetAttributeAtPath("/Trail/CageL.points").Get()


def test_edit_one_socket_reroutes_all_outputs():
    graph = build(trees=60)
    path_id = next(i for i, label in graph["labels"].items() if label == "Trail centreline")
    path = graph["nodes_info"][path_id]
    pins = [graph["sockets_info"][str(k)] for k in path["inputs"].values()]
    next(p for p in pins if p["identifier"] == "A")["value"] = 0.
    stage = cook(graph)

    def xs(name):
        return np.asarray(stage.GetAttributeAtPath(f"/Trail/{name}.points").Get())[:, 0]

    assert np.abs(xs("Deck")).max() < 1.23
    assert np.allclose(xs("GlowL"), -1.267, atol=.14)
    assert np.allclose(xs("RailR"), 1.146, atol=.08)
    # Beyond either end, distance is measured to the nearest endpoint.
    trees = np.asarray(stage.GetAttributeAtPath("/Trail/Branch0.positions").Get())
    z = trees[:, 2]
    distances = np.hypot(trees[:, 0], z - np.clip(z, -42, 8))
    assert np.all((distances > 3.7) & (distances < 7.05))
    ground = np.asarray(stage.GetAttributeAtPath("/Trail/Ground.points").Get())
    on_path = (np.abs(ground[:, 0]) < 1.5) & (np.abs(ground[:, 2]) < 7)
    assert on_path.any() and np.allclose(ground[on_path, 1], -.89, atol=.1)
