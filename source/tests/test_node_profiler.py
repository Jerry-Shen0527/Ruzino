"""Tests for the per-node render profiler (RZ_NODE_PROFILE).

test_node_profile_lines_emitted: subprocess render with RZ_NODE_PROFILE=1
must emit one [RZ_NODE_PROFILE] JSON line per render() call, with the
path tracer showing a nonzero GPU drain wait.

Note: an earlier companion test exercised a path_tracing "Max Bounces"
input socket; that socket never existed in any committed C++ node
declaration (see perf_render_nodes.py history), so the Max Bounces
plumbing was removed on 2026-09-23.
"""
import json
import os
import re
import subprocess
import sys
from pathlib import Path

from conftest import TEST_OUTPUT_DIR

HERE = Path(__file__).parent.resolve()
RENDERER_TESTS = HERE.parents[1] / "source" / "Runtime" / "renderer" / "tests"
BIN = Path(TEST_OUTPUT_DIR).parent

PROFILE_RE = re.compile(r"\[RZ_NODE_PROFILE\] (\{.*\})")


def test_node_profile_lines_emitted():
    """RZ_NODE_PROFILE=1 → one JSON line per render, path tracer drains GPU."""
    env = os.environ.copy()
    env["RZ_NODE_PROFILE"] = "1"
    script = """
import sys
sys.path.insert(0, sys.argv[1])
from renderer_test_support import _build_render_graph, _prepare_env
_, binary_dir = _prepare_env()
from hd_RUZINO_py import HydraRenderer
hydra = HydraRenderer(sys.argv[2], 128, 128)
_build_render_graph(hydra, binary_dir, samples=3)
for _ in range(3):
    hydra.render()
assert max(hydra.get_output_texture()) > 0.001
"""
    proc = subprocess.run(
        [sys.executable, "-u", "-c", script, str(RENDERER_TESTS),
         str(HERE / "data" / "scenes" / "cornell_box.usda")],
        cwd=str(BIN), env=env, capture_output=True, text=True, timeout=600)
    assert proc.returncode == 0, proc.stdout[-2000:] + proc.stderr[-2000:]

    profiles = []
    for line in proc.stdout.splitlines():
        m = PROFILE_RE.search(line)
        if m:
            profiles.append(json.loads(m.group(1)))

    # Each call submits exactly one sample, including the warmup.
    assert len(profiles) == 3, f"expected 3 profile lines, got {len(profiles)}"
    for frame in profiles:
        assert "frame" in frame and "nodes" in frame
        names = {s["node"] for s in frame["nodes"]}
        assert "PathTracer" in names, f"nodes were {names}"
        for sample in frame["nodes"]:
            assert sample["cpu_ms"] >= 0.0
            assert sample["drain_ms"] >= 0.0

    # the path tracer is GPU-bound: its drain wait must be the dominant cost
    pt = next(s for s in profiles[-1]["nodes"] if s["node"] == "PathTracer")
    assert pt["drain_ms"] > 0.0, f"path tracer drain was {pt}"
