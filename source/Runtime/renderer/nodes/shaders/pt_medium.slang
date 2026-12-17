// Competing free flights for overlapping cloud and height-fog fields.
// Every query ends at the same nearest surface (or sampled light).
import pt_constants;
import Scene.SceneTypes;
import Scene.BindlessVertexBuffer;
import cloud_intersection;
import cloud_unbiased;
#include "utils/random.slangh"

struct WeatherMedium {
    uint slot;
    float density, height, base;
    float4 optics;  // scattering albedo, HG g, noise amount, reserved
};
StructuredBuffer<WeatherMedium> weatherMedia;

struct MediumEvent {
    float t;
    float albedo;
    float g;
};

// Distance for a sampled optical depth in the exponential envelope.
// Split at the base where density becomes constant. Work relative to the
// current altitude to keep almost-horizontal rays numerically stable.
float heightFlight(float y, float dy, float h, float lengthAtBase)
{
    float below = 0.0;
    if (y <= 0.0) {
        if (dy <= 0.0 || y + lengthAtBase * dy <= 0.0)
            return lengthAtBase;
        below = -y / dy;
        lengthAtBase -= below;
        y = 0.0;
    }
    float rho = exp(-y / h);
    float change = dy * lengthAtBase / h;
    if (dy < 0.0 && rho - change >= 1.0)
        return -y / dy + max(0.0, lengthAtBase - (1.0 - rho) * h / -dy);
    if (rho <= change)
        return 1e30;
    if (abs(change) < 0.0005 * rho)
        return below + lengthAtBase / rho * (1.0 + 0.5 * change / rho);
    return below + (y + h * log(rho - change)) / -dy;
}

bool cloudInterval(VolumeDesc layer, RayDesc ray, inout float t, inout float end)
{
    if (layer.densityScale <= 0.0 || layer.layerTop <= layer.layerBottom)
        return false;
    for (uint i = 0; i < 3; ++i) {
        float a = layer.boundsMin[i] - ray.Origin[i];
        float b = layer.boundsMax[i] - ray.Origin[i];
        float d = ray.Direction[i];
        if (d == 0.0) {
            if (a > 0.0 || b < 0.0)
                return false;
        } else {
            t = max(t, min(a / d, b / d));
            end = min(end, max(a / d, b / d));
        }
    }
    return end > t;
}

// Independent Poisson processes superpose. The first accepted event wins,
// automatically selecting the phase function in proportion to extinction.
// On shadow segments use the same candidates for ratio tracking instead.
float trackMedia(RayDesc ray, bool shadow, inout uint seed, out MediumEvent hit)
{
    hit.t = ray.TMax;
    hit.albedo = 0.0;
    hit.g = 0.0;
    float transmittance = 1.0;
    seed = max(seed, 1u);
    for (uint i = 0; i < ptConstants.mediumCount; ++i) {
        WeatherMedium m = weatherMedia[i];
        VolumeDesc v = volumeDescBuffer[m.slot];
        // A nearby fog event often eliminates the distant cloud entirely.
        [unroll]
        for (uint field = 0; field < 2; ++field) {
            bool fog = field == 0;
            float t = ray.TMin, end = hit.t;
            float peak = 1.0 + 1.4 * m.optics.z;
            if (fog) {
                if (m.density <= 0.0) continue;
            } else if (!cloudInterval(v, ray, t, end)) {
                continue;
            }
            float rate = (fog ? peak * m.density : v.densityScale) * (shadow ? 2.0 : 1.0);
            [loop]
            while (t < end) {
                float step = cloudFlight(random_float(seed), rate);
                if (fog)
                    step = heightFlight(ray.Origin.y + ray.Direction.y * t - m.base,
                                        ray.Direction.y, m.height, step);
                // Ensure progress even for sub-ULP steps far from the origin.
                t = max(t + step, asfloat(asuint(t) + 1u));
                if (t >= end) break;
                float3 p = ray.Origin + ray.Direction * t;
                float acceptance;
                if (fog) {
                    p.xz -= v.windXZ * v.weatherTime;
                    float noise = weatherNoise(p * float3(0.041, 0.0984, 0.041));
                    acceptance = lerp(1.0, clamp(1.0 + 1.4 * noise, 0.12, 2.4), m.optics.z) / peak;
                } else {
                    acceptance = cloudDensity(v, p);
                }
                if (shadow) {
                    transmittance *= 1.0 - 0.5 * acceptance;
                    if (transmittance < 0.01) {
                        if (random_float(seed) >= transmittance * 100.0)
                            return 0.0;
                        transmittance = 0.01;
                    }
                } else if (random_float(seed) < acceptance) {
                    hit.t = t;
                    hit.albedo = fog ? m.optics.x : 1.0;
                    hit.g = fog ? m.optics.y : v.phaseG;
                    break;
                }
            }
        }
    }
    return transmittance;
}
