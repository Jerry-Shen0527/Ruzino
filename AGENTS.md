# Build and Test Workflow

This document describes the build and test workflow for the Ruzino Framework3D project.
It is a quick reference for AI agents; see `INSTALL.md` for the full installation guide.

## Multi-Agent Collaboration

Multiple agents may edit this repo **concurrently**. Yield rules (no
repo-wide unilateral ops; build/GPU/commit are exclusive; unexpected file
changes are normal — stop and ask on conflict):
`docs/multi_agent_collaboration.md`.

## Project Structure

- `cmake/AddLibrary.cmake`: Thin wrapper (7 lines) that delegates to `source/Core/rznode/cmake/AddLibrary.cmake`
- Configuration flags (`RZNODE_CUDA_EXTRA_FLAGS`, `RZNODE_LINK_PYTHON_TO_NANOBIND`) are set in root `CMakeLists.txt`
- `source/Core/rznode/cmake/AddLibrary.cmake`: Canonical source containing all build logic

## Scripts Quick Reference

| Script | Purpose |
|--------|---------|
| `scripts/build_devshell.ps1` | Windows incremental build inside VS DevShell (fastest dev loop). Supports `-LogFile <path>` to tee ninja output to a log file and `-MachineReadable` to print a `BUILDEXIT=<code>` line — together these replace the old root-level `_build_one.bat` for headless/CI/agent use. |
| `scripts/build_and_install.py` | Full SDK-style configure → build → install → deps → test |
| `scripts/install_deps.py` | Copy runtime deps (DLLs, Python, USD, CUDA) to an install dir; called by `build_and_install.py` |
| `scripts/run_all_tests.py` | Find and run pytest + C++ tests under `source/` and `Binaries/Release/` |
| `scripts/format_and_commit_manager.py` | Format C/C++ changes + recursive commit/push (skips nvrhi) |
| `scripts/install_linux_deps.sh` | apt install Linux system dev packages |
| `scripts/format_and_commit_manager.ps1` | PowerShell launcher for the above (double-click friendly) |

## Prerequisites

- CMake (>= 3.31.5), Ninja
- Python 3.13
- Vulkan SDK 1.3.296
- MSVC (Windows) or Xcode (macOS)

Initial setup:
```bash
git submodule update --init --recursive
```

## Build

### Incremental build (daily development)

If `build/build.ninja` exists, just rebuild:
```bash
cd build
ninja
```

On Windows, `build_devshell.ps1` loads the VS DevShell and runs an incremental build in one step:
```powershell
pwsh -File scripts/build_devshell.ps1            # incremental
pwsh -File scripts/build_devshell.ps1 -Reconfigure # wipe + reconfigure
```

For single-target incremental builds, pass the ninja target to the same script via `-Target`:
```powershell
pwsh -File scripts/build_devshell.ps1 -Target Ruzino              # main app only
pwsh -File scripts/build_devshell.ps1 -Target node_brush_capture  # one node
```

### Fresh configure

```bash
mkdir build && cd build
cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DRUZINO_WITH_CUDA=ON -DUSTC_HOMEWORK_PLUGINS=OFF ..
ninja
```

Build readiness check: `build/build.ninja` and `build/CMakeCache.txt` must exist.

### SDK installation

Use `build_and_install.py` for a self-contained, `find_package(Ruzino)`-ready install. See `INSTALL.md` for details:
```bash
python scripts/build_and_install.py --install-dir ../RuzinoInstall
python scripts/build_and_install.py --install-dir ../RuzinoInstall --with-tests
```

## Test

`run_all_tests.py` finds `tests/` folders under `./source/`, runs pytest on `test_*.py`, and runs matching `*_test.exe` from `./Binaries/Release/`.

```bash
python scripts/run_all_tests.py                 # all tests
python scripts/run_all_tests.py rhi_test        # filter by name
```

- Python tests: `source/*/tests/test_*.py`, run via pytest, 300s timeout each.
- C++ tests: `Binaries/Release/*_test.exe`, 300s timeout each.
- Exit code 0 = all pass, 1 = any failure; failures print their last 50 lines.

For agent-run rendering tests and benchmarks, set `PXR_WORK_THREAD_LIMIT=16`
in the test process environment before launching the renderer.

### Test output layout

