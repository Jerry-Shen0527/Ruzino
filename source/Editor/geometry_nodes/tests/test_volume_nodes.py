"""
Headless integration tests for the volume node family.

    points_to_sdf      points -> level set (signed distance field)
    points_to_volume   points -> fog volume (density)
    volume_to_mesh     volume -> surface mesh
    points_to_mesh     points -> surface mesh (unchanged contract)

A volume travels as a Geometry carrying a VolumeComponent (an
openvdb::FloatGrid). VolumeComponent has no Python binding, so the volume is
observed through Geometry.to_string() (component list) and through
volume_to_mesh, which only produces vertices if the grid really holds a
surface.

Coverage:
  - both rasterizers attach a VolumeComponent and no mesh;
  - an SDF round-trips back to a mesh at the zero crossing;
  - a fog volume round-trips at its density level (isovalue 0.5);
  - points_to_mesh still meshes the same point cloud;
  - a non-volume input is rejected rather than crashing;
  - an xform is baked, not dropped, wherever it enters the volume chain
    (VolumeComponent::apply_transform used to throw unconditionally, so any
    xformed volume crashed).
"""

import os
from pathlib import Path

import numpy as np
import pytest

import geometry_py as geom
from ruzino_graph import RuzinoGraph

PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent.parent.parent
BINARY_DIR = PROJECT_ROOT / "Binaries" / os.environ.get("RZ_BUILD_TYPE", "Release")

# Voxel size used by every test. A sphere thinner than ~2 voxels has no
# representable zero crossing, so a voxel coarser than the point radius
# (width 0.1 here) drops every sphere and the rasterizer returns an empty
# grid -- which is why this is 0.05 and not 0.1.
VOXEL = 0.05


def _run(nodes, edges, defaults, output):
    """Build, wire and execute a graph, then return (graph, created nodes).

    nodes: list of (node_id, name) pairs, in creation order.
    edges: list of (from_name, from_socket, to_name, to_socket).
    defaults: {(node_name, socket): value}.
    output: (node_name, socket) to mark as the graph output.
    """
    g = RuzinoGraph("VolumeNodes")
    g.loadConfiguration(str(BINARY_DIR / "geometry_nodes.json"))

    created = {name: g.createNode(node_id, name=name) for node_id, name in nodes}
    for from_name, from_socket, to_name, to_socket in edges:
        g.addEdge(
            created[from_name], from_socket, created[to_name], to_socket)

    g.setSocketDefaults(
        {(created[name], socket): value for (name, socket), value in defaults.items()})
    g.markOutput(created[output[0]], output[1])
    g.prepare_and_execute({})

    return g, created


def _point_source(count=200, width=0.1):
    """random_points over the default [-1, 1] cube, centred on the origin."""
    return ("random_points", "Points"), {
        ("Points", "num_points"): count,
        ("Points", "width"): width,
    }


def _geometry(g, node, socket):
    """Extract the Geometry held by an output socket.

    A socket holds its value by value, so the meta_any returned by getOutput()
    *owns* the Geometry and extract_geometry_from_meta_any() only hands back an
    aliasing pointer to it. The owner must therefore outlive the extraction --
    dropping it frees the Geometry under our feet (observed as an access
    violation on the next call).
    """
    owner = g.getOutput(node, socket)
    _OWNERS.append(owner)
    return geom.extract_geometry_from_meta_any(owner)


_OWNERS = []


def _mesh(g, node, socket):
    """(vertices, face_indices) of a Mesh output, both owned by numpy."""
    mesh = _geometry(g, node, socket).get_mesh_component(0)
    if mesh is None:
        return None, None
    return (
        np.array(geom.get_vertices_as_array(mesh)),
        np.array(geom.get_face_indices_as_array(mesh)),
    )


def _points_to_volume_graph(volume_node, output_socket, voxel=VOXEL):
    (source_id, source_socket), source_defaults = _point_source()
    nodes = [
        (source_id, "Points"),
        (volume_node, "Volume"),
        ("volume_to_mesh", "Mesh"),
    ]
    edges = [
        ("Points", source_socket, "Volume", "Points"),
        ("Volume", output_socket, "Mesh", "Volume"),
    ]
    defaults = dict(source_defaults)
    defaults[("Volume", "Voxel Size")] = voxel
    return nodes, edges, defaults


