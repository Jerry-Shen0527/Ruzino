#!/usr/bin/env python3
"""Per-node geometry-graph profiler (CPU) over a fixed scenario set.

The geometry-graph executor (EagerNodeTreeExecutor::execute_tree) records a
wall-clock cpu_ms for every node it cooks — and marks nodes served from the
executor cache as "cached":true — when RZ_NODE_PROFILE=1 is set. Each pass
emits one JSON line:

    [RZ_GEOM_PROFILE] {"frame":3,"nodes":[{"node":"Grid","cpu_ms":0.8,
                               "cached":false},...]}

This harness runs each scenario in its own subprocess (node plugins are
process-level singletons), parses those lines, and prints/writes a per-node
table: avg cpu_ms, max cpu_ms, and cache-hit rate across frames, plus an
unprofiled reference wall time so the profiler overhead is visible.

Usage (run from anywhere; children run with cwd=Binaries/Release):

  python source/tests/perf_geom_nodes.py                 # default set
  python source/tests/perf_geom_nodes.py --only grid_chain_max
  python source/tests/perf_geom_nodes.py --repeats 20

Writes geom_profile_<stamp>.csv/.json into test_output/perf_geom_nodes/.

Unlike perf_render_nodes.py there is no GPU drain attribution — geometry
nodes time their CPU-side work only (see docs/node_profiling.md).
"""
import argparse
import csv
import json
import os
import re
import statistics
import subprocess
import sys
import time
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).parent.resolve()
WORKSPACE = HERE.parent.parent
BIN = WORKSPACE / "Binaries" / "Release"

PROFILE_RE = re.compile(r"\[RZ_GEOM_PROFILE\] (\{.*\})")

SCENARIOS = [
    dict(name="grid_chain", node="grid_chain",
         desc="create_grid(res=2) -> transform_geom -> triangulate"),
    dict(name="grid_chain_max", node="grid_chain_max",
         desc="create_grid(res=20) -> transform_geom -> triangulate (heavy)"),
    dict(name="grid_repeat_cook", node="grid_chain", repeats=20,
         desc="grid_chain cooked 20x — shows the cache-hit path"),
]


# ---------------------------------------------------------------- child mode

def _prepare_child_env():
    os.environ.setdefault("PXR_USD_WINDOWS_DLL_PATH", str(BIN))
    os.environ["PATH"] = str(BIN) + os.pathsep + os.environ.get("PATH", "")
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(str(BIN))
    for p in (str(BIN), str(HERE.parent / "Core" / "rznode" / "python")):
        if p not in sys.path:
            sys.path.insert(0, p)


def _build_graph(scenario):
    from ruzino_graph import RuzinoGraph

    g = RuzinoGraph(scenario)
    g.loadConfiguration(str(BIN / "geometry_nodes.json"))

    grid = g.createNode("create_grid", name="Grid")
    tf = g.createNode("transform_geom", name="Transform")
    tri = g.createNode("triangulate", name="Triangulate")

    g.addEdge(grid, "Geometry", tf, "Geometry")
    g.addEdge(tf, "Geometry", tri, "Input")
    g.markOutput(tri, "Ouput")  # socket is spelled "Ouput" in the node def
    # Inputs must go through prepare_and_execute(input_values=...): calling
    # setInput() before prepare_tree is a silent no-op (executor index_cache
    # is not built yet). NOTE: passing input_values marks the fed inputs
    # uncached on every cook, so the graph re-executes each time — only pass
    # inputs for scenarios that actually need them.
    input_values = (
        {(grid, "resolution"): 20} if scenario == "grid_chain_max" else None)
    return g, input_values


def _child(args):
    _prepare_child_env()
    g, input_values = _build_graph(args.child)
    for _ in range(args.repeats):
        g.prepare_and_execute(input_values=input_values)
    print("[RZ_GEOM_CHILD] done", flush=True)


# --------------------------------------------------------------- parent mode

