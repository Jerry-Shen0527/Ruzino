"""Measure CPU scheduling on eight independent geometry nodes in Release."""
import hashlib
import json
import os
import statistics
from time import perf_counter

from perf_geom_nodes import BIN, _prepare_child_env


def main():
    os.environ["RZ_NODE_PROFILE"] = "0"
    _prepare_child_env()
    os.chdir(BIN)
    from ruzino_graph import RuzinoGraph
    import geometry_py as geom
    import numpy as np

    graph = RuzinoGraph().loadConfiguration(str(BIN / "geometry_nodes.json"))
    nodes = [graph.createNode("create_ico_sphere", {"subdivisions": 5}) for _ in range(8)]
    for node in nodes:
        graph.markOutput(node, "Geometry")

    def digest():
        checksum = hashlib.sha256()
        for node in nodes:
            value = graph.getOutput(node, "Geometry")
            geometry = geom.extract_geometry_from_meta_any(value)
            mesh = geometry.get_mesh_component()
            for data in (mesh.get_vertices(), mesh.get_face_vertex_indices()):
                checksum.update(np.asarray(data).tobytes())
        return checksum.hexdigest()

    rows = []
    reference = None
    for workers in (1, 2, 4, 8, 0):
        graph.set_parallelism(workers)
        timings = []
        for i in range(18):
            inputs = {(n, "radius"): 1.0 + i / 10 + j / 100 for j, n in enumerate(nodes)}
            start = perf_counter()
            graph.prepare_and_execute(input_values=inputs)
            elapsed = (perf_counter() - start) * 1000
            stats = graph.execution_stats()
            if stats["executed"] != len(nodes) or any(n.execution_failed for n in nodes):
                raise RuntimeError(f"Expected a full successful cook, got {stats}")
            if i >= 3:
                timings.append(elapsed)
        result = digest()
        if reference is None:
            reference = result
        if result != reference:
            raise RuntimeError(f"Geometry differed with worker limit {workers}")
        row = dict(workers=workers, median_ms=statistics.median(timings),
                   parallel_batches=stats["parallel_batches"], samples_ms=timings)
        rows.append(row)
        print(f"workers={workers} median_ms={row['median_ms']:.3f} "
              f"batches={row['parallel_batches']} geometry_match=True")

    out = BIN / "test_output" / "perf_parallel_nodes"
    out.mkdir(parents=True, exist_ok=True)
    (out / "results.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")


if __name__ == "__main__":
    main()
