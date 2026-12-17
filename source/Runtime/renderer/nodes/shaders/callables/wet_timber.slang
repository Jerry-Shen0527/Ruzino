// Weathered horizontal timber, metres. Fibre axis is world X.
// Diffuse substrate under a glossy dielectric film, sampled with a
// cosine / GGX visible-normal mixture. No baked lighting or reflections.
import callable_data;
import cloud_intersection;
import utils.Math.ShadingFrame;
import utils.Math.MathHelpers;
import utils.Spectrum;
#include "utils/random.slangh"

float timberMask(float z, float alpha)
{
    return 2.0 * z / max(z + sqrt(alpha*alpha + (1.0-alpha*alpha)*z*z), 1e-7);
}

float3 timberBSDF(float3 V, float3 L, float3 wood, float a, float mixSpec, out float pdf)
{
    pdf = 0;
    if (L.z <= 0 || V.z <= 0) return float3(0);
    float3 H = normalize(V + L);
    float h = dot(H.xy,H.xy) + a*a*H.z*H.z;
    float D = a*a / (3.14159265 * h*h);
    float k = D * timberMask(V.z,a) / (4.0*V.z);
    pdf = lerp(L.z * 0.31830989, k, mixSpec);
    float F = 0.024 + 0.976 * pow(1.0-saturate(dot(V,H)),5.0);
    return wood * ((1.0-F) * 0.31830989) + F * k * timberMask(L.z,a) / L.z;
}

float3 timberVisibleNormal(float3 V, float a, float2 u)
{
    float3 v = normalize(float3(V.xy * a, V.z));
    float3 t = dot(v.xy,v.xy) > 1e-9 ? normalize(float3(-v.y,v.x,0)) : float3(1,0,0);
    float r = sqrt(u.x);
    float x = r*cos(6.2831853*u.y);
    float y = lerp(sqrt(saturate(1-x*x)), r*sin(6.2831853*u.y), 0.5+0.5*v.z);
    float3 n = x*t + y*cross(v,t) + sqrt(saturate(1-x*x-y*y))*v;
    return normalize(float3(n.xy*a,max(n.z,0.0)));
}

[shader("callable")]
void eval_wet_timber(inout EvalCallableData data)
{
    float3 p = data.vertexInfo.posW;
    float plank = floor(p.z * 5.0);
    float3 q = float3(p.x, plank*1.731, p.z);
    float warp = weatherNoise(q * float3(1.8,1,5));
    float grain = weatherNoise(q * float3(2,1,123) + warp*1.75);
    float fibre = weatherNoise(q * float3(6,1,340) + grain*1.4);
    float film = smoothstep(-0.33,0.18,weatherNoise(q*float3(2.8,1,11)) + grain*0.21);
    float a = lerp(0.132,0.017,film) + 0.012 * abs(fibre);
    float3 wood = float3(0.125,0.064,0.033) *
        clamp(1.0 + grain*0.8 + fibre*0.46 + warp*0.75,0.15,2.0);
    float3 N = data.vertexInfo.normalW;
    float3 bumped = normalize(N + float3(warp*0.013,0,(grain+fibre)*lerp(0.093,0.018,film)));
    if (dot(bumped,data.V) > 0.025 && N.y > 0.97) N = bumped;
    bool valid;
    ShadingFrame frame = ShadingFrame.createSafe(N,float4(1,0,0,1),valid);
    float3 V = frame.toLocal(data.V);
    float mixSpec = lerp(0.36,0.94,pow(1.0-saturate(V.z),2.0));
    float3 L = frame.toLocal(data.L);
    float3 f = timberBSDF(V,L,wood,a,mixSpec,data.bsdfPdfForLightDir);
    float cosine = max(1e-5,dot(data.vertexInfo.normalW,data.L));
    data.color = Spectrum(f * (max(0.0,L.z) / cosine));
    float2 u = random_float2(data.seed);
    float unused;
    float3 nextDir = random_float(data.seed) < mixSpec
        ? reflect(-V,timberVisibleNormal(V,a,u))
        : sample_cosine_hemisphere_concentric(u,unused);
    data.sampledDir = frame.fromLocal(nextDir);
    float3 weight = timberBSDF(V,nextDir,wood,a,mixSpec,data.pdf);
    if (dot(data.sampledDir,data.vertexInfo.faceNormalW) <= 0.0) data.pdf = 0.0;
    data.throughput = Spectrum(weight * max(0.0,nextDir.z));
    data.sampledDelta = false;
    data.emissionLe = Spectrum(0.0);
}
