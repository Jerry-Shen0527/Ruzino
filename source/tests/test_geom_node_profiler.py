"""Tests for the geometry-graph per-node profiler (RZ_GEOM_PROFILE).

The geometry executor (EagerNodeTreeExecutor::execute_tree) emits one
[RZ_GEOM_PROFILE] JSON line per cook when RZ_NODE_PROFILE=1 is set. This test
drives it through the headless Python graph API (ruzino_graph) in a subprocess
(the node plugin is a process-level singleton) and checks:

 1. profiling is OFF by default (no lines without the env var),
 2. every cook emits a line naming the graph's nodes with cpu_ms >= 0,
 3. the executor-cache path is visible: re-cooking an unchanged graph marks
    nodes as "cached":true instead of silently disappearing.
"""

import json
import os
import re
import subprocess
import sys
from pathlib import Path

import pytest

HERE = Path(__file__).parent.resolve()
WORKSPACE = HERE.parent.parent
BIN = WORKSPACE / "Binaries" / "Release"

PROFILE_RE = re.compile(r"\[RZ_GEOM_PROFILE\] (\{.*\})")


def _run_child(profile, repeats=3):
    env = os.environ.copy()
    if profile:
        env["RZ_NODE_PROFILE"] = "1"
    else:
        env.pop("RZ_NODE_PROFILE", None)
    proc = subprocess.run(
        [sys.executable, "-u", str(HERE / "perf_geom_nodes.py"),
         "--child", "grid_chain", "--repeats", str(repeats)],
        cwd=str(BIN), env=env, capture_output=True, text=True, timeout=300)
    assert proc.returncode == 0, (
        f"child failed (exit {proc.returncode}):\n"
        f"{proc.stdout[-1500:]}\n{proc.stderr[-1500:]}")
    frames = []
    for line in proc.stdout.splitlines():
        m = PROFILE_RE.search(line)
        if m:
            frames.append(json.loads(m.group(1)))
    return frames


def test_geom_profile_disabled_by_default():
    frames = _run_child(profile=False)
    assert not frames, (
        "[RZ_GEOM_PROFILE] emitted without RZ_NODE_PROFILE=1 — "
        "the profiler must be gated")


def test_geom_profile_emits_per_node_lines():
    frames = _run_child(profile=True, repeats=3)
    assert len(frames) >= 3, f"expected >=3 profile frames, got {len(frames)}"

    names = {s["node"] for s in frames[0]["nodes"]}
    assert {"Grid", "Transform", "Triangulate"} <= names, (
        f"graph nodes missing from profile: {names}")
    for frame in frames:
        assert "frame" in frame and "nodes" in frame
        for sample in frame["nodes"]:
            assert sample["cpu_ms"] >= 0.0, f"negative cpu_ms: {sample}"


def test_geom_profile_shows_cache_hits():
    """Second cook of an unchanged graph must report cached:true nodes."""
    frames = _run_child(profile=True, repeats=3)
    later = frames[1:]
    any_cached = any(
        sample.get("cached")
        for frame in later
        for sample in frame["nodes"]
        if sample["node"] != "__post_storage__")
    assert any_cached, (
        "no cached:true entries on re-cook — either the executor cache "
        "stopped hitting or the profiler lost the cache-skip path: "
        f"{json.dumps(frames[-1])}")
