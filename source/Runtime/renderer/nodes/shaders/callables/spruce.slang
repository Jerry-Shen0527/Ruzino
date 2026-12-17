// Thin needles. The two hemispheres represent diffuse reflection through
// the waxy surface and filtered light exiting on the other side.
import callable_data;
import utils.Math.ShadingFrame;
import utils.Math.MathHelpers;
import utils.Spectrum;
#include "utils/random.slangh"

[shader("callable")]
void eval_spruce(inout EvalCallableData data)
{
    float2 uv = saturate(data.vertexInfo.texC);
    float age = smoothstep(0.24,1.0,uv.x+0.44*uv.y);
    float midrib = 1.0-smoothstep(0.004,0.031,uv.y);
    float3 p = data.vertexInfo.posW;
    float variation = 0.93+0.14*sin(dot(p,float3(5.4,3.2,6.7)));
    float3 green = lerp(float3(.035,.082,.056),float3(.125,.204,.084),age)*variation;
    float3 reflected = lerp(green,float3(.082,.046,.020),midrib);
    float3 transmitted = green*float3(.78,.64,.52)*(1.0-midrib);
    float prob = 0.38*(1.0-midrib);
    bool valid;
    ShadingFrame frame = ShadingFrame.createSafe(data.vertexInfo.normalW,
        data.vertexInfo.tangentW,valid);
    float cosine = dot(data.vertexInfo.normalW,data.L);
    const float invPi = 0.318309886;
    data.color = Spectrum((cosine>=0 ? reflected:transmitted)*invPi);
    data.bsdfPdfForLightDir = abs(cosine)*invPi*(cosine>=0 ? 1.0-prob:prob);
    float unused;
    float3 localDir = sample_cosine_hemisphere_concentric(random_float2(data.seed),unused);
    bool back = random_float(data.seed)<prob;
    float factor = localDir.z*invPi;
    if (back) localDir.z = -localDir.z;
    data.sampledDir = frame.fromLocal(localDir);
    data.pdf = factor*(back ? prob : 1.0-prob);
    data.throughput = Spectrum((back ? transmitted : reflected)*factor);
    data.emissionLe = Spectrum(0.0);
    data.sampledDelta = false;
}
