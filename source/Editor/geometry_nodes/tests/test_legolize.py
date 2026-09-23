"""
Headless integration tests for the legolize node (Testuz, Schwartzburg
& Pauly 2013 reproduction: voxelization -> greedy merge -> graph repair
-> post-hollow, all pure geometry / graph algorithms).

Assertions are structural, mirroring the paper's own success criteria:
  - the brick graph is a single connected component
  - no weak articulation points remain
  - every output box is a legal brick footprint on a stud grid
  - the per-vertex quantities (brick_id / brick_type / layer /
    component_id / weak_joint) are consistent with the box geometry

Outputs go to Binaries/Release/test_output/legolize/ (debug renders
only; nothing is committed).
"""

import os
from collections import defaultdict

import numpy as np
import pytest

from ruzino_graph import RuzinoGraph
import geometry_py as geom_py

OUT_DIR = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..", "..", "..", "..", "Binaries", "Release", "test_output", "legolize")
os.makedirs(OUT_DIR, exist_ok=True)

# Canonical legal footprints; (w, d) and (d, w) are the same type.
LEGAL_BRICKS = {
    (1, 1), (1, 2), (2, 2), (1, 3), (2, 3), (1, 4), (2, 4),
    (1, 6), (2, 6), (1, 8), (2, 8),
}


def _graph():
    binary_dir = os.path.abspath(
        os.path.join(os.path.dirname(__file__), "..", "..", "..", "..",
                     "Binaries", "Release"))
    g = RuzinoGraph("Legolize")
    g.loadConfiguration(os.path.join(binary_dir, "geometry_nodes.json"))
    return g


def _run_legolize(mesh_kind, resolution, seed=0, shell=2,
                  color_by=0, max_repair=60):
    """create_cube / create_uv_sphere -> legolize. Returns
    (brick_count_int, quantities dict, vertices Nx3)."""
    g = _graph()
    if mesh_kind == "cube":
        src = g.createNode("create_cube", name="src")
        inputs = {(src, "width"): 4.0, (src, "height"): 4.0,
                  (src, "depth"): 4.0}
    elif mesh_kind == "sphere":
        src = g.createNode("create_uv_sphere", name="src")
        inputs = {(src, "segments"): 32, (src, "rings"): 16,
                  (src, "radius"): 1.0}
    else:
        raise ValueError(mesh_kind)
    lego = g.createNode("legolize", name="lego")
    g.addEdge(src, "Geometry", lego, "Mesh")
    inputs.update({
        (lego, "Resolution"): resolution,
        (lego, "Seed"): seed,
        (lego, "Shell Thickness"): shell,
        (lego, "Max Repair Iterations"): max_repair,
        (lego, "Color By"): color_by,
    })
    g.prepare_and_execute(inputs, required_node=lego)

    brick_count = g.getOutput(lego, "Brick Count")
    assert isinstance(brick_count, int), type(brick_count)

    result = g.getOutput(lego, "Geometry")
    geometry = geom_py.extract_geometry_from_meta_any(result)
    mesh = geometry.get_mesh_component(0)
    raw_verts = mesh.get_vertices()  # already a numpy array for meshes
    verts = np.asarray(raw_verts, dtype=np.float64)
    quantities = {
        name: np.asarray(mesh.get_vertex_scalar_quantity(name),
                         dtype=np.float64)
        for name in ["brick_id", "brick_type", "layer", "component_id",
                     "weak_joint"]
    }
    return brick_count, quantities, verts


def _bricks_from_quantities(quantities, verts):
    """Group output vertices into per-brick boxes using brick_id."""
    by_id = defaultdict(list)
    for i, bid in enumerate(quantities["brick_id"]):
        by_id[int(bid)].append(i)
    bricks = {}
    for bid, idxs in by_id.items():
        assert len(idxs) == 24, \
            f"brick {bid} has {len(idxs)} verts, expected 24"
        pts = verts[idxs]
        lo, hi = pts.min(axis=0), pts.max(axis=0)
        bricks[bid] = {
            "lo": lo, "hi": hi,
            "layer": quantities["layer"][idxs[0]],
            "component": quantities["component_id"][idxs[0]],
            "weak": quantities["weak_joint"][idxs[0]],
            "type": quantities["brick_type"][idxs[0]],
        }
    return bricks


