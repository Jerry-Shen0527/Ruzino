// Cloud rendering helpers for the procedural path-traced volume.
//
// Like volume_intersection.slang, this is a pure IMPORTABLE MODULE: no
// [shader] entry points, no references to RayPayload/ShadowPayload. The cloud
// hit-group entry points (CloudIntersection / CloudClosestHit /
// CloudShadowHit) live inside path_tracing.slang (same translation unit) so
// they can see the file-level RayPayload and the global buffers.
//
// Shared by the quadrature and tracking paths. Noise coordinates span
// the AABB. Density is bounded by one so densityScale (inverse metres)
// remains a valid extinction majorant for delta tracking.
import Scene.SceneTypes;

// Include the MaterialX stdlib noise library (OSL-derived, pure slang). It
// lives under the MaterialX libraries search root, added to the slang
// session in render_global_payload.cpp::resolve_mtlx_library_path().
#include "stdlib/genslang/lib/mx_noise.slang"

float weatherNoise(float3 p)
{
    return mx_perlin_noise_float(p) + 0.45 * mx_perlin_noise_float(p * 2.13);
}

// Henyey-Greenstein phase function (scalar asymmetry g). Inlined here rather
// than imported from Rendering/Volumes/PhaseFunction.slang because that module
// pulls in the IPhaseFunction interface + anyValueSize import chain, which
// produces DXIL that D3D12 rejects at PSO creation. The math is identical.
float evalHenyeyGreenstein(float cosTheta, float g)
{
    const float denom = 1.0 + g * g + 2.0 * g * cosTheta;
    return (1.0 / (4.0 * 3.14159265358979)) * (1.0 - g * g)
         / (denom * sqrt(max(denom, 1e-8)));
}

// Cloud hit attributes — same shape as VolumeHitAttributes (slab entry/exit),
// kept separate for clarity (a cloud always reports the full segment, whereas
// the wetbrush slab reports only where density crosses a threshold).
struct CloudHitAttributes {
    float tEnter;  // Ray param at cloud AABB entry.
    float tExit;   // Ray param at cloud AABB exit (clamped to RayTCurrent).
};

// Slab AABB ray test in world space (identical math to volume_intersection's
// intersectSlab, duplicated here to keep the cloud module self-contained).
bool cloudIntersectSlab(VolumeDesc vd, out float tEnter, out float tExit)
{
    float3 invD = 1.0 / WorldRayDirection();
    float3 t0 = (vd.boundsMin - WorldRayOrigin()) * invD;
    float3 t1 = (vd.boundsMax - WorldRayOrigin()) * invD;
    float3 tsmaller = min(t0, t1);
    float3 tbigger = max(t0, t1);
    tEnter = max(tsmaller.x, max(tsmaller.y, tsmaller.z));
    tExit = min(tbigger.x, min(tbigger.y, tbigger.z));
    tEnter = max(tEnter, RayTMin());
    tExit = min(tExit, RayTCurrent());
    return tEnter < tExit;
}

// Map a world-space position to normalized [0,1]^3 over the cloud AABB.
float3 cloudNormalizedPos(VolumeDesc vd, float3 p)
{
    return (p - vd.boundsMin) / max(vd.boundsMax - vd.boundsMin, float3(1e-6));
}

// Backtrace the wind in world units. The layer boundaries stay fixed.
// The coarse field follows the bulk velocity. Larger structures turn
// over slowly and small eddies rise through them at a different speed.
float3 cloudCoordinates(VolumeDesc vd, float3 uv)
{
    float2 extent = max(vd.boundsMax.xz - vd.boundsMin.xz, float2(1e-5));
    uv.xz -= vd.windXZ * vd.weatherTime / extent;
    return uv;
}

// Smooth value noise has a bounded slope: the corner values are in [0,1]
// and the derivative of smoothstep is at most 1.5 along either axis.
float cloudCeiling(VolumeDesc vd, float2 xz)
{
    float2 p = xz * vd.noiseFreq.xz * 0.65 + float2(2.37, 0.84);
    float2 cell = floor(p);
    float2 u = smoothstep(0.0, 1.0, frac(p));
    float a = lerp(mx_cell_noise_float(cell), mx_cell_noise_float(cell + float2(1, 0)), u.x);
    float b = lerp(mx_cell_noise_float(cell + float2(0, 1)), mx_cell_noise_float(cell + 1.0), u.x);
    return saturate(1.8 * lerp(a, b, u.y) + 0.12 - vd.coverage);
}

// Distance guaranteed empty by the Lipschitz bound on ceiling - height.
// The integrator advances by an integer number of strata so the surviving
// density samples are identical with and without skipping.
float cloudEmptyDistance(VolumeDesc vd, float3 p, float3 dir, float top)
{
    float3 uv = cloudNormalizedPos(vd, p);
    float3 rate = dir / max(vd.boundsMax - vd.boundsMin, float3(1e-5));
    float band = max(vd.layerTop - vd.layerBottom, 1e-5);
    float h = (uv.y - vd.layerBottom) / band;
    float dh = rate.y / band;
    if (h < 0.0)
        return dh > 0.0 ? -h / dh : 1e10;
    if (h > 1.0)
        return dh < 0.0 ? (1.0 - h) / dh : 1e10;
    float speed = 1.8 * 1.5 * 0.65 * dot(abs(rate.xz * vd.noiseFreq.xz), float2(1.0));
    return max(h - top - 1e-4, 0.0) / max(speed - dh, 1e-8);
}

