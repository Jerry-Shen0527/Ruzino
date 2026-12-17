// Linear HDR weather composite. History holds only premultiplied cloud
// radiance and opacity. Sky and opaque surfaces are evaluated afresh.
#include "utils/view_cb.h"
import Scene.SceneTypes;
import Scene.Lights.LightData;
import Scene.Lights.HosekSkyState;
import Scene.Lights.HosekSkyEval;
import cloud_intersection;

ConstantBuffer<PlanarViewConstants> view : register(b0);
cbuffer WeatherConstants : register(b1)
{
    float4x4 previousWorldToClip;
    float3 previousEye;
    float deltaTime;
    uint lightCount;
    uint layerSlot;
    uint frame;
    uint steps;
    float history;
    float airDensity;
    uint hasScene;
    uint skipEmpty;
    float rainIntensity;
    float fogDensity;
    float fogHeight;
    float fogBase;
}
StructuredBuffer<VolumeDesc> volumes : register(t0);
StructuredBuffer<LightData> lights : register(t1);
StructuredBuffer<uint> indices : register(t2);
StructuredBuffer<HosekSkyState> skies : register(t3);
Texture2D<float4> lastCloud : register(t4);
Texture2D<float> lastDepth : register(t5);
Texture2D<float4> sceneColor : register(t6);
Texture2D<float4> scenePosition : register(t7);

RWTexture2D<float4> nextCloud : register(u0);
RWTexture2D<float> nextDepth : register(u1);
RWTexture2D<float4> outputColor : register(u2);
RWTexture2D<float4> diagnostics : register(u3);

LightData weatherLight(uint i) { return lights[indices[i]]; }
#include "weather_precipitation.slangh"

float3 weatherFog(float3 color, float3 eye, float3 dir, float distance,
                  float2 offset, float3 ambient, float3 sun, float3 sunDir)
{
    float4 fog = integrateWeatherFog(eye, dir, distance, offset, ambient, sun,
        sunDir, float3(fogDensity, fogHeight, fogBase), lightCount);
    return color * fog.a + fog.rgb;
}

// Optical depth of exponential air along a finite segment. The Hosek
// sky supplies the asymptotic colour, including the solar aureole.
float3 airTransmission(float height, float slope, float distance)
{
    float y = slope * distance / 8000.0;
    float integral = abs(y) < 1e-3 ? 1.0 - 0.5 * y : (1.0 - exp(-y)) / y;
    float tau = airDensity * distance * exp(-max(height, 0.0) / 8000.0) * integral;
    return exp(-tau * float3(0.72, 0.95, 1.42));
}

bool cloudSegment(VolumeDesc vd, float3 eye, float3 dir, float limit,
                  out float start, out float end)
{
    float3 safeDir = dir;
    if (abs(dir.x) < 1e-8) safeDir.x = 1e-8;
    if (abs(dir.y) < 1e-8) safeDir.y = 1e-8;
    if (abs(dir.z) < 1e-8) safeDir.z = 1e-8;
    float3 a = (vd.boundsMin - eye) / safeDir;
    float3 b = (vd.boundsMax - eye) / safeDir;
    float3 lo = min(a, b);
    float3 hi = max(a, b);
    start = max(0.0, max(lo.x, max(lo.y, lo.z)));
    end = min(limit, min(hi.x, min(hi.y, hi.z)));
    return start < end && vd.densityScale > 0.0 && vd.layerTop > vd.layerBottom;
}

