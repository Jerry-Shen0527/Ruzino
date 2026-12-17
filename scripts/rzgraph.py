"""Discover, check and run trusted local Ruzino node workflows from JSON."""
import argparse
import json
import os
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
BIN = ROOT / "Binaries" / os.environ.get("RZ_BUILD_TYPE", "Release")
_dll_directory = None


def open_graph(name="Ruzino", configs=("geometry_nodes.json",)):
    """Create a graph from a checkout, without requiring a particular cwd."""
    global _dll_directory
    if str(BIN) not in sys.path:
        sys.path.insert(0, str(BIN))
    wrappers = str(ROOT / "source/Core/rznode/python")
    if wrappers not in sys.path:
        sys.path.insert(0, wrappers)
    if hasattr(os, "add_dll_directory") and _dll_directory is None:
        _dll_directory = os.add_dll_directory(str(BIN))
    from ruzino_graph import RuzinoGraph

    graph = RuzinoGraph(name)
    for config in configs:
        path = Path(config)
        graph.loadConfiguration(str(path if path.is_absolute() else BIN / path))
    return graph


def encode(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False)


def unique_keys(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"Duplicate JSON field {key!r}")
        result[key] = value
    return result


def fields(obj, allowed):
    if not isinstance(obj, dict) or set(obj) - allowed:
        raise ValueError(f"Expected an object with fields {sorted(allowed)}, got {obj!r}")


def build_graph(graph, plan):
    fields(plan, {"name", "nodes", "outputs"})
    if "name" in plan and not isinstance(plan["name"], str):
        raise ValueError("Expected a string name")
    if not isinstance(plan["nodes"], list) or not plan["nodes"]:
        raise ValueError("Expected a nonempty nodes array")
    if not isinstance(plan["outputs"], list) or not plan["outputs"]:
        raise ValueError("Expected a nonempty outputs array of node.socket strings")
    nodes = {}
    types = set(graph.node_types())
    for item in plan["nodes"]:
        fields(item, {"id", "type", "inputs"})
        key, kind = item["id"], item["type"]
        if not isinstance(key, str) or not key or "." in key or key in nodes:
            raise ValueError(f"Expected a unique, nonempty node id without dots, got {key!r}")
        if kind not in types:
            raise ValueError(f"{key}: unknown node type {kind!r}. Use list to inspect loaded plugins.")
        if kind in {"simulation_in", "simulation_out", "node_group", "node_group_in", "node_group_out"}:
            raise ValueError(f"{key}: use the Python graph API for groups and simulation zones")
        nodes[key] = graph.createNode(kind, name=key)

    def output(ref):
        if not isinstance(ref, str) or "." not in ref:
            raise ValueError(f"Expected node.socket, got {ref!r}")
        name, port = ref.split(".", 1)
        if name not in nodes:
            raise ValueError(f"Unknown node in {ref!r}")
        node = nodes[name]
        if node.get_output_socket(port).placeholder:
            raise ValueError(f"{ref}: expected a concrete output")
        return node, port

    supplied = set()
    for item in plan["nodes"]:
        node = nodes[item["id"]]
        inputs = item.get("inputs", {})
        if not isinstance(inputs, dict):
            raise ValueError(f"{node.ui_name}: inputs must be an object")
        for port, value in inputs.items():
            if isinstance(value, dict):
                fields(value, {"from"})
                graph.addEdge(*output(value["from"]), node, port)
            else:
                socket = node.get_input_socket(port)
                if socket.placeholder:
                    raise ValueError(f"{node.ui_name}.{port}: connect a concrete output")
                graph.setInput(node, port, value)
                supplied.add((node.node_id, port))
    for ref in plan["outputs"]:
        graph.markOutput(*output(ref))
    if graph.has_cycle():
        raise ValueError("Graph contains a cycle")
    return [f"{node.ui_name}.{s.identifier}" for node in nodes.values() for s in node.inputs
            if not (s.placeholder or s.optional or s.connected_sockets or s.get_raw_value())
            and (node.node_id, s.identifier) not in supplied]


def write_report(report, folder):
    folder.mkdir(parents=True, exist_ok=True)
    data = encode(report)
    template = Path(__file__).with_name("rzgraph.html").read_text(encoding="utf-8")
    # The JSON appears inside a script element. Never let a socket value close it.
    page = template.replace("__TRACE_JSON__", data.replace("<", "\\u003c"))
    (folder / "trace.json").write_text(data + "\n", encoding="utf-8")
    (folder / "index.html").write_text(page, encoding="utf-8")


def run(args):
    plan = {}
    if args.command in ("check", "run"):
        plan = json.loads(args.plan.read_text(encoding="utf-8-sig"), object_pairs_hook=unique_keys)
        if not isinstance(plan, dict):
            raise ValueError("Expected a workflow object")
    graph = open_graph(plan.get("name", "Ruzino"), args.config or ["geometry_nodes.json"])
    if args.command == "list":
        return {"ok": True, "types": graph.node_types()}
    if args.command == "describe":
        from ruzino_trace import describe_node
        return {"ok": True, "nodes": [describe_node(graph.createNode(t)) for t in args.types]}
    missing = build_graph(graph, plan)
    if args.command == "check":
        return {"ok": not missing, "missing": missing, "nodes": len(graph.nodes),
                "links": len(graph.links), "outputs": plan["outputs"]}

    def progress(step):
        print(encode(step), file=sys.stderr, flush=True)

    report = graph.execute_traced(on_step=progress if args.events else None)
    write_report(report, args.out)
    return {"ok": report["ok"], "trace": str(args.out / "trace.json"),
            "viewer": str(args.out / "index.html"),
            "outputs": {key: compact(value) for key, value in report["outputs"].items()},
            "errors": [{"node": s["name"], "error": s["error"]}
                       for s in report["nodes"] if "error" in s]}


def compact(value):
    if isinstance(value, dict):
        return {k: v for k, v in value.items() if k not in ("positions", "indices", "counts")}
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--config", action="append", help="Trusted plugin JSON, repeatable. Default geometry_nodes.json")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("list")
    commands.add_parser("describe").add_argument("types", nargs="+")
    commands.add_parser("check").add_argument("plan", type=Path)
    execute = commands.add_parser("run")
    execute.add_argument("plan", type=Path)
    execute.add_argument("--out", type=Path, default=BIN / "test_output" / "rzgraph")
    execute.add_argument("--events", action="store_true", help="Print each step to stderr as it completes")
    args = parser.parse_args()
    os.environ.setdefault("PXR_WORK_THREAD_LIMIT", "16")
    os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")
    # Reserve stdout for a single JSON object, including when native plugins log.
    channel = os.fdopen(os.dup(sys.stdout.fileno()), "w", encoding="utf-8")
    os.dup2(sys.stderr.fileno(), sys.stdout.fileno())
    try:
        result = run(args)
    except Exception as exc:
        result = {"ok": False, "error": str(exc), "kind": type(exc).__name__}
    with channel:
        print(encode(result), file=channel)
    return 0 if result["ok"] else 1


if __name__ == "__main__":
    sys.exit(main())
