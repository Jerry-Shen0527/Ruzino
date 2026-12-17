"""Ecology graph invariants, including real multi-prim recooks."""
from pathlib import Path

import geometry_py
import numpy as np
import pytest

from conftest import TEST_OUTPUT_DIR
from procedural_trail import build, graph_stage, new_graph, partition
from test_procedural_trail import mesh
from test_static_trail_graphs import update_input


def sites(g, node):
    g.prepare_and_execute(required_node=node)
    assert not node.execution_failed
    geom = geometry_py.extract_geometry_from_meta_any(g.getOutput(node, "Points"))
    return np.array([[p.x, p.y, p.z] for p in geom.get_points_component().get_vertices()]).reshape(-1, 3)


def connect(g, parent, kind, **data):
    n = g.createNode(kind, {k.replace("_", " "): v for k, v in data.items()})
    g.addEdge(parent, "Height Field", n, "Height Field")
    return n


def test_local_competition_no_cascade_and_exact_surface():
    g = new_graph()
    plane = g.createNode("geometry_formula", {
        "Mode": "mesh", "U Count": 5, "V Count": 5,
        "X": "30*u-15", "Z": "30*v-15", "Y": "2*u-3*v"})
    n = g.createNode("terrain_population", {"Min Distance": 1., "Density": .8})
    g.addEdge(plane, "Geometry", n, "Height Field")
    a = sites(g, n)
    assert len(a) > 170
    np.testing.assert_allclose(a[:,1], (2*a[:,0]-3*a[:,2])/30-.5, atol=1e-5)
    xz = a[:,(0,2)]
    dist = np.linalg.norm(xz[:,None,:]-xz[None,:,:], axis=2)
    np.fill_diagonal(dist, np.inf)
    assert dist.min() >= 1.
    g.setSocketDefault(n, "Rule", "if(x<0,0,1)")
    b = sites(g, n)
    assert np.min(b[:,0]) >= 0.
    np.testing.assert_array_equal(a[a[:,0]>1], b[b[:,0]>1])
    g.setSocketDefault(n, "Rule", "1")
    np.testing.assert_array_equal(a, sites(g, n))


@pytest.mark.parametrize("rule", ["missing_field", "x:=1", "sqrt(-1)", "while(1){x:=1}"])
def test_rule_fails_closed(rule):
    g = new_graph()
    ground = g.createNode("terrain_heightfield", {"Size": 16., "Resolution": 33})
    n = connect(g, ground, "terrain_population", Rule=rule)
    g.prepare_and_execute(required_node=n)
    assert n.execution_failed


def test_water_footprint_drainage_and_rain():
    g = new_graph()
    ground = g.createNode("terrain_heightfield", {"Size": 16., "Resolution": 33, "Height": .1})
    water = g.createNode("geometry_formula", {
        "Mode": "mesh", "U Count": 2, "V Count": 2,
        "X": "8*u-8", "Z": "16*v-8", "Y": "1"})
    n = connect(g, ground, "terrain_habitat", Rainfall=0., Water_Level=20.)
    g.addEdge(water, "Geometry", n, "Water")
    m = mesh(g, n, "Height Field")
    x = m.get_vertices()[:,0]
    dry = np.array(m.get_vertex_scalar_quantity("moisture"))
    np.testing.assert_array_equal(m.get_vertex_scalar_quantity("water_coverage"), x<=0)
    assert np.all(dry[x<0] == 1) and np.all(dry[x>0] == 0)
    area = np.array(m.get_vertex_scalar_quantity("catchment"))
    assert area.min() == .25 and area.max() > .25
    g.setSocketDefault(n, "Rainfall", 1.)
    wet = np.array(mesh(g,n,"Height Field").get_vertex_scalar_quantity("moisture"))
    assert np.all(wet >= dry) and np.all(wet[x>0] > 0) and np.max(wet) <= 1


def test_influence_composes_without_mutating_input():
    g = new_graph()
    ground = g.createNode("terrain_heightfield", {"Size": 16., "Resolution": 33})
    crown = g.createNode("geometry_formula", {"Mode": "points", "U Count": 1})
    def add(parent):
        n = connect(g, parent, "terrain_influence", Radius=2., Strength=.5, Use_Width=False)
        g.addEdge(crown, "Geometry", n, "Points")
        return n
    a = add(ground)
    b = add(a)
    def cover(node):
        return np.asarray(mesh(g,node,"Height Field").get_vertex_scalar_quantity("canopy"))
    assert cover(b).max() == .75
    assert cover(a).max() == .5
    assert cover(b).min() == 0.
    assert not cover(ground).size