// Reject out-of-bounds and disoccluded history. Bilinear taps are tested
// separately so a cloud edge cannot pull in a neighbouring depth layer.
float4 reproject(float3 point, float3 velocity, float4 current, float2 dim,
                 float stepSize, out float weight)
{
    weight = 0.0;
    if (frame == 0 || history <= 0.0 || current.a < 0.01)
        return current;
    float3 prior = point - velocity * deltaTime;
    float4 clip = mul(float4(prior, 1.0), previousWorldToClip);
    if (clip.w <= 0.0)
        return current;
    float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv >= 1.0))
        return current;
    float expected = length(prior - previousEye);
    float tolerance = max(2.5 * stepSize, 0.04 * expected);
    float2 coord = uv * dim - 0.5;
    float2 f = frac(coord);
    float4 sum = float4(0.0);
    float total = 0.0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 offset = int2(i & 1, i >> 1);
        int2 tap = int2(floor(coord)) + offset;
        if (any(tap < 0) || any(tap >= int2(dim)))
            continue;
        float z = lastDepth[tap];
        if (z <= 0.0 || abs(z - expected) > tolerance)
            continue;
        float4 prev = lastCloud[tap];
        float2 w = lerp(1.0 - f, f, float2(offset));
        float confidence = 1.0 - smoothstep(0.18, 0.68, abs(prev.a - current.a));
        float factor = w.x * w.y * confidence;
        sum += factor * prev;
        total += factor;
    }
    weight = min(history, float(frame) / (float(frame) + 1.0)) * total;
    return lerp(current, sum / max(total, 1e-6), weight);
}

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint2 pixel = tid.xy;
    uint2 dim;
    outputColor.GetDimensions(dim.x, dim.y);
    if (any(pixel >= dim))
        return;
    float2 uv = (float2(pixel) + 0.5) / float2(dim);
    float4 viewPos = mul(float4(uv * float2(2, -2) + float2(-1, 1), 1, 1),
                         view.matClipToView);
    float3 dir = normalize(mul(float4(viewPos.xyz / viewPos.w, 0), view.matViewToWorld).xyz);
    float3 eye = mul(float4(0, 0, 0, 1), view.matViewToWorld).xyz;

    float3 sky = float3(0.0);
    float3 haze = float3(0.0);
    float3 ambient = float3(0.0);
    float3 sun = float3(0.0);
    float3 sunDir = float3(0, 1, 0);
    bool haveSun = false;
    for (uint j = 0; j < lightCount; ++j) {
        LightData light = lights[indices[j]];
        if (light.type == uint(LightType::Dome)) {
            if (light.hosekStateIndex != 0u) {
                HosekSkyState state = skies[light.hosekStateIndex];
                float3 local = normalize(mul(float4(dir, 0.0), light.transMat).xyz);
                sky = evalHosekSkyRadiance(state, local, light.dirW, light.intensity);
                // Below the horizon the sky is black, but air over the terrain
                // still scatters light. Use the matching horizon azimuth.
                haze = local.y >= 0.0 ? sky : evalHosekSkyRadiance(
                    state, normalize(float3(local.x, 0.001, local.z)),
                    light.dirW, light.intensity);
                ambient = evalHosekSkyRadiance(
                    state, float3(0, 1, 0), light.dirW, light.intensity);
            } else {
                sky = light.intensity;
                haze = sky;
                ambient = sky;
            }
        } else if (!haveSun && (light.type == uint(LightType::Distant) ||
                                light.type == uint(LightType::Directional))) {
            sunDir = -normalize(light.dirW);
            sun = light.intensity;
            haveSun = true;
        }
    }

    float limit = 1e7;
    float3 behind = sky;
    if (hasScene != 0u) {
        float4 surface = scenePosition[pixel];
        if (surface.w > 0.01) {
            limit = length(surface.xyz - eye);
            float3 air = airTransmission(eye.y, dir.y, limit);
            behind = lerp(haze, sceneColor[pixel].rgb, air);
        }
    }

    float depth = 0.0;
    float weight = 0.0;
    uint skipped = 0;
    float4 cloud = float4(0.0);
    if (layerSlot != 0xffffffffu) {
        VolumeDesc vd = volumes[layerSlot];
        float start, end;
        if (cloudSegment(vd, eye, dir, limit, start, end)) {
            float3 lobes = cloudScatteringLobes(dot(-dir, sunDir), vd.phaseG);
            float stepSize = (end - start) / float(steps);
            // Scramble a base-2 sequence independently per pixel. Aligned
            // groups of 2/4/8 subframes cover the stratum without screen grids.
            uint seed = (pixel.y * dim.x + pixel.x) * 747796405u + 2891336453u;
            uint word = ((seed >> ((seed >> 28u) + 4u)) ^ seed) * 277803737u;
            uint scramble = (word >> 22u) ^ word;
            float jitter = float((reversebits(frame) ^ scramble) >> 8) / 16777216.0;
            uint i = 0;
            while (i < steps) {
                float t = start + (float(i) + jitter) * stepSize;
                float3 p = eye + t * dir;
                float3 coord = cloudNormalizedPos(vd, p);
                float cap = cloudCeiling(vd, cloudCoordinates(vd, coord).xz);
                if (skipEmpty != 0u) {
                    float empty = cloudEmptyDistance(vd, p, dir, cap);
                    if (empty >= 2.0 * stepSize) {
                        uint jump = uint(min(floor(empty / stepSize), float(steps - i)));
                        skipped += jump;
                        i += jump;
                        continue;
                    }
                }
                ++i;
                float d = cloudDensityUnderCeiling(vd, coord, cap);
                if (d <= 0.0)
                    continue;
                float3 li = ambient * (0.55 + 0.80 * coord.y);
                if (haveSun) {
                    float tau = cloudSunDepth(vd, p, sunDir, frac(jitter + 0.37 * i), 7);
                    li += sun * cloudSunScattering(lobes, tau);
                }
                float opacity = (1.0 - cloud.a) * (1.0 - exp(-vd.densityScale * d * stepSize));
                cloud += opacity * float4(li, 1.0);
                depth += opacity * t;
                if (cloud.a > 0.997)
                    break;
            }
            // Repeated samples of the same unobstructed ray need no depth
            // rejection. Include zero-opacity samples or thin wisps sparkle.
            bool sameRay = hasScene == 0u && frame > 0 && deltaTime == 0.0;
            [unroll]
            for (int row = 0; row < 4; ++row)
                sameRay = sameRay && all(previousWorldToClip[row] == view.matWorldToClip[row]);
            if (sameRay) {
                float4 old = lastCloud[pixel];
                weight = min(history, float(frame) / (float(frame) + 1.0));
                depth = lerp(depth, lastDepth[pixel] * old.a, weight);
                cloud = lerp(cloud, old, weight);
                depth /= max(cloud.a, 1e-6);
            } else {
                depth /= max(cloud.a, 1e-6);
                float3 velocity = float3(vd.windXZ.x, 0.0, vd.windXZ.y);
                cloud = reproject(eye + depth * dir, velocity, cloud, float2(dim), stepSize, weight);
            }
        }
    }
    nextCloud[pixel] = cloud;
    nextDepth[pixel] = depth;
    float3 air = airTransmission(eye.y, dir.y, depth);
    float3 lit = lerp(haze * cloud.a, cloud.rgb, air);
    float3 color = lit + (1.0 - cloud.a) * behind;
    if (layerSlot != 0xffffffffu && (rainIntensity > 0.0 || fogDensity > 0.0)) {
        VolumeDesc weather = volumes[layerSlot];
        if (fogDensity > 0.0) {
            float2 offset = weather.windXZ * weather.weatherTime;
            // Integrate to the opaque scene for the background contribution.
            // Nearby clouds need their own shorter fog segment.
            if (cloud.a > 0.0 && depth > 0.0 && depth < min(limit, 900.0)) {
                float3 front = weatherFog(lit / cloud.a, eye, dir, depth, offset, ambient, sun, sunDir);
                float3 back = weatherFog(behind, eye, dir, limit, offset, ambient, sun, sunDir);
                color = lerp(back, front, cloud.a);
            } else {
                color = weatherFog(color, eye, dir, limit, offset, ambient, sun, sunDir);
            }
        }
        if (rainIntensity > 0.0) {
            float pixelAngle = 2.0 * abs(view.matClipToView[1][1]) / dim.y;
            float drops = rainCoverage(eye, dir, limit, weather.windXZ,
                weather.weatherTime, rainIntensity, pixelAngle, fogDensity);
            float3 highlight = ambient * 2.0 + sun * (0.08 + 0.35 * pow(saturate(dot(dir, sunDir)), 8.0));
            color += drops * highlight;
        }
    }
    outputColor[pixel] = float4(color, 1.0);
    diagnostics[pixel] = float4(depth, cloud.a, weight, float(skipped) / float(steps));
}
