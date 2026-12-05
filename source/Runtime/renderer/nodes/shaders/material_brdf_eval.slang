import callable_data;
import Scene.BindlessMaterial;
import Scene.BindlessVertexBuffer;
import Scene.VertexInfo;
import utils.Spectrum;
#include "utils/random.slangh"

struct AnalysisConstants {
    float3 view_direction;
    uint material_id;
    float2 uv;
    uint resolution;
    uint num_samples;
    uint pass;
    uint eval_override;
    uint transmission;
};

ConstantBuffer<AnalysisConstants> analysis_params;
RWTexture2D<float4> eval_output;
RWTexture2D<float4> pdf_output;
RWStructuredBuffer<uint> analysis_eval_index;
RWStructuredBuffer<uint> histogram;

static const uint kSelectedCallable = 3;
static const uint kFetchEvaluation = 0xffffffffu;

VertexInfo analysis_vertex()
{
    VertexInfo vertex = {};
    float side = analysis_params.view_direction.z < 0.0 ? -1.0 : 1.0;
    vertex.normalW = float3(0, 0, side);
    vertex.faceNormalW = vertex.normalW;
    vertex.tangentW = float4(1, 0, 0, 1) * side;
    vertex.texC = analysis_params.uv;
    vertex.subsetMaterialID = 0xffffffffu;
    return vertex;
}

void resolve_material(VertexInfo vertex)
{
    uint eval_index = analysis_params.eval_override;
    if (eval_index == kFetchEvaluation) {
        FetchCallableData fetch = {};
        fetch.vertexInfo = vertex;
        fetch.materialBlobID =
            materialHeaderBuffer[analysis_params.material_id].material_blob_id;
        fetch.material_params_index = 0;
        CallShader(kSelectedCallable, fetch);
        eval_index = fetch.shader_type_id;
    }
    analysis_eval_index[0] = eval_index;
}

EvalCallableData analyze(VertexInfo vertex, float3 direction, uint seed)
{
    EvalCallableData evaluation;
    evaluation.color = Spectrum(0.0);
    evaluation.throughput = Spectrum(1.0);
    evaluation.sampledDir = 0.0;
    evaluation.pdf = 0.0;
    evaluation.bsdfPdfForLightDir = 0.0;
    evaluation.emissionLe = Spectrum(0.0);
    evaluation.sampledDelta = false;
    evaluation.vertexInfo = vertex;
    evaluation.material_params_index = 0;
    evaluation.eta_flipped = uint(vertex.normalW.z < 0.0);
    evaluation.V = analysis_params.view_direction;
    evaluation.L = direction;
    evaluation.seed = seed;
    CallShader(analysis_eval_index[0], evaluation);
    return evaluation;
}

// Lambert azimuthal equal-area projection onto the unit disk.
void eval_direction(uint2 pixel, VertexInfo vertex)
{
    float2 disk = (float2(pixel) + 0.5) * (2.0 / float(analysis_params.resolution)) - 1.0;
    float radius_squared = dot(disk, disk);
    if (radius_squared >= 1.0) {
        eval_output[pixel] = 0.0;
        pdf_output[pixel] = 0.0;
        return;
    }

    float side = analysis_params.transmission != 0 ? -vertex.normalW.z : vertex.normalW.z;
    float cosine = 1.0 - radius_squared;
    float3 direction = float3(disk * sqrt(2.0 - radius_squared), side * cosine);
    EvalCallableData evaluation = analyze(vertex, direction, 12345u);
    eval_output[pixel] = float4(evaluation.color.toFloat3(), cosine);
    pdf_output[pixel] = float4(evaluation.bsdfPdfForLightDir.xxx, 1.0);
}

void add_importance(uint index, float value)
{
    uint old_value = histogram[index];
    while (true) {
        uint previous;
        InterlockedCompareExchange(
            histogram[index], old_value, asuint(asfloat(old_value) + value),
            previous);
        if (previous == old_value) {
            return;
        }
        old_value = previous;
    }
}

void count_sample(uint sample_id, VertexInfo vertex)
{
    if (sample_id >= analysis_params.num_samples) {
        return;
    }
    uint seed = sample_id * 1664525u + 1013904223u;
    random_unsigned(seed);
    EvalCallableData evaluation = analyze(vertex, vertex.normalW, seed);
    if (!isfinite(evaluation.pdf) || evaluation.pdf <= 0.0 ||
        !all(isfinite(evaluation.sampledDir)) ||
        dot(evaluation.sampledDir, evaluation.sampledDir) == 0.0) {
        return;
    }

    bool transmission = dot(evaluation.sampledDir, vertex.normalW) < 0.0;
    uint resolution = analysis_params.resolution;
    if (evaluation.sampledDelta) {
        InterlockedAdd(histogram[2u * resolution * resolution + uint(transmission)], 1u);
        return;
    }
    if (transmission != (analysis_params.transmission != 0)) {
        return;
    }

    float2 disk = evaluation.sampledDir.xy / sqrt(1.0 + abs(evaluation.sampledDir.z));
    float2 uv = disk * 0.5 + 0.5;
    uint2 pixel = min(uint2(saturate(uv) * resolution), resolution - 1);
    uint bin = 2u * (pixel.y * resolution + pixel.x);
    InterlockedAdd(histogram[bin], 1u);
    float importance = 1.0 / evaluation.pdf;
    if (isfinite(importance)) {
        add_importance(bin + 1, importance);
    }
}

[shader("raygeneration")]
void AnalyzeBRDF()
{
    uint2 pixel = DispatchRaysIndex().xy;
    VertexInfo vertex = analysis_vertex();
    if (analysis_params.pass == 0) {
        resolve_material(vertex);
    }
    else if (analysis_params.pass == 1) {
        eval_direction(pixel, vertex);
    }
    else {
        count_sample(pixel.y * DispatchRaysDimensions().x + pixel.x, vertex);
    }
}
