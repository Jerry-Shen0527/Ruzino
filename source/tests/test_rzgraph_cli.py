"""CLI contract, including native logging, validation and failed execution."""
import json
import subprocess
import sys
from pathlib import Path

from conftest import TEST_OUTPUT_DIR

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/rzgraph.py"
OUT = Path(TEST_OUTPUT_DIR) / "rzgraph_cli"
OUT.mkdir(parents=True, exist_ok=True)


def command(*args, exit_code=0):
    proc = subprocess.run([sys.executable, str(SCRIPT), *map(str, args)],
                          cwd=OUT, capture_output=True, timeout=60)
    assert proc.returncode == exit_code, (proc.stdout, proc.stderr[-1000:])
    result = json.loads(proc.stdout)
    assert result["ok"] == (exit_code == 0)
    return result, proc.stderr


def plan(data):
    path = OUT / "workflow.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    return path


def test_discover_and_run_example():
    schema, _ = command("describe", "create_grid", "triangulate")
    assert schema["nodes"][1]["outputs"][0]["name"] == "Ouput"
    path = ROOT / "scripts/examples/grid.json"
    command("check", path)
    result, logs = command("run", path, "--out", OUT, "--events")
    assert result["outputs"]["三角化.Ouput"]["faces"] == 72
    assert "positions" not in result["outputs"]["三角化.Ouput"]
    trace = json.loads(Path(result["trace"]).read_text(encoding="utf-8"))
    assert [json.loads(line) for line in logs.splitlines() if line.startswith(b"{")] == trace["nodes"]
    html = Path(result["viewer"]).read_text(encoding="utf-8")
    embedded = html.split('id="trace">')[1].split("</script>")[0]
    assert json.loads(embedded) == trace


def test_invalid_port_cycle_and_duplicate_ids():
    config = ("--config", "test_nodes.json")
    types, _ = command(*config, "list")
    assert "add" in types["types"]
    workflow = {"nodes": [{"type": "add", "id": "a"}], "outputs": ["a.v"]}
    result, _ = command(*config, "check", plan(workflow), exit_code=1)
    assert "available_sockets" in result["error"]
    workflow["outputs"] = ["a.value"]
    workflow["nodes"][0]["inputs"] = {"value": {"from": "b.value"}}
    workflow["nodes"].append({"type": "add", "id": "b", "inputs": {"value": {"from": "a.value"}}})
    result, _ = command(*config, "check", plan(workflow), exit_code=1)
    assert "cycle" in result["error"]
    workflow["nodes"][1]["id"] = "a"
    result, _ = command(*config, "run", plan(workflow), exit_code=1)
    assert "unique" in result["error"]


def test_missing_input_report_is_safe_to_embed():
    path = plan({"name": "</script><script>oops()</script>",
                 "nodes": [{"type": "triangulate", "id": "tri"}],
                 "outputs": ["tri.Ouput"]})
    result, _ = command("check", path, exit_code=1)
    assert result["missing"] == ["tri.Input"]
    result, _ = command("run", path, "--out", OUT / "missing", exit_code=1)
    assert "Input" in result["errors"][0]["error"]
    assert "<script>oops()" not in Path(result["viewer"]).read_text(encoding="utf-8")