All test/render/diagnostic artifacts go to `Binaries/<Build>/test_output/<feature>/`
— **one subdirectory per writer** (pytest suite, render script, or debug node);
no loose files at the `test_output/` root, and nothing in `Binaries/<Build>/`
itself. `source/tests/conftest.py` is the canonical path source (`TEST_OUTPUT_DIR`,
honors `RZ_BUILD_TYPE`); other conftests mirror it. TAG-parameterized scripts
(`render_treegen.py <TAG>`, `render_terrain_forest.py`, ...) write into their own
subdir (`treegen/`, `terrain_forest/`, ...). Rendered PNGs are regenerable
debug output — never commit them (Binaries/ is gitignored anyway).

## Commit

`format_and_commit_manager.py` formats modified C/C++ files and commits recursively across the repo and submodules (depth-first, submodules before root), **always skipping nvrhi**.

- **Quick mode**: auto-formats and only prompts for commit messages.
- **Interactive mode**: lets you select which files to format and confirm each commit/push.

```bash
python scripts/format_and_commit_manager.py
```

## Conventions for Code Changes

1. **Build before testing** so C++ test executables are up to date.
2. **Check build readiness** by verifying `build/build.ninja` exists.
3. **Use the test runner** rather than invoking individual tests manually.
4. **Review failed-test output** — failures show detailed error messages.
5. **Match build type** — build the same type (Release/Debug) the test runner expects.
6. **Installation deps** — run `install_deps.py` after `cmake --install` to copy SDK runtime libraries.
7. **Recursive commits** — use `format_and_commit_manager.py`; it skips the nvrhi submodule.
8. **Prefer new nodes over architecture changes** — when implementing a
   feature in the node system, first try a NEW node (kept generic and
   reusable) instead of modifying existing nodes or the framework; extend
   existing nodes only when a new node genuinely cannot do the job.
   Socket asymmetry: adding extra OUTPUT sockets / output data is fine (a
   node may emit more than before), but adding INPUT sockets changes what
   callers must provide — think twice, prefer optional inputs with sane
   defaults. Socket TYPES: reuse existing ones — Geometry with its
   Mesh/Points/Curve/Instancer components, float/int/bool/string, Gf vecs —
   and carry extra per-element data INSIDE a Geometry (named vertex scalar
   quantities or component fields; the pattern is
   `source/Plugins/TerrainGen/geometry_nodes/terrain_carry.hpp`) instead of
   registering a new socket type. A new socket type is a framework change
   and needs the same justification as any architecture change. Remember a
   new node `.cpp` needs a CMake `add_nodes` update (re-configure) plus
   registration in the owning plugin's JSON.

## Simulation (headless node-graph sim)

Per-frame accumulation across ticks is driven by the **simulation-zone feedback loop**, not by per-node logic; Python-built zones must use `RuzinoGraph.createSimulationZone()` (bare `createNode` leaves `paired_node` null and silently stops accumulating). Full mechanism, `Node::storage` channels, and the three gates a headless `Stage.tick()` loop must open: `docs/simulation_mechanism.md`.

## Editor UI (ImGui)

- Layout persistence: `imgui.ini` lives in `%LOCALAPPDATA%/Ruzino/imgui.ini`
  (override with `RZ_IMGUI_INI`), never in the working directory — test exes
  and the main app used to pollute a shared cwd-level ini with hundreds of
  pointer-keyed window entries.
- Window identity must be stable across runs: pointer-based `##id` suffixes
  break ini restore AND `register_widget` dedup. Widgets with content to key
  on should call `set_unique_id()` (or override `GetWindowUniqueName()` as
  `Display Name##stable_id`); unnamed widgets fall back to a per-run
  construction serial.
- First run (or Window → Reset Layout) builds the default dock layout via
  `BuildDefaultDockLayout()` in `source/Editor/GUI/source/window.cpp`; the
  panel names it docks are the `kPanel*` constants at the top of that file.
  New always-on panels should be added there.
- The stage panels are two top-level widgets sharing a
  `StagePanelsState` (selection + material cache):
  `StageViewerWidget` ("Stage Viewer") and `InspectorWidget` ("Inspector") in
  `usdview_widget/include/widgets/usdtree/usd_fileviewer.h`. Don't draw raw
  `ImGui::Begin` windows from inside a widget — register an IWidget instead.