float3 cloudScatteringLobes(float mu, float g)
{
    g = clamp(g, -0.99, 0.99);
    return float3(
        0.85 * evalHenyeyGreenstein(mu, g) + 0.15 * evalHenyeyGreenstein(mu, -0.25),
        1.15 * evalHenyeyGreenstein(mu, g * 0.35),
        0.90 * evalHenyeyGreenstein(mu, 0.0));
}

float cloudSunScattering(float3 lobes, float tau)
{
    return dot(lobes, exp(-tau * float3(1.0, 0.36, 0.095)));
}

// The weather field is constant along a column. It groups the 3D lobes
// into banks and makes their tops vary in height without stacking a
// different, unrelated set of clouds at each altitude.
float cloudDensityUnderCeiling(VolumeDesc vd, float3 uv, float cap)
{
    float h = (uv.y - vd.layerBottom) / max(vd.layerTop - vd.layerBottom, 1e-5);
    if (h <= 0.0 || h >= 1.0 || vd.layerTop <= vd.layerBottom)
        return 0.0;

    float3 advected = cloudCoordinates(vd, uv);
    if (h >= cap)
        return 0.0;

    float phase = vd.weatherTime * vd.evolutionRate;
    float3 q = advected * vd.noiseFreq;
    q.y -= phase * 0.35;
    float weather = mx_perlin_noise_float(q.xz * 0.47 + float2(3.1, 7.4));
    float top = smoothstep(0.14, 1.0, h);
    float base = 1.0 - smoothstep(0.0, 0.13, h);
    float2 edge = min(uv.xz, 1.0 - uv.xz);
    float side = 1.0 - smoothstep(0.0, 0.075, min(edge.x, edge.y));
    float field = 0.19 + 0.51 * weather - vd.coverage
                - 0.48 * top - 0.55 * base - 0.65 * side;

    // Warp the cellular outline with a few octaves of turbulence. Reject
    // empty regions before the 27-neighbour Worley search.
    float turbulence = mx_fractal_noise_float(q, 4, 2.07, 0.53);
    field += 0.24 * turbulence;
    if (field <= -0.14)
        return 0.0;

    float3 w = advected * vd.worleyFreq;
    w.y -= phase;
    float cell = saturate(mx_worley_noise_float(w * 1.6, 1.0, 0));
    field += 0.28 * (0.50 - cell);
    if (field <= 0.0)
        return 0.0;

    // Subtract detail before remapping. A multiplicative erosion leaves
    // the silhouette intact, particularly on kilometre-thick volumes.
    float detail = mx_fractal_noise_float(w * 6.2 + float3(phase, -phase, 0.0), 3, 2.13, 0.55);
    field -= saturate(vd.detailErosion) * 0.20 * saturate(0.5 + detail);
    return smoothstep(0.0, 0.22, field) * smoothstep(0.0, 0.12, cap - h);
}

float cloudDensity(VolumeDesc vd, float3 p)
{
    float3 uv = cloudNormalizedPos(vd, p);
    return cloudDensityUnderCeiling(vd, uv, cloudCeiling(vd, cloudCoordinates(vd, uv).xz));
}

// Distance from p (inside the AABB) to the AABB exit along the normalized
// direction L — bounds the light march instead of the old fixed half-width
// guess, which under/overshot for anisotropic layers.
float cloudExitDist(VolumeDesc vd, float3 p, float3 L)
{
    // Guard exact-zero components so (bound - p) / L cannot produce 0/0 NaN.
    // (Written with plain ifs: the equivalent select() expression makes slang
    // ICE with "unknown stage" when the whole module is compiled as a
    // multi-stage library.)
    float3 safeL = L;
    if (abs(safeL.x) < 1e-9)
        safeL.x = 1e-9;
    if (abs(safeL.y) < 1e-9)
        safeL.y = 1e-9;
    if (abs(safeL.z) < 1e-9)
        safeL.z = 1e-9;
    float3 t0 = (vd.boundsMin - p) / safeL;
    float3 t1 = (vd.boundsMax - p) / safeL;
    return max(min(max(t0.x, t1.x), min(max(t0.y, t1.y), max(t0.z, t1.z))), 0.0);
}

// Integrate optical depth once and reuse it for all scattering orders.
// Quadratic spacing resolves the sunlit skin even on long grazing paths.
// Each weight is the actual width of its stratum in scene units.
float cloudSunDepth(VolumeDesc vd, float3 p, float3 L, float jitter, int count = 12)
{
    float dist = cloudExitDist(vd, p, L);
    float depth = 0.0;
    float start = 0.0;
    for (int i = 1; i <= count; ++i) {
        float u = float(i) / float(count);
        float end = dist * u * u;
        float t = lerp(start, end, jitter);
        depth += cloudDensity(vd, p + L * t) * (end - start) * vd.densityScale;
        if (depth > 32.0)
            break;
        start = end;
    }
    return depth;
}