# ---------------------------------------------------------------------------
# Test 1: points_to_sdf attaches a volume, not a mesh
# ---------------------------------------------------------------------------
def test_points_to_sdf_builds_a_volume():
    (source_id, source_socket), source_defaults = _point_source()
    g, created = _run(
        nodes=[(source_id, "Points"), ("points_to_sdf", "Sdf")],
        edges=[("Points", source_socket, "Sdf", "Points")],
        defaults={**source_defaults, ("Sdf", "Voxel Size"): VOXEL},
        output=("Sdf", "SDF"),
    )

    sdf = _geometry(g, created["Sdf"], "SDF")
    assert "VolumeComponent" in sdf.to_string(), (
        f"expected a volume, got: {sdf.to_string()!r}")
    assert sdf.get_mesh_component(0) is None, (
        "points_to_sdf must not emit a mesh")
    assert sdf.get_points_component(0) is None, (
        "points_to_sdf must not pass the point cloud through")


# ---------------------------------------------------------------------------
# Test 2: points_to_volume attaches a volume too
# ---------------------------------------------------------------------------
def test_points_to_volume_builds_a_volume():
    (source_id, source_socket), source_defaults = _point_source()
    g, created = _run(
        nodes=[(source_id, "Points"), ("points_to_volume", "Fog")],
        edges=[("Points", source_socket, "Fog", "Points")],
        defaults={**source_defaults, ("Fog", "Voxel Size"): VOXEL},
        output=("Fog", "Volume"),
    )

    volume = _geometry(g, created["Fog"], "Volume")
    assert "VolumeComponent" in volume.to_string(), (
        f"expected a volume, got: {volume.to_string()!r}")
    assert volume.get_mesh_component(0) is None, (
        "points_to_volume must not emit a mesh")


# ---------------------------------------------------------------------------
# Test 3: the SDF round-trips back to a surface mesh
# ---------------------------------------------------------------------------
def test_sdf_round_trips_through_volume_to_mesh():
    nodes, edges, defaults = _points_to_volume_graph("points_to_sdf", "SDF")
    g, _ = _run(nodes, edges, defaults, output=("Mesh", "Mesh"))

    vertices, indices = _mesh(g, "Mesh", "Mesh")
    assert vertices is not None, "volume_to_mesh produced no MeshComponent"
    assert len(vertices) > 0, "SDF produced an empty level set"
    assert len(indices) > 0, "surface has no faces"

    # random_points samples [-1, 1]^3, so the surface must stay near the
    # point cloud rather than collapse or fly off.
    assert np.allclose(vertices.mean(axis=0), 0.0, atol=0.5), (
        f"surface centred at {vertices.mean(axis=0)}, expected the origin")
    assert np.abs(vertices).max() < 2.0, (
        f"surface extends to {np.abs(vertices).max()}, expected < 2")


# ---------------------------------------------------------------------------
# Test 4: a fog volume round-trips at its density level
# ---------------------------------------------------------------------------
def test_fog_volume_round_trips_through_volume_to_mesh():
    nodes, edges, defaults = _points_to_volume_graph(
        "points_to_volume", "Volume")
    # Interior is density 1 and the exterior 0, so the surface sits at 0.5
    # rather than at the zero crossing.
    defaults[("Mesh", "Isovalue")] = 0.5
    g, _ = _run(nodes, edges, defaults, output=("Mesh", "Mesh"))

    vertices, indices = _mesh(g, "Mesh", "Mesh")
    assert vertices is not None, "volume_to_mesh produced no MeshComponent"
    assert len(vertices) > 0, "fog volume produced an empty surface"
    assert len(indices) > 0, "surface has no faces"


# ---------------------------------------------------------------------------
# Test 5: points_to_mesh keeps meshing the same point cloud
# ---------------------------------------------------------------------------
def test_points_to_mesh_still_meshes_points():
    (source_id, source_socket), source_defaults = _point_source()
    g, _ = _run(
        nodes=[(source_id, "Points"), ("points_to_mesh", "Mesh")],
        edges=[("Points", source_socket, "Mesh", "Points")],
        defaults={**source_defaults, ("Mesh", "Voxel Size"): VOXEL},
        output=("Mesh", "Mesh"),
    )

    vertices, indices = _mesh(g, "Mesh", "Mesh")
    assert vertices is not None, "points_to_mesh produced no MeshComponent"
    assert len(vertices) > 0, "points_to_mesh produced an empty mesh"
    assert len(indices) > 0, "mesh has no faces"