- Text drawn inside a node-editor canvas must go through
  `CanvasTextUnformatted` / `CanvasText` (nodes/ui/imgui.hpp): the canvas
  scales all vertices by its zoom, so plain `ImGui::Text` blurs once zoomed
  in. The helpers rasterize glyphs at size*zoom (1.92 dynamic fonts) via a
  RAW `AddText` (no item is registered — a zoomed `ImGui::Text` would leak
  its size into the horizontal layout and deform node boxes) and then
  submit exactly one base-size `Dummy` for layout/hover. Side
  panes/popups outside `ed::Begin()/End()` keep plain ImGui calls.
  Interactive widgets inside the canvas (InputText, sliders…) cannot be
  zoom-compensated — keep them base-size on purpose. `node_ui_test`'s zoom
  probe (zoom out then in) pins node-width stability — it lives INSIDE
  nodes_ui_imgui (`create_canvas_zoom_probe_widget`), which is required for
  it to actually exercise the zoom>1 re-rasterization branch (see the
  static-blueprints pitfall below). `NodeEditorWidgetBase::nodes_drawn_hook`
  is the seam for measuring node geometry inside the editor scope.
- **blueprints is a SHARED library (deliberate).** The node-editor keeps a
  process-wide "current editor" pointer (`s_Editor` in the upstream
  imgui_node_editor_api.cpp), exactly like imgui's current context. The SDK
  archive is linked once, into blueprints. This
  does NOT limit editor COUNT — `ed::CreateEditor()` contexts are
  per-widget and unlimited (render graph, geometry graph, MaterialX
  editor coexist; each widget calls `SetCurrentEditor(its own)` in its
  Begin); what must be unique per process is the pointer itself. It used
  to be a STATIC library, giving every module its own copy — an
  `ed::GetNodeSize` call from a test exe crashed at address 0x2E0 reading
  its null copy (this masqueraded as an add_node crash for a while), and
  after widget destruction the DLL-side pointer dangled and
  `GetCurrentZoom` read freed memory. `node_ui_test`'s phase 1 asserts
  `ed::GetCurrentEditor() != nullptr` from the exe while a DLL-side widget
  is alive — that fails if anyone flips blueprints back to STATIC.
  Export macros: `IMGUI_NODE_EDITOR_API`/`BLUEPRINTS_API`. The SDK build
  exports upstream symbols and the blueprints header imports them.
  The ID adapter and the widget's storage callbacks use upstream public APIs.
- `NodeTree::add_node` with an unregistered id used to install a node
  with null typeinfo and crash in `Node::refresh_node` — it now logs and
  returns nullptr (regression-tested in node_ui_test). Runtime `add_node`
  on a live tree is otherwise safe — the tree executor is synchronous.
- Upstream `DestroyEditor` clears the current editor when that context is
  destroyed. Other live contexts stay available.
- The nvrhi backend runs ImGui 1.92's dynamic-texture path
  (`RendererHasTextures`, see `ProcessTextureRequests` in
  `imgui_nvrhi.cpp`): glyphs rasterize on demand, so fonts (incl. the merged
  CJK fallback, msyh/PingFang) need no glyph ranges and no pre-built atlas.
  `Fonts.dynamic_texture_backend_and_cjk_render` in
  `source/Editor/GUI/tests/GUI.cpp` pins this.
- DPI: fonts and style scale by `DeviceManager::GetDPIScaleInfo()` in
  `Window`'s constructor. The process is DPI-unaware by default
  (`enablePerMonitorDPI = false` in the RHI), so the factor is 1.0 today;
  flipping that flag on is an RHI-wide coordinate audit (mouse coords are
  divided by the DPI factor in DeviceManager), not just a UI change.

## Animation dope sheet, timeline & camera rig

- The bottom "Animation" panel (`AnimationWidget` in `usdview_widget`) is a
  Blender-style dope sheet over USD time samples: a channel list (prim
  summary rows + one row per keyed attribute) beside a frame ruler with
  keyframe diamonds, connector lines and a scrub playhead. Keys can be
  selected, dragged to retime, deleted; right-click a row inserts a key at
  the playhead. Docked at the `bottom_id` node of `BuildDefaultDockLayout`.
  Its Camera group lists the SCENE cameras (Stage discovery, main first) —
  the view camera itself is never a row.
