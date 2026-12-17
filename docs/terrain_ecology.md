# Terrain habitat and plant communities

The trail has an opt-in ecology recipe. The editable source is a set of
static Geometry graphs on separate prims. A downstream graph reads Geometry
via Object Info and Publish Geometry, including fields that never need a USD
round trip. Use `graphs.usdc` in Stage to edit and recook. Use the shaded
`shore.usdc`, `rain.usdc` or `dawn.usdc` snapshots for offline rendering.

## Reproduce

Build Release first. From `Binaries/Release` in PowerShell, run one job at a
time. The last command performs five experiments on the actual Stage and
generates an offline inspector with the available completed renders.

```powershell
$env:PXR_WORK_THREAD_LIMIT = "16"
$py = "$HOME/scoop/apps/python313/current/python.exe"
$out = "test_output/ecology/after"
& $py ../../source/tests/procedural_trail.py --out $out --ecology --adaptive --resolution 513
& $py ../../source/tests/render_weather.py --scene "$out/shore.usdc" --trace --width 800 --samples 1024 --out "$out/final"
& $py ../../source/tests/procedural_trail.py --out $out --study
```

Omit `--ecology` and use a separate output folder for the earlier scatter
recipe. Keep a separate folder for each scene so the gallery only picks up
renders of that scene. In ecology mode `--trees 320` is the reference adult
density, and `--trees 0` removes both adult cohorts. `--rainfall` controls
soil input in [0,1], independently of atmospheric rain at exposure time.
`--water-level` sets the mean height of the ripple surface in world units.
The inspector shows precomputed results. Edit Rule or other inputs and export
JSON, then pass it to `--graph` to build a new scene. A supplied JSON already
contains the geometry parameters and takes precedence over generator flags.

## Data flow

1. **River, Guide and Terrain** supply the ripple surface and trail curve.
   Grade Along Curve adds `path_mask` and `path_distance`. The distance
   saturates at Half Width + Falloff. Run **Terrain Habitat** after grading
   and before adaptive subdivision. It requires the regular, square,
   triangulated XZ grid from TerrainGen, with +Y up. The optional water mesh
   accepts triangles and quads. Within its footprint the highest surface
   sets the waterline. Without a connection, Water Level is a global plane.
2. **Canopy** runs two **Terrain Population** nodes. Each feeds **Terrain
   Influence**, which accumulates a named coverage field on the terrain.
   Radius times point width estimates the crown radius. Contributions combine
   as one minus the product of the uncovered fractions. Strength and radius
   are art controls. Changing a tree prototype's actual silhouette does not
   measure a new crown automatically.
3. **Forest** places matching bark and leaf instancers, then populates gaps
   with saplings. **Understory** reads the same final field for ferns, sedges
   and dry grass. **Plant Rosette** builds folded curved blades, or fronds
   with alternating leaflets when Leaflets is positive. Use the same
   nonnegative Yaw Seed on all parts of a plant to synchronize rotations.
   The default of -1 keeps the old alignment.

| Scalar field | Meaning |
| --- | --- |
| `catchment` | Contributing area in square world units. Each sample routes to its steepest lower neighbor among eight, and a sink retains the accumulated area. |
| `slope` | Degrees from horizontal on the regular grid. |
| `clearance` | Ground Y minus water Y. Outside a connected water surface it is set to Bank Height to represent dry ground. |
| `water_coverage` | One inside the water footprint, zero outside. Fractional samples flag triangles crossing its boundary. The trail excludes tree roots from these uncertain cells. |
| `shore` | Proximity to the waterline in [0,1], falling to zero at Bank Height on either side or outside the water mesh. |
| `patch` | Seeded coherent variation in [0,1], with spatial scale controlled by Patch Size. |
| `moisture` | A heuristic in [0,1] using bank height, slope, rainfall, drainage, patches and optional erosion water. |
| `canopy` | Default name of the projected coverage field, in [0,1] for outputs generated from scratch. |

## Rules and stability

A rule is a numeric ExprTk expression using x, y, z and valid, non-reserved
scalar field names. A simple fern rule is
`if(clearance>0 and slope<55, moisture*(.15+canopy), 0)`.
The probability of admitting a candidate is Rule times Density clamped to
[0,1]. Missing symbols, invalid formulas and non-finite evaluations fail the
node. Existing Terrain Scatter Points also reports missing explicit masks.
Both nodes interpolate fields on the actual adaptive triangles.

Each world cell of side Min Distance has one jittered candidate. Per-cell
hash channels determine jitter, acceptance, priority and size independently.
An eligible site survives if no higher-priority eligible neighbor is closer
than Min Distance in XZ. With fixed spacing and seed, a local rule edit has
a one-spacing competition margin. A change to upstream drainage or crown
cover can affect a larger area. Spacing applies within one population.
Use successive influence fields to model competition across populations.
The candidate budget is two million cells per node over the input bounds.

The model describes a single procedurally generated arrangement.
It does not simulate seasons, succession or light transport through the
canopy. DXR still traces the resulting geometry for visible shadows and
reflections. `--study` changes inputs individually and restores the baseline
between runs. Its `study.json` stores XZ positions, scale, full scene counts
and the actual prim graphs executed in each run.

From the repository root, run `python313 scripts/run_all_tests.py test_terrain_ecology`
with the same thread limit to check locality, sampling, water footprint,
rule errors, field composition, adaptive propagation and Stage invalidation.