# ---------------------------------------------------------------------------
# Test 6: a non-volume input is rejected instead of crashing
# ---------------------------------------------------------------------------
def test_volume_to_mesh_rejects_non_volume_input():
    (source_id, source_socket), source_defaults = _point_source()
    g, created = _run(
        nodes=[(source_id, "Points"), ("volume_to_mesh", "Mesh")],
        edges=[("Points", source_socket, "Mesh", "Volume")],
        defaults=source_defaults,
        output=("Mesh", "Mesh"),
    )

    try:
        vertices, _ = _mesh(g, created["Mesh"], "Mesh")
    except RuntimeError:
        # Node reported failure, so the socket holds nothing.
        return
    assert vertices is None or len(vertices) == 0, (
        "a point cloud must not be meshed as if it were a volume")


# ---------------------------------------------------------------------------
# Test 7: every hop bakes the xform it inherits into the volume
# ---------------------------------------------------------------------------
def test_xform_is_baked_into_the_grid():
    """Each node bakes the xform hanging off its input into its own output.

    transform_geom bakes its input on entry, so the first node only records a
    translation while the second one bakes it; volume_to_mesh then bakes the
    second node's own translation. That path lands in
    VolumeComponent::apply_transform, which used to throw unconditionally and
    crash any xformed volume.
    """
    (source_id, source_socket), _ = _point_source()
    g, created = _run(
        nodes=[
            (source_id, "Points"),
            ("points_to_sdf", "Sdf"),
            ("transform_geom", "Xform1"),
            ("transform_geom", "Xform2"),
            ("volume_to_mesh", "Mesh"),
        ],
        edges=[
            ("Points", source_socket, "Sdf", "Points"),
            ("Sdf", "SDF", "Xform1", "Geometry"),
            ("Xform1", "Geometry", "Xform2", "Geometry"),
            ("Xform2", "Geometry", "Mesh", "Volume"),
        ],
        defaults={
            ("Sdf", "Voxel Size"): VOXEL,
            ("Xform1", "Translate X"): 2.0,
            ("Xform2", "Translate X"): 3.0,
        },
        output=("Mesh", "Mesh"),
    )

    vertices, _ = _mesh(g, created["Mesh"], "Mesh")
    assert vertices is not None and len(vertices) > 0, (
        "the xformed volume produced no mesh")
    centre = vertices.mean(axis=0)
    # 2.0 baked by Xform2 + 3.0 baked by volume_to_mesh.
    assert abs(centre[0] - 5.0) < 0.5, (
        f"grid not translated by the accumulated xform: centre.x={centre[0]:.3f}, "
        f"expected ~5.0")
    assert abs(centre[1]) < 0.5 and abs(centre[2]) < 0.5, (
        f"unexpected drift on Y/Z: centre={centre}")


# ---------------------------------------------------------------------------
# Test 8: a transform applied *before* the rasterizer reaches the surface
# ---------------------------------------------------------------------------
@pytest.mark.parametrize(
    "volume_node,output_socket,isovalue",
    [("points_to_sdf", "SDF", 0.0), ("points_to_volume", "Volume", 0.5)],
)
def test_xform_before_the_rasterizer_is_baked(
    volume_node, output_socket, isovalue):
    """transform_geom -> points_to_(sdf|volume) must move the field, not drop it."""
    (source_id, source_socket), source_defaults = _point_source()
    g, created = _run(
        nodes=[
            (source_id, "Points"),
            ("transform_geom", "Xform"),
            (volume_node, "Volume"),
            ("volume_to_mesh", "Mesh"),
        ],
        edges=[
            ("Points", source_socket, "Xform", "Geometry"),
            ("Xform", "Geometry", "Volume", "Points"),
            ("Volume", output_socket, "Mesh", "Volume"),
        ],
        defaults={
            **source_defaults,
            ("Xform", "Translate X"): 2.0,
            ("Volume", "Voxel Size"): VOXEL,
            ("Mesh", "Isovalue"): isovalue,
        },
        output=("Mesh", "Mesh"),
    )

    vertices, _ = _mesh(g, created["Mesh"], "Mesh")
    assert vertices is not None and len(vertices) > 0, (
        "the xformed point cloud produced no surface")
    centre = vertices.mean(axis=0)
    assert abs(centre[0] - 2.0) < 0.5, (
        f"{volume_node} dropped the incoming xform: centre.x={centre[0]:.3f}, "
        f"expected ~2.0")


if __name__ == "__main__":
    pytest.main([__file__, "-v", "-s"])