- **Timeline ownership is Stage, not the GUI.** `Stage::tick` advances the
  render time while `Stage::is_playing()` — one time code per wall-clock
  second (the editor's tc-as-seconds convention: frames = tc × tps are the
  dope sheet's display layer; `Stage::playback_time_code_range()` is the
  single range source, authored start/end else 0..10); widgets only scrub
  (`set_render_time`) and toggle. `Stage::set_auto_key` is the
  record-dot gate; `StagePanelsState` keeps only selection + material
  cache. `Stage::animation_revision()` is a monotonic counter bumped by
  every keyframe write (animation_keys helpers + the camera lock); the
  dope sheet polls it to rebuild rows without window-event plumbing.
- **View camera = editor state, never scene content.** The free camera is
  `camera::CameraRig` (`source/Runtime/camera`), owned by Stage
  (`get_camera_rig()`), persisted as attributes on the HIDDEN
  `/metadata/ViewCamera` prim (root layer) — closing/reopening the
  viewport or saving the stage restores the exact view. `BaseCamera` no
  longer subclasses `UsdGeomCamera` (lens params are a `GfCamera` on the
  rig). Legacy `/FreeCamera` prims migrate on stage open: KEYED ones are
  adopted as scene cameras (`camera:main` marker), static ones move onto
  the metadata prim and the old prim is hidden (never deleted — usdview
  caches make deletion unsafe). Demo scripts that author
  `third_person:followTarget` on `/FreeCamera` keep working through that
  migration; new code authors it on the rig prim.
- **Scene cameras** are ordinary VISIBLE `UsdGeomCamera` prims discovered
  into `ecs::CameraComponent` (notice-driven like `character:controller`;
  hidden prims excluded). `Stage::get_scene_cameras()` (main first),
  `get/set_main_camera` (`camera:main` marker attr), and
  `create_camera_from_view()` (viewport Camera menu — creates a camera at
  the current view, marks it main, LOCKS the rig to it). Creating a camera
  is optional: without one the rig is simply free.
- **Camera lock** (Blender's lock-camera-to-view; viewport Camera → Lock
  To Camera): `camera::CameraLockSystem` runs inside `Stage::tick`, one
  direction per evaluation with user-input-wins arbitration
  (`CameraRig::consume_user_interaction`). Locked + navigation → the rig
  pose is authored onto the locked camera (auto-key ON = time sample at
  the playhead, which IS the camera-animation authoring workflow; OFF =
  static default for an UNKEYED camera, but once the camera carries keys
  navigation writes the playhead sample regardless — a Default write on a
  keyed camera is shadowed and the follow would snap the view back, the
  "locked keyed camera won't rotate" freeze). Locked + no interaction →
  the camera's
  keyed/edited pose is sampled into the rig — the ONLY path by which the
  view follows animation (a free camera never follows). Unlocked → scene
  cameras untouched by navigation.
- The viewport renders the rig's live pose (`live_camera_frustum`: lens
  from the LOCKED scene camera when locked, else the rig lens). The corner
  axis gizmo (`DrawViewManipulate`) uses the same live frustum — it used
  to read the USD-side camera and froze once the camera had keys.
- Keyframing semantics: with auto-key OFF (default), gizmo and Inspector
  transform edits write at `UsdTimeCode::Default()` — never time samples;
  a key is authored only by the explicit ◆ Key buttons (Inspector
  Transform header, dope-sheet toolbar, row context menu). Cameras key
  like any other prim (a locked camera already carries the live pose
  authored by the lock). The old `camera_key_requested` event is gone.
- USD gotcha: once an attribute has time samples, a Default-time write is
  shadowed at time queries — editing a keyed prim's transform with auto-key
  off appears to do nothing (that's expected; key it explicitly or turn
  auto-key on). The rig is immune by construction: it never carries xform
  samples.
- Key helpers: `widgets/animation/animation_keys.{h,cpp}`
  (InsertTransformKey / DeleteKeyAt / MoveKey; delete/move go through
  `SdfAttributeSpec` because this USD build has no
  `UsdAttribute::ClearTimeSample`). The pure-USD decomposed-authoring half
  lives in `camera/xform_keyframing.{h,cpp}` (shared with the lock) and is
  re-exported inline by animation_keys. Tests:
  `usdview_widget/tests/animation_widget.cpp`,
  `camera/tests/camera_lock.cpp`, `stage/tests/test_camera_rig.py`.