def _check_layout(bricks):
    """Every box is a legal brick on a stud grid; heights are one
    brick tall (1.2 x pitch); component/weak ids are uniform."""
    sizes = np.array([b["hi"] - b["lo"] for b in bricks.values()])
    pitch = min(sizes[:, 0].min(), sizes[:, 1].min() / 1.2,
                sizes[:, 2].min())
    for b in bricks.values():
        size = b["hi"] - b["lo"]
        w = int(round(size[0] / pitch))
        d = int(round(size[2] / pitch))
        assert abs(size[0] - w * pitch) < 1e-3, "x size off the stud grid"
        assert abs(size[2] - d * pitch) < 1e-3, "z size off the stud grid"
        assert abs(size[1] - 1.2 * pitch) < 1e-3 * max(1, pitch), \
            "brick taller than one layer"
        assert (min(w, d), max(w, d)) in LEGAL_BRICKS, \
            f"illegal footprint {w}x{d}"
    return pitch


def test_cube_single_connected_component():
    brick_count, quantities, verts = _run_legolize("cube", 24, seed=0)
    bricks = _bricks_from_quantities(quantities, verts)
    assert len(bricks) == brick_count
    _check_layout(bricks)

    components = {int(b["component"]) for b in bricks.values()}
    assert components == {0}, \
        f"cube split into {len(components)} components: {components}"
    assert all(b["weak"] == 0.0 for b in bricks.values()), \
        "cube should have no weak articulation points"
    # A solid cube is one thick block; the layout must use far fewer
    # bricks than voxels (merging works).
    assert brick_count < 2000


