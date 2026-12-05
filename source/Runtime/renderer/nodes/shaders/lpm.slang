#define LPM_BIND_SRV_INPUT_COLOR 0
#define LPM_BIND_UAV_OUTPUT_COLOR 0
#define LPM_BIND_CB_LPM 0
#include "lpm/ffx_lpm_callbacks_hlsl.h"

#define LPM_NO_SETUP 1
#include "lpm/ffx_lpm.h"

void filter_pixel(uint2 pixel)
{
    float4 color = LoadInput(pixel);
    const float peak = max(color.r, max(color.g, color.b));
    if (peak > 0.0) {
        // Avoid a discontinuity on gradients with an exactly zero channel.
        color.rgb = max(color.rgb, peak * 1e-4);
        LpmFilter(color.r, color.g, color.b,
            GetShoulder(), GetCon(), GetSoft(), GetCon2(), GetClip(), GetScaleOnly());
    } else {
        // LPM normalizes by the peak channel. Black only needs output encoding.
        color.rgb = 0.0;
    }

    switch (GetMonitorDisplayMode()) {
        case 0:
            color.rgb = ApplyGamma(color.rgb);
            break;
        case 1:
        case 3:
            color.rgb = ApplyPQ(color.rgb);
            break;
    }
    StoreOutput(pixel, color);
}

FFX_PREFER_WAVE64
[shader("compute")]
[numthreads(64, 1, 1)]
FFX_LPM_EMBED_ROOTSIG_CONTENT
void main(uint3 local_id : SV_GroupThreadID, uint3 group_id : SV_GroupID)
{
    // Each group maps four 8x8 quads covering one 16x16 tile.
    const uint2 pixel = ffxRemapForQuad(local_id.x) + (group_id.xy << 4u);
    filter_pixel(pixel);
    filter_pixel(pixel + uint2(8, 0));
    filter_pixel(pixel + uint2(8, 8));
    filter_pixel(pixel + uint2(0, 8));
}
