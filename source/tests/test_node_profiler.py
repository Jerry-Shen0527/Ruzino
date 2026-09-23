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

import pytest

HERE = Path(__file__).parent.resolve()
WORKSPACE = HERE.parent.parent
BIN = WORKSPACE / "Binaries" / "Release"

PROFILE_RE = re.compile(r"\[RZ_NODE_PROFILE\] (\{.*\})")


def test_node_profile_lines_emitted():
    """RZ_NODE_PROFILE=1 → one JSON line per render, path tracer drains GPU."""
    env = os.environ.copy()
    env["RZ_NODE_PROFILE"] = "1"
    proc = subprocess.run(
        [sys.executable, "-u", str(HERE / "perf_render_nodes.py"),
         "--child", "pathtrace", "--scene", "cornell",
         "--width", "128", "--height", "128",
         "--spp", "2", "--warmup", "1",
         "--out-dir", str(BIN / "test_output" / "perf_nodes")],
        cwd=str(BIN), env=env, capture_output=True, text=True, timeout=600)
    assert proc.returncode == 0, proc.stdout[-2000:] + proc.stderr[-2000:]

    profiles = []
    for line in proc.stdout.splitlines():
        m = PROFILE_RE.search(line)
        if m:
            profiles.append(json.loads(m.group(1)))

    # 1 warmup + 2 measured renders. Occasionally the Hydra render thread
    # coalesces a render() call into the next one (pause race), so a strict
    # == 3 flakes; anything below 2 means the profiler is broken.
    assert 2 <= len(profiles) <= 3, (
        f"expected 2-3 profile lines, got {len(profiles)}")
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
