# Node profiling — per-node timing (RZ_NODE_PROFILE)

One environment variable, `RZ_NODE_PROFILE=1`, turns on per-node timing for
**both** node-graph executors. Each emits single-line JSON records on stdout
(via spdlog `info`), so any process — editor, headless test, render harness —
can be profiled without code changes. Profiling is off by default and costs
one bool check per node when off.

## Render graph — `[RZ_NODE_PROFILE]`

Emitted by `EagerNodeTreeExecutorRender::execute_tree`
(`source/Runtime/renderer/source/node_exec_eager_render.cpp`), one line per
`render()` call:

```
[RZ_NODE_PROFILE] {"frame":3,"nodes":[{"node":"PathTracer","cpu_ms":1.2,"drain_ms":45.3},...]}
```

* `cpu_ms` — executor-side wall time of the node's `execute()` (includes any
  in-node readback waits).
* `drain_ms` — post-submit wait on Graphics+Copy `EventQuery` markers: the
  serialized GPU cost of everything the node enqueued. GPU-bound nodes show a
  large drain; CPU-bound nodes a large cpu with drain ≈ 0.

Because the drain wait serializes CPU/GPU pipelining, **profiled frame totals
are an upper bound** — compare against an unprofiled run for true frame time;
the per-node split stays valid.

Implementation: `source/Runtime/renderer/include/hd_RUZINO/node_profiler.hpp`
(instance lives in `RenderGlobalPayload`).

Harness (fixed scenario set, per-node tables, CSV/JSON into
`Binaries/Release/test_output/perf_nodes/`):

```
python source/tests/perf_render_nodes.py            # default scenarios
python source/tests/perf_render_nodes.py --only cornell,transmission
```

Test: `source/tests/test_node_profiler.py`.

## Geometry graph — `[RZ_GEOM_PROFILE]`

Emitted by the base `EagerNodeTreeExecutor::execute_tree`
(`source/Core/rznode/core/node_exec_eager.cpp`), one line per cook — covers
headless `RuzinoGraph` scripts, `Stage::tick()` sim zones, and the editor's
geometry graph:

```
[RZ_GEOM_PROFILE] {"frame":3,"nodes":[{"node":"Grid","cpu_ms":0.8,"cached":false},...]}
```

* `cpu_ms` — wall time of the node's `execute()`. **CPU-side attribution
  only**: GPU/CUDA-submitting geometry nodes report their submit cost, not
  the GPU completion time (there is no per-node drain wait on this path).
* `cached` — `true` when the node was skipped because all its sockets were
  executor-cache-valid. A fast graph also shows *why* it was fast; if a cook
  is unexpectedly slow, look for `cached:false` on nodes you expected to be
  cached.
* A synthetic `__post_storage__` row times the storage-sync tail.

Implementation:
`source/Core/rznode/core/include/nodes/core/node_profiler.hpp`
(`NodeTimingProfiler`, a member of `EagerNodeTreeExecutor` — distinct from
hd_RUZINO's render-graph `NodeProfiler`; both live in namespace `Ruzino`, so
the names differ deliberately).

Harness (subprocess scenarios, per-node avg/max + cache-hit rate, CSV/JSON
into `Binaries/Release/test_output/perf_geom_nodes/`):

```
python source/tests/perf_geom_nodes.py
python source/tests/perf_geom_nodes.py --only grid_chain_max --repeats 20
```

Test: `source/tests/test_geom_node_profiler.py` (also asserts the profiler
stays silent without the env var).

### Input changes and parallel timing

The eager executor compares each supplied input with its previous value.
Repeating a comparable scalar in `input_values` can hit the cache. Types
without reliable value equality may still cause a recomputation. For a cold
measurement, change an input or start a fresh graph. To measure cache hits,
repeat a cook with fixed inputs as in `grid_repeat_cook`.

Independent CPU nodes can overlap. Use `g.execution_stats()["execute_ms"]`
for elapsed execution time. Summing the individual node times counts that
overlap more than once. See [execution and lifetime rules](node_execution_plan.md).

`g.setInput(...)` queues a value until the node is scheduled. It works before
the first execution. For structured step results, including cached and failed
nodes, use [execute_traced](graph_workflows.md) without a profiling flag.

## Quick consumption

```
# per-node totals from a log
grep RZ_NODE_PROFILE run.log | tail -1 | sed 's/.*] //' | python -m json.tool

# watch a live process
Ruzino.exe ... 2>&1 | grep RZ_GEOM_PROFILE
```

## Known limitations

* No Editor UI surface and no Python API — the only consumer is stdout JSON
  (plus the two harness scripts).
* Render path: profiling serializes CPU/GPU overlap (upper-bound frame time).
* Geometry path: no GPU-drain attribution; GPU-heavy geometry nodes
  (e.g. CUDA solvers) are underreported.
* `nvrhi::ITimerQuery` is unused project-wide; there is no true GPU
  timer-query pass.