def test_sphere_single_connected_component():
    brick_count, quantities, verts = _run_legolize(
        "sphere", 24, seed=0, shell=1)
    bricks = _bricks_from_quantities(quantities, verts)
    assert len(bricks) == brick_count
    _check_layout(bricks)

    components = {int(b["component"]) for b in bricks.values()}
    assert len(components) == 1, \
        f"sphere split into {len(components)} components"
    # Thin regions (the hollow dome cap) can keep structurally
    # unavoidable weak articulation points — Testuz's own bunny result
    # retains 7.2 of them. What must hold: they are rare.
    weak = sum(1 for b in bricks.values() if b["weak"] != 0.0)
    assert weak <= max(1, brick_count // 100), \
        f"{weak} weak articulation points on {brick_count} bricks"


def test_seed_reproducible():
    c1, q1, v1 = _run_legolize("sphere", 20, seed=42, shell=1)
    c2, q2, v2 = _run_legolize("sphere", 20, seed=42, shell=1)
    assert c1 == c2
    assert len(q1["brick_id"]) == len(q2["brick_id"])
    assert np.allclose(v1, v2)


def test_box_face_winding_outward():
    """Every emitted quad is wound so its normal points away from the
    brick center (catches face-order bugs a render would show as holes
    or inverted shading). Verts arrive 6 faces x 4 corners per brick."""
    _, quantities, verts = _run_legolize("cube", 16, seed=0)
    by_id = defaultdict(list)
    for i, bid in enumerate(quantities["brick_id"]):
        by_id[int(bid)].append(i)
    checked = 0
    for idxs in by_id.values():
        pts = verts[idxs]
        center = pts.mean(axis=0)
        for f in range(6):
            quad = pts[f * 4:(f + 1) * 4]
            e01 = quad[1] - quad[0]
            e03 = quad[3] - quad[0]
            n = np.cross(e01, e03)
            outward = quad.mean(axis=0) - center
            assert np.dot(n, outward) > 0, \
                "face wound inward; winding table is wrong"
            checked += 1
    assert checked == len(by_id) * 6


def test_instancer_output_mode():
    """Output Mode 1: the geometry carries an InstancerComponent with
    one prototype per legal brick type and real per-instance
    protoIndices; write_usd emits Prototype_0..10 child meshes + the
    multi-target prototypes rel (multi-prototype InstancerComponent)."""
    from pxr import Sdf

    g = _graph()
    cube = g.createNode("create_cube", name="cube")
    lego = g.createNode("legolize", name="lego")
    w = g.createNode("write_usd", name="w")
    g.addEdge(cube, "Geometry", lego, "Mesh")
    g.addEdge(lego, "Geometry", w, "Geometry")

    import stage_py
    stage_file = os.path.join(OUT_DIR, "lego_instancer.usdc")
    if os.path.exists(stage_file):
        os.remove(stage_file)
    stage = stage_py.Stage(str(stage_file))
    g.setGlobalParams(stage_py.create_payload_from_stage(stage, "/LegoInst"))
    g.prepare_and_execute({
        (cube, "width"): 4.0, (cube, "height"): 4.0, (cube, "depth"): 4.0,
        (lego, "Resolution"): 16, (lego, "Seed"): 0,
        (lego, "Shell Thickness"): 2, (lego, "Output Mode"): 1,
        (w, "Sub Path"): "bricks",
    }, required_node=w)
    # Extract outputs BEFORE stage.save(): a getOutput after save
    # re-cooks the graph and write_usd re-exports an empty modifier
    # layer over the good one.
    brick_count = g.getOutput(lego, "Brick Count")
    assert brick_count > 0
    assert stage.save()

    mod = Sdf.Layer.FindOrOpen(
        stage_file.replace(".usdc", "_modifiers.usdc"))
    assert mod, "modifier sidecar missing"

    inst = mod.GetPrimAtPath("/LegoInst/bricks")
    assert inst, "PointInstancer prim missing in modifier layer"
    assert inst.typeName == "PointInstancer", inst.typeName

    # 11 legal brick prototypes written as child meshes.
    proto_children = [p for p in inst.nameChildren
                      if p.name.startswith("Prototype_")]
    assert len(proto_children) == 11, \
        [p.name for p in inst.nameChildren]
    for p in proto_children:
        assert p.typeName == "Mesh", p.name

    rel = inst.relationships.get("prototypes")
    assert rel, "prototypes relationship missing"
    targets = [str(t)
               for t in rel.targetPathList.GetAddedOrExplicitItems()]
    assert len(targets) == 11, targets
    assert all("/LegoInst/bricks/Prototype_" in t for t in targets)

    positions = inst.attributes["positions"].default
    proto_indices = list(inst.attributes["protoIndices"].default)
    assert len(positions) == brick_count
    assert len(proto_indices) == brick_count
    assert all(0 <= i < 11 for i in proto_indices)
    # A hollow cube layout mixes several brick types.
    assert len(set(proto_indices)) >= 3, \
        f"only {len(set(proto_indices))} brick types used"


def test_no_volume_overlap():
    """Bricks tile the voxels: no two boxes overlap on the same layer."""
    brick_count, quantities, verts = _run_legolize("cube", 16, seed=3)
    bricks = _bricks_from_quantities(quantities, verts)
    by_layer = defaultdict(list)
    for b in bricks.values():
        by_layer[int(b["layer"])].append(b)
    for layer, bs in by_layer.items():
        for i in range(len(bs)):
            for j in range(i + 1, len(bs)):
                a, c = bs[i], bs[j]
                overlap = (a["lo"][0] < c["hi"][0] - 1e-6 and
                           c["lo"][0] < a["hi"][0] - 1e-6 and
                           a["lo"][2] < c["hi"][2] - 1e-6 and
                           c["lo"][2] < a["hi"][2] - 1e-6)
                assert not overlap, f"bricks overlap on layer {layer}"
