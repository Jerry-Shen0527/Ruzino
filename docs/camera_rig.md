# Camera rig: view camera, scene cameras and the lock

This is the mechanism doc for the view-camera refactor (2026-09). The rules
it implements:

1. **The free camera is editor state, stored in USD but hidden** — it lives
   under `/metadata/ViewCamera` (prim metadata `hidden = true`), never as
   scene content.
2. **A free camera never follows animation.** The thing that follows
   animation is a scene camera the rig is LOCKED to.
3. **Creating a camera is optional.** With no scene camera everything still
   works — the rig flies free, nothing in the scene is touched. Same as
   Blender.

## Modules and ownership

| Piece | Home | Notes |
|---|---|---|
| `BaseCamera` / `First-` / `ThirdPersonCamera` | `source/Runtime/camera` | Moved out of usdview_widget; no `UsdGeomCamera` base class. Lens = `pxr::GfCamera` on the rig (defaults: 50mm, 20.955×15.2908, clip 1..2000). |
| `camera::CameraRig` | `source/Runtime/camera` | Mode + camera instance + `locked_to` + interaction arbitration + persistence. **Owned by `Stage`** (`get_camera_rig()`), so the pose survives viewport close/reopen. |
| `camera::CameraLockSystem` | `source/Runtime/camera` | Static `update()` — the bidirectional lock sync, called from `Stage::tick`. |
| `camera::xform::*` | `source/Runtime/camera` | Pure-USD decomposed-transform authoring (`EnsureDecomposedStack` / `AuthorLocalTransform` / `GetLocalTransform` / ...), shared with usdview_widget's `animation_keys` (which re-exports it). |
| `ecs::CameraComponent` | `source/Runtime/stage` | On every visible `UsdGeomCamera` prim entity; `is_main` mirrors the `camera:main` marker attr. Attached by the same notice-driven discovery as `character:controller` (`Stage::attach_camera`). |

Why the rig is a plain Stage member (like `input_state_`) instead of an
entt component: there is exactly one rig, nothing joins against it, and the
lock system already reaches it by reference. The ECS is used where it pays
off — scene-camera discovery (`registry.view<ecs::CameraComponent>`).

## Persistence (hidden, in USD)

`CameraRig::EnsureMetadataPrim` (called per stage open):

- defines `/metadata` and `/metadata/ViewCamera`, both with prim metadata
  `hidden = true` (root layer);
- binds the camera to the prim (`third_person:target/distance/yaw/pitch`
  for third person, `rig:position/direction/up` for first person,
  `move_speed`, lens attrs) and loads them;
- migrates a legacy `/FreeCamera` if present:
  - **has transform keys** → adopted as a scene camera (`camera:main`
    authored), stays visible, keeps its animation;
  - **static** → its state attrs are copied onto the rig prim, its pose
    loaded, and the old prim is marked hidden (never deleted — usdview's
    caches make deletion unsafe);
- a fresh stage gets the default framing pose `LookAt((5,5,5), origin)`.

Writes happen on interaction ticks (`SavePose` from the cameras' own
`Animate`) plus `Stage::~Stage`. The Stage tree filters `IsHidden()` prims,
and scene-camera discovery excludes hidden camera prims — the metadata
prim can never appear as content.

## Lock semantics (`CameraLockSystem::update`, called in `Stage::tick`)

One direction per evaluation, arbitration "user input wins":

| State | Direction | What is authored |
|---|---|---|
| locked + user navigated | rig → camera | auto-key ON: time sample at the playhead (this is the camera-animation authoring workflow — fly the view, the camera records); OFF: static default for an unkeyed camera — but once the camera carries keys, the playhead sample (a Default write is shadowed; the follow would snap the view back) |
| locked + no interaction | camera → rig | the camera's pose at the render time is sampled into the rig (keyed animation during playback — slerp via the decomposed stack — and Inspector/gizmo edits inbetween) |
| unlocked | — | navigation never touches any scene camera |

Interaction arbitration: the cameras set `HadInteractionLastFrame` during
`Animate()`; out-of-band pose writers (wheel zoom, ViewManipulate, python)
call `MarkInteraction()`, which `Animate()` folds into the per-tick flag.
The lock reads-and-resets it via `CameraRig::consume_user_interaction()`.
When following, the third-person spherical state is resynced from the
sampled pose so the next `Animate()` reproduces it instead of snapping
back.

Lock targets are expected at stage root (the lock authors/reads the LOCAL
transform).

## Timeline

Playback advance lives in `Stage::tick` (`advance_playback`): render time
moves by `dt` — one time code per wall-clock second, the editor's
tc-as-seconds convention (frames = tc × tps are the dope sheet's display
layer; `Stage::playback_time_code_range()` is the single range source,
authored start/end else 0..10), wrapping. The GUI only scrubs and toggles
(`Stage::set_playing` / `set_render_time`) — this replaces the old
per-UI-frame `+= 1/60` advance, which coupled playback speed to the UI
frame rate and was invisible to headless `Stage::tick` loops. `auto_key`
is also Stage state; `StagePanelsState` keeps only selection + materials.

`Stage::animation_revision()` is bumped by every keyframe write
(`animation_keys::InsertTransformKey`/`Delete*`/`MoveKey` and the lock's
auto-key authoring); the dope sheet polls it each frame, so lock-driven
keys refresh the rows without window-event plumbing.

## Viewport integration (`UsdviewEngine`)

- The widget forwards raw input into `rig_->camera()->*Update` between
  ticks; rig animation, lock sync, view-frame publishing (camera-relative
  gameplay movement) all run inside `Stage::tick`.
- `live_camera_frustum`: lens from the LOCKED scene camera at the render
  time when locked (you are looking through it), else the rig lens;
  transform always the live pose.
- The corner axis gizmo (`DrawViewManipulate`) uses the same live frustum.
  It used to read the USD-side camera pose; once a camera had keys,
  Default-time queries were shadowed and the gizmo froze at the last
  keyed sample while the view kept moving.
- The Camera menu: first/third person, Follow Character (the
  `third_person:followTarget` attr, now on the rig prim),
  **Lock To Camera** (scene cameras + Unlock) and
  **Create Camera From View** (`Stage::create_camera_from_view()` —
  creates `/Cameras/camera_N` at the view pose, marks it main, locks).

## Follow target compatibility

Demo scripts (`gen_character_walk_scene.py`, `gen_character_brain_demo.py`)
author `third_person:followTarget` on `/FreeCamera`; the rig's migration
copies it onto `/metadata/ViewCamera`, and the per-tick
`read_follow_target_attr` picks it up. New code should author it directly
on the rig prim.

## Python (stage_py)

`set_playing` / `is_playing`, `set_auto_key` / `is_auto_key`,
`get_scene_cameras`, `get_main_camera`, `set_main_camera`, `lock_camera`,
`unlock_camera`, `get_locked_camera`, `create_camera_from_view`,
`camera_rig_position`, `animation_revision`.

## Tests

- `source/Runtime/camera/tests/camera_lock.cpp` — hidden prim creation,
  persistence roundtrip, both `/FreeCamera` migration branches, lock
  follow (interpolated), navigation→camera with auto-key on/off, unlocked
  rig never touches cameras.
- `source/Runtime/stage/tests/test_camera_rig.py` — the three product
  rules, headless through `Stage::tick`: rig metadata hidden, camera
  discovery main-first, free camera doesn't follow animation, locked
  camera follows keyed animation (and stops after unlock), playback
  advances in tick and pauses cleanly.