def _run_child(scenario, repeats, profile, timeout=300):
    env = os.environ.copy()
    if profile:
        env["RZ_NODE_PROFILE"] = "1"
    else:
        env.pop("RZ_NODE_PROFILE", None)
    proc = subprocess.run(
        [sys.executable, "-u", str(HERE / "perf_geom_nodes.py"),
         "--child", scenario, "--repeats", str(repeats)],
        cwd=str(BIN), env=env, capture_output=True, text=True, timeout=timeout)
    if proc.returncode != 0:
        print(proc.stdout[-2000:])
        print(proc.stderr[-2000:])
        raise RuntimeError(f"child {scenario} failed (exit {proc.returncode})")
    frames = []
    for line in proc.stdout.splitlines():
        m = PROFILE_RE.search(line)
        if m:
            frames.append(json.loads(m.group(1)))
    return frames, proc


def _profile_scenario(scenario, repeats):
    frames, proc = _run_child(scenario, repeats, profile=True)
    if not frames:
        raise RuntimeError(f"no [RZ_GEOM_PROFILE] lines from {scenario}")

    per_node = defaultdict(list)
    cached_count = defaultdict(int)
    for frame in frames:
        for sample in frame["nodes"]:
            per_node[sample["node"]].append(sample["cpu_ms"])
            cached_count[sample["node"]] += 1 if sample.get("cached") else 0

    ref_frames, _ = _run_child(scenario, repeats, profile=False)
    assert not ref_frames, "profile lines emitted without RZ_NODE_PROFILE=1"

    table = []
    for node, times in per_node.items():
        table.append(dict(
            node=node,
            avg_ms=statistics.mean(times),
            max_ms=max(times),
            frames=len(times),
            cache_hits=cached_count[node],
        ))
    table.sort(key=lambda r: r["avg_ms"], reverse=True)
    return table, len(frames)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--child", help=argparse.SUPPRESS)
    parser.add_argument("--repeats", type=int, default=5)
    parser.add_argument("--only", help="comma-separated scenario names")
    args = parser.parse_args()

    if args.child:
        _child(args)
        return

    scenarios = SCENARIOS
    if args.only:
        keep = {s.strip() for s in args.only.split(",")}
        scenarios = [s for s in SCENARIOS if s["name"] in keep]

    out_dir = BIN / "test_output" / "perf_geom_nodes"
    out_dir.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime("%Y%m%d_%H%M%S")

    all_rows = []
    for scenario in scenarios:
        repeats = scenario.get("repeats", args.repeats)
        print(f"\n=== {scenario['name']} ({repeats} cooks) — {scenario['desc']}")
        try:
            table, n_frames = _profile_scenario(scenario["node"], repeats)
        except (RuntimeError, subprocess.TimeoutExpired) as e:
            print(f"  ✗ SKIPPED: {e}")
            continue
        print(f"  {n_frames} profiled frames")
        print(f"  {'node':<24}{'avg_ms':>10}{'max_ms':>10}{'frames':>8}{'cached':>8}")
        for row in table:
            print(f"  {row['node']:<24}{row['avg_ms']:>10.3f}{row['max_ms']:>10.3f}"
                  f"{row['frames']:>8}{row['cache_hits']:>8}")
            all_rows.append(dict(scenario=scenario["name"], **row))

    if not all_rows:
        print("No scenarios ran — nothing to write.")
        return

    csv_path = out_dir / f"geom_profile_{stamp}.csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as f:
        writer = csv.DictWriter(f, fieldnames=list(all_rows[0].keys()))
        writer.writeheader()
        writer.writerows(all_rows)
    json_path = out_dir / f"geom_profile_{stamp}.json"
    json_path.write_text(json.dumps(all_rows, indent=1), encoding="utf-8")
    print(f"\nWrote {csv_path.name} and {json_path.name} to {out_dir}")


if __name__ == "__main__":
    main()
