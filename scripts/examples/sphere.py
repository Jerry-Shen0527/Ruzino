"""Run from the repository root with python313 -m scripts.examples.sphere."""
from scripts.rzgraph import BIN, open_graph, write_report


def main():
    graph = open_graph("球体与场景输出")
    import stage_py
    from pxr import Usd, UsdGeom

    folder = BIN / "test_output" / "rzgraph_sphere"
    folder.mkdir(parents=True, exist_ok=True)
    target = folder / "sphere.usdc"
    stage = stage_py.Stage(str(target))
    mesh = UsdGeom.Mesh.Define(stage.get_pxr_stage(), "/Sphere")

    sphere = graph.createNode("create_uv_sphere", {"segments": 16, "rings": 8, "radius": 1.5}, "球体")
    shift = graph.createNode("transform_geom", {"Translate X": 3}, "平移")
    writer = graph.createNode("write_usd", name="写入场景")
    graph.addEdge(sphere, "Geometry", shift, "Geometry")
    graph.addEdge(shift, "Geometry", writer, "Geometry")
    graph.apply_to_stage(stage, "/Sphere")

    def progress(step):
        print(step["name"], step["status"], flush=True)

    report = graph.execute_traced(required_node=writer, on_step=progress)
    write_report(report, folder)
    if not report["ok"]:
        raise RuntimeError(f"Inspect {folder / 'trace.json'} for the failed step")
    stage.save()
    # Ruzino stores evaluated geometry in a session layer. Export the composed
    # result too, so a standalone USD reader can see it without the editor.
    baked = folder / "sphere_baked.usdc"
    stage.get_pxr_stage().Export(str(baked))
    reopened = Usd.Stage.Open(str(baked))
    saved = UsdGeom.Mesh.Get(reopened, mesh.GetPath())
    points = saved.GetPointsAttr().Get()
    if not points or len(points) != 114:
        raise RuntimeError("Unexpected sphere topology after USD export")
    matrix = saved.ComputeLocalToWorldTransform(Usd.TimeCode.Default())
    center_x = sum(matrix.Transform(p)[0] for p in points) / len(points)
    if abs(center_x - 3.0) > 1e-5:
        raise RuntimeError(f"Unexpected sphere center X = {center_x}")
    print(f"{baked} ({len(points)} vertices, center X = {center_x:.2f})")


if __name__ == "__main__":
    main()
