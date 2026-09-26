"""Regression test for the multi-character brain demo scene.

Scene: scripts/gen_character_brain_demo.py — four BOTs, three carrying FSM
brain graphs (different idle delays / directions / run), one player-driven.
Drives 6 s of headless ticks and asserts each character ended up where its
BRAIN (not the player) sent it:

  * every brain-driven character walked ~speed x walked-time meters along
    its intent axis (bounds derived from the CHARACTERS spec table, loose
    enough for the accel/heading smoothing transients)
  * the brainless /Player stayed put (no input in headless)
  * intent attributes are present on a brain prim (over-specs)

Environment is set up by source/tests/conftest.py.
"""

import subprocess
import sys
from pathlib import Path

import pytest

PROJECT_ROOT = Path(__file__).resolve().parent.parent.parent
BINARY_DIR = PROJECT_ROOT / "Binaries" / "Release"
GEN_SCRIPT = PROJECT_ROOT / "scripts" / "gen_character_brain_demo.py"

DT = 1.0 / 60.0
TOTAL_SECONDS = 6.0
RUN_MULTIPLIER = 1.9   # authored on every character prim
ACCEL_TRANSIENT = 0.15  # ~speed/accel meters lost while velocity ramps up


@pytest.fixture(scope="module")
def scene_path(tmp_path_factory):
    out = tmp_path_factory.mktemp("brain_demo") / "character_brain_demo.usda"
    proc = subprocess.run(
        [sys.executable, str(GEN_SCRIPT), "-o", str(out)],
        capture_output=True, text=True)
    assert proc.returncode == 0, proc.stderr
    return out


@pytest.fixture(scope="module")
def characters():
    sys.path.insert(0, str(PROJECT_ROOT / "scripts"))
    import gen_character_brain_demo as demo
    return demo.CHARACTERS


def _root_xy(stage, prim_path, authored_xy):
    """Composed root XY from the session (modifier) layer over; the authored
    start when no over exists yet (a character that never moved never writes
    one — the controller suppresses no-op writes)."""
    from pxr import Sdf
    layer = Sdf.Layer.Find(stage.get_modifier_layer_identifier())
    prop = layer.GetPropertyAtPath(f"{prim_path}.xformOp:transform")
    if prop is not None and prop.default is not None:
        t = prop.default.ExtractTranslation()
        return float(t[0]), float(t[1])
    return authored_xy


def test_brain_demo_displacements(scene_path, characters):
    try:
        import stage_py
    except ImportError:
        pytest.skip("stage_py not available")

    from pxr import UsdGeom  # noqa: F401  (registers the UsdStage wrapper)
    from pxr import Sdf

    stage = stage_py.Stage(str(scene_path))

    ticks = int(TOTAL_SECONDS / DT)
    for i in range(ticks):
        stage.set_render_time((i + 1) * DT)
        stage.tick(DT)
        stage.finish_tick()

    for spec in characters:
        x, y = _root_xy(stage, f"/{spec['name']}", spec["pos"])
        dx, dy = x - spec["pos"][0], y - spec["pos"][1]

        if spec["brain"] is None:
            # No brain, no player input in headless: must not move.
            assert abs(dx) < 0.2 and abs(dy) < 0.2, (
                f"/{spec['name']} moved ({dx:.3f}, {dy:.3f}) without a brain "
                "or input")
            continue

        brain = spec["brain"]
        walked = TOTAL_SECONDS - brain["after_s"]
        speed = spec["move_speed"] * (
            RUN_MULTIPLIER if brain["run"] else 1.0)
        ideal = speed * walked
        along = dx if brain["move_x"] else dy
        across = dy if brain["move_x"] else dx

        print(f"  /{spec['name']:<10} moved ({dx:+.2f}, {dy:+.2f}), "
              f"ideal along-axis {ideal:.2f}")
        assert ideal * 0.55 - ACCEL_TRANSIENT < along < ideal * 1.1, (
            f"/{spec['name']} along-axis displacement {along:.3f} not in "
            f"expected range around {ideal:.2f}")
        assert abs(across) < 0.3, (
            f"/{spec['name']} drifted {across:.3f} off its intent axis")

    # Brain intent overs must be authored on a brain prim.
    layer = Sdf.Layer.Find(stage.get_modifier_layer_identifier())
    sprinter = next(s for s in characters if s["brain"] and s["brain"]["run"])
    prop = layer.GetPropertyAtPath(
        f"/{sprinter['name']}.character:intentRun")
    assert prop is not None and prop.default is True, (
        "Sprinter's brain never authored character:intentRun=true")
