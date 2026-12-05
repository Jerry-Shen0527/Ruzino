struct NormalizeConstants {
    uint resolution;
    uint num_samples;
};

ConstantBuffer<NormalizeConstants> normalize_params;
StructuredBuffer<uint> histogram;
RWTexture2D<float4> sample_output;
RWTexture2D<float4> importance_output;
RWTexture2D<float4> delta_output;

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id: SV_DispatchThreadID)
{
    uint2 pixel = dispatch_id.xy;
    uint resolution = normalize_params.resolution;
    if (any(pixel >= resolution)) {
        return;
    }

    uint bin = 2u * (pixel.y * resolution + pixel.x);
    float count = float(histogram[bin]);
    sample_output[pixel] = float4(count.xxx, count);

    // The disk occupies pi/4 of the square and maps to 2*pi steradians.
    float bin_solid_angle = 8.0 / (float(resolution) * float(resolution));
    float coverage = asfloat(histogram[bin + 1]) /
        (float(normalize_params.num_samples) * bin_solid_angle);
    importance_output[pixel] = float4(coverage.xxx, count);

    if (pixel.y == 0 && pixel.x < 2) {
        float delta_count = float(histogram[2u * resolution * resolution + pixel.x]);
        float probability = delta_count / float(normalize_params.num_samples);
        delta_output[pixel] = float4(probability.xxx, delta_count);
    }
}