- Interpolation: editor-authored keys live on the DECOMPOSED stack
  (`xformOp:translate` / `xformOp:orient` / `xformOp:scale`, see
  `camera::xform::AuthorLocalTransform`) because USD interpolates that
  stack correctly — translate/scale linearly, orient via quaternion slerp.
  A single `xformOp:transform` matrix op element-lerps instead, which
  DEGENERATES for rotations (midway through a 180-degree yaw the
  interpolated matrix is singular). All write paths author decomposed; a
  legacy matrix op — default value and every time sample — is migrated
  automatically on the first editor write (`EnsureDecomposedStack`). Reads
  go through `GetLocalTransformation` (any stack). Dope-sheet channels are
  therefore per-op (Translate/Orient/Scale rows). Truly exotic stacks
  (hand-built rotate stacks, pivots) stay untouched; the gizmo falls back
  to its old collapse strategy for them.
- Python (stage_py): `set/is_playing`, `set/is_auto_key`,
  `get_scene_cameras`, `get/set_main_camera`, `lock_camera`,
  `unlock_camera`, `get_locked_camera`, `create_camera_from_view`,
  `camera_rig_position`, `animation_revision`.
- Full mechanism doc: `docs/camera_rig.md`.

## Node profiling (per-node timing)

`RZ_NODE_PROFILE=1` enables per-node timing on BOTH executors, emitted as
single-line JSON on stdout: `[RZ_NODE_PROFILE]` for the render graph
(cpu_ms + GPU drain_ms per node) and `[RZ_GEOM_PROFILE]` for the geometry
graph (cpu_ms + `cached` flag per node — cache hits are visible, so a fast
cook shows why it was fast). Aggregation harnesses:
`source/tests/perf_render_nodes.py`, `source/tests/perf_geom_nodes.py`.
Mechanism, caveats (serialized drain = upper-bound frame time;
`input_values` defeats the geometry cache) and consumption recipes:
`docs/node_profiling.md`.

## Character walking demo (gameplay layer)

Third-person walking BOT demo (`source/Runtime/input` + `source/Runtime/character`,
`character:controller` prim marker, called from `Stage::tick`) — run commands,
architecture, headless driving, and the offline-renderer limitations it
exposed are all in `docs/character_walk_demo.md`.

## Troubleshooting

### Build Issues
- cmake fails → check dependencies (see `README.md`)
- ninja fails → try `rm -rf build/*` and reconfigure
- Python must be 3.13
- **Shader-only edits don't propagate to `Binaries/`** → runtime shaders
  (e.g. `usd/hd_RUZINO/resources/callables/*.slang`) are copied by a
  POST_BUILD `copy_directory` on the owning target (e.g. `hd_RUZINO`). If
  only a `.slang` changed, ninja sees nothing to rebuild, the target doesn't
  relink, and the POST_BUILD copy never runs — the old shader keeps loading.
  Workaround: `cmake -E copy_if_different <src.slang> <Binaries/.../dst.slang>`
  (same command the build runs), or touch a C++ file in the target first.
- **`build_devshell.ps1` BuildType corruption** → if `CMakeCache.txt` shows `CMAKE_BUILD_TYPE=$BuildType` (literal, not `Release`), the script's `$BuildType` argument was not interpolated into the cmake `-D` flag. This was fixed: the flag is now quoted (`"-DCMAKE_BUILD_TYPE=$BuildType"`). The script also self-checks the cache on configure failure and prints a diagnostic if the build type is non-standard. A corrupted cache requires deleting `build/` and reconfiguring.

### Test Issues
- C++ tests not found → build first
- Python import errors → install Python dependencies
- Wrong-directory errors → run from project root
- **GPU crash / access violation** (`0xC0000005`, "Windows fatal exception") with no useful stack → set `RZ_RHI_VALIDATION=1` and rerun. This enables the nvrhi validation layer + D3D12 debug runtime, which prints the *actual* resource-misuse (e.g. "Bindings declared in the layout are not present in the binding set: t6" → "Device Removed!") before the crash, instead of a bare access violation. Costs performance, off by default. Also dumps the reflected shader binding map + which slots are bound/NULL when set, so an unbound SRV is named directly. See `rhi.cpp` (`RZ_RHI_VALIDATION` gate) and `program_vars.cpp` (binding dump).
- **`run_all_tests.py` exit code** → 0 = all pass, 1 = any failure. The runner distinguishes `PASSED` / `○ SKIPPED` (whole file skipped, e.g. missing optional dep like torch) / `✗ FAILED (crash: access violation)` (infra crash, not a logic failure).

