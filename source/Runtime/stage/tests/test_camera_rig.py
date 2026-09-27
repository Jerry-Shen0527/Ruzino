"""Camera rig / scene-camera / timeline tests (headless, Stage::tick driven).

Pins the three product rules of the view-camera refactor:
  1. The free camera is editor state persisted under the HIDDEN /metadata
     prim — it never appears as scene content.
  2. A free (unlocked) camera NEVER follows animation; only a camera the
     rig is LOCKED to drives the view (through its keyed animation).
  3. Playback advance lives in Stage::tick with the real elapsed dt.
"""
import math

import pytest
from pxr import Usd, Gf
import stage_py


CAMERA_SCENE = """#usda 1.0
(
    timeCodesPerSecond = 24
    startTimeCode = 0
    endTimeCode = 48
    upAxis = "Z"
    metersPerUnit = 1
)

def Camera "ShotCam"
{
    custom bool camera:main = true
    double3 xformOp:translate.timeSamples = { 0: (0, 0, 0), 24: (10, 0, 0) }
    uniform token[] xformOpOrder = ["xformOp:translate"]
}

def Camera "SecondCam"
{
}

def Sphere "AProp"
{
}
"""

EMPTY_SCENE = """#usda 1.0
(
    timeCodesPerSecond = 24
    startTimeCode = 0
    endTimeCode = 48
    upAxis = "Z"
)
"""


def make_stage(tmp_path, name, content):
    path = str(tmp_path / name)
    with open(path, "w", encoding="utf-8") as f:
        f.write(content)
    # pxr.Usd and the C++ stage share one registry per process, so opening
    # the same file here yields the SAME UsdStage instance Stage holds.
    return stage_py.Stage(path), Usd.Stage.Open(path)


def approx_vec(a, b, tol=1e-4):
    return all(math.isclose(x, y, abs_tol=tol) for x, y in zip(a, b))


def test_rig_metadata_prim_is_hidden(tmp_path):
    stage, usd = make_stage(tmp_path, "rig_metadata.usda", EMPTY_SCENE)

    metadata = usd.GetPrimAtPath("/metadata")
    rig_prim = usd.GetPrimAtPath("/metadata/ViewCamera")
    assert metadata and metadata.IsHidden()
    assert rig_prim and rig_prim.IsHidden()
    # A fresh scene never grows a /FreeCamera prim anymore.
    assert not usd.GetPrimAtPath("/FreeCamera")


def test_scene_cameras_discovered_main_first(tmp_path):
    stage, usd = make_stage(tmp_path, "cameras.usda", CAMERA_SCENE)

    cameras = stage.get_scene_cameras()
    assert cameras == ["/ShotCam", "/SecondCam"]
    assert stage.get_main_camera() == "/ShotCam"

    # The hidden rig prim is never a scene camera.
    assert "/metadata/ViewCamera" not in cameras


def test_free_camera_never_follows_animation(tmp_path):
    stage, usd = make_stage(tmp_path, "free_rig.usda", CAMERA_SCENE)

    before = stage.camera_rig_position()
    assert approx_vec(before, (5.0, 5.0, 5.0))  # default framing pose

    stage.set_render_time(24.0)  # ShotCam's keyed end pose is (10, 0, 0)
    for _ in range(5):
        stage.tick(1.0 / 60.0)

    # Rule: unless locked, the free camera does not follow animation.
    assert approx_vec(stage.camera_rig_position(), before)


def test_locked_camera_follows_keyed_animation(tmp_path):
    stage, usd = make_stage(tmp_path, "locked_rig.usda", CAMERA_SCENE)

    stage.lock_camera("/ShotCam")
    stage.set_render_time(12.0)  # halfway between the two translate keys
    stage.tick(1.0 / 60.0)

    # The rig now samples ShotCam's interpolated pose (lerp of translate).
    assert approx_vec(stage.camera_rig_position(), (5.0, 0.0, 0.0), tol=1e-3)

    # Scrubbing further keeps following.
    stage.set_render_time(24.0)
    stage.tick(1.0 / 60.0)
    assert approx_vec(stage.camera_rig_position(), (10.0, 0.0, 0.0), tol=1e-3)

    # Unlock frees the view again — it stops following.
    stage.unlock_camera()
    after_unlock = stage.camera_rig_position()
    stage.set_render_time(0.0)
    stage.tick(1.0 / 60.0)
    assert approx_vec(stage.camera_rig_position(), after_unlock)


def test_playback_advances_in_tick(tmp_path):
    stage, usd = make_stage(tmp_path, "playback.usda", CAMERA_SCENE)

    stage.set_render_time(0.0)
    stage.set_playing(True)
    start = stage.get_render_time()
    stage.tick(0.5)  # half a real second
    delta = stage.get_render_time() - start
    # The editor's tc-as-seconds convention: one time code per wall-clock
    # second (frames = tc * tps are the dope sheet's display layer only).
    assert math.isclose(delta, 0.5, abs_tol=1e-3)

    stage.set_playing(False)
    frozen = stage.get_render_time()
    stage.tick(1.0)
    assert stage.get_render_time() == frozen  # paused => no advance


FIRST_PERSON_SCENE = """#usda 1.0
(
    upAxis = "Z"
)

def Xform "metadata" (
    hidden = true
)
{
    def Xform "ViewCamera"
    {
        custom int rig:mode = 0
        custom double3 rig:position = (1, 2, 3)
        custom double3 rig:direction = (0, -1, 0)
        custom double3 rig:up = (0, 0, 1)
    }
}
"""


def test_first_person_mode_restored_on_open(tmp_path):
    """rig:mode on the persistence prim must restore the FIRST-person rig
    (and with it the rig:* pose attrs) — without it the view always came
    back as the stale third-person spherical pose."""
    stage, usd = make_stage(
        tmp_path, "first_person.usda", FIRST_PERSON_SCENE)

    # Third-person default would be the framing pose (5, 5, 5); the
    # restored first-person pose is rig:position.
    assert approx_vec(stage.camera_rig_position(), (1.0, 2.0, 3.0))