def test_rosette_seed_and_frond_geometry():
    g = new_graph()
    n = g.createNode("plant_rosette", {"Fronds": 7, "Leaflets": 0, "Seed": 31})
    blades = mesh(g, n).get_vertices().copy()
    g.setSocketDefault(n, "Leaflets", 8)
    fern = mesh(g, n)
    vertices = fern.get_vertices().copy()
    assert len(vertices) > len(blades) and np.isfinite(vertices).all()
    triangles = np.array(fern.get_face_vertex_indices()).reshape(-1, 3)
    a, b, c = vertices[triangles].transpose(1, 0, 2)
    assert np.linalg.norm(np.cross(b - a, c - a), axis=1).min() > 0
    g.setSocketDefault(n, "Seed", 32)
    assert not np.array_equal(vertices, mesh(g, n).get_vertices())
    g.setSocketDefault(n, "Seed", 31)
    np.testing.assert_array_equal(vertices, mesh(g, n).get_vertices())


def test_adaptive_carries_custom_fields_and_scatter_uses_them():
    g = new_graph()
    ground = g.createNode("terrain_heightfield", {"Size": 32., "Resolution": 129, "Height": .1})
    guide = g.createNode("geometry_formula", {"X": "0", "Z": "16-32*u"})
    bank = connect(g, ground, "terrain_grade", Half_Width=2., Falloff=4.)
    g.addEdge(guide,"Geometry",bank,"Curve")
    hab = connect(g, bank, "terrain_habitat", Water_Level=-1.)
    ada = connect(g, hab, "terrain_adaptive_mesh", Max_Subdiv=2)
    m = mesh(g, ada, "Height Field")
    xyz = m.get_vertices()
    assert len(xyz) < 129**2
    np.testing.assert_allclose(m.get_vertex_scalar_quantity("path_distance"),
                               np.minimum(6., abs(xyz[:,0])), atol=1e-5)
    np.testing.assert_allclose(m.get_vertex_scalar_quantity("clearance"), xyz[:,1]+1, atol=1e-5)
    n = connect(g, ada, "terrain_scatter_points", Mask_Field="path_distance", Mask_Max=1.,
                Count=35, Min_Distance=.4)
    pts = sites(g,n)
    assert len(pts)==35 and abs(pts[:,0]).max() <= 1.
    g.setSocketDefault(n,"Mask Field","typo")
    g.prepare_and_execute(required_node=n)
    assert n.execution_failed


def test_real_canopy_removal_recooks_only_dependents():
    folder = Path(TEST_OUTPUT_DIR)/"terrain_ecology"
    folder.mkdir(exist_ok=True,parents=True)
    graphs = partition(build(ecology=True, resolution=257))
    driver = graph_stage(graphs, folder)
    scene = driver.get_pxr_stage()
    def attr(name,key="positions"):
        return np.array(scene.GetAttributeAtPath(f"/Trail/{name}.{key}").Get())
    def counts():
        return {name: driver.graph_cook_count("/Trail/"+name) for name in graphs}
    before = counts()
    fern = attr("Understory/Fern")
    saplings = attr("Forest/Branch2")
    assert len(fern) > 50 and len(saplings) > 10
    for key in ("positions", "orientations", "scales"):
        np.testing.assert_array_equal(attr("Forest/Branch0",key), attr("Forest/Leaf0",key))
    # The rectangular ripple mesh ends midway through a row of cells.
    # A dry sentinel outside it must not pull underwater roots above the line.
    water = attr("River/Water", "points")
    lo, hi = water.min(axis=0), water.max(axis=0)
    for band in range(3):
        trees = attr(f"Forest/Branch{band}")
        inside = ((trees[:,(0,2)] >= lo[[0,2]]) & (trees[:,(0,2)] <= hi[[0,2]])).all(axis=1)
        assert np.all(trees[inside,1] > hi[1])
    for label in ("Stand 0", "Stand 1"):
        update_input(scene, "Canopy", label, "Density", 0.)
    driver.tick(1./60)
    assert {k for k,v in counts().items() if v != before[k]} == {"Canopy", "Forest", "Understory"}
    assert len(attr("Understory/Fern")) < len(fern)
    assert len(attr("Forest/Branch2")) > len(saplings)
    for key in ("positions", "orientations", "scales"):
        assert not len(attr("Forest/Branch0",key))