### Native Debugging with cdb (access-violation crashes)

When a test dies with a bare "Windows fatal exception: access violation" and no
Python-level stack, the cause is in native (C++) code. Use **cdb** (Windows
Console Debugger, ships with the Windows Kits Debuggers) to capture the precise
faulting function, DLL, and source line. This was the workflow that pinned down
the `get_output_texture` type-punning crash (`renderer.cpp:240`) in Aug 2026.

**The helper script wraps it:**
```bash
python scripts/cdb_crash.py -m pytest source/.../test_rendering.py::test_render_basic -s
```
It runs the target under cdb, breaks on the access violation, prints the
exception record + faulting-thread stack + loaded modules, then quits. Look for
`=== Access violation caught ===` and the `Call Site` column.

**For source-level stacks, you need PDBs — use the Debug build:**
1. Build Debug (has `/Zi` + PDBs; Release does not):
   ```powershell
   pwsh -File scripts/build_devshell.ps1 -BuildType Debug -BuildDir build-debug -Reconfigure
   ```
2. Run the test under cdb with `RZ_BUILD_TYPE=Debug` so Python loads the
   **Debug** DLLs (the conftests respect this env var). Mixed Debug/Release
   DLLs corrupt memory and produce false-positive assertions — a pure-Debug run
   is essential:
   ```bash
   cd Binaries/Debug
   PATH="$PWD:$PATH" RZ_BUILD_TYPE=Debug python scripts/cdb_crash.py -m pytest <test> -s
   ```
   With `-lines` and the Debug PDBs, frames annotate as
   `module!Function+0xNN [C:\...\file.cpp @ LINE]`.

**Two gotchas learned the hard way:**
- `run_all_tests.py` captures stdout, so a crash mid-test loses the last logs.
  Run the single failing test directly with `-s` (unbuffered) for pre-crash output.
- A Debug-mode *assertion* (e.g. entt `is_power_of_two`) can be a **false
  positive** if any DLL loaded as Release. Confirm *every* relevant DLL in the
  cdb `ModLoad` lines comes from `Binaries\Debug` before trusting an assertion
  as the root cause. The Release build skips `_ASSERT` (`NDEBUG`), so a real
  logic bug may surface only as a downstream access violation in Release.

### Flame-graph profiling (py-spy — no admin, works on Release)

For "where does the time go" next to the crash workflow above:
`py-spy record -o wb_flame.svg --format flamegraph -r 100 --native --idle -- <real-python> script.py`
(pass the real `scoop/apps/python313/current/python.exe`, not the shim; use
`--format raw` for per-module aggregation, cProfile for the Python-level
phase split). Release DLLs have no PDBs — exported-symbol names in the flame
graph are anchors, not truth; judge by system-DLL leaves and module totals.
Full recipe + interpretation pitfalls (VS/ETW need admin; RelWithDebInfo for
real symbols): `docs/profiling_py_spy.md`. Session artifacts:
`Binaries/Release/test_output/wb_profile/`.

### CRITICAL: never write `&someRefCountPtr`

nvrhi's `RefCountPtr<T>` overloads unary `operator&()` to return `T**` (the
inner `ptr_` member address), not `RefCountPtr*` — it compiles fine and
corrupts silently; two confirmed access-violation cases are dissected in
`docs/nvrhi_refcountptr_pitfall.md`. Rule: take addresses with
`std::addressof(handle)` so swaps go through the proper move operators, and
grep `make_pair(&` / `&field->` / `&it->` whenever an `nvrhi::*Handle` is
involved.

### Environment: elevation & the `python313` interpreter

- **Agent shells are non-admin.** Anything needing elevation (VS sampling
  profiler / VSPerfCmd, `wpr`/xperf ETW tracing, driver installs) fails with
  access errors — stop and ask the user to run it or grant elevation.
- **Three pythons; tests need scoop's 3.13.** `python313` on PATH is a scoop
  **shim wrapper**, and shims break tools that spawn/inspect the python
  process (py-spy: "Failed to find python version"; do NOT hardlink over the
  shim — the exe then can't find its site-packages). For those tools pass the
  real interpreter: `C:/Users/Jerry/scoop/apps/python313/current/python.exe`.
  The SDK python and system `python` (3.12) lack the test deps.
