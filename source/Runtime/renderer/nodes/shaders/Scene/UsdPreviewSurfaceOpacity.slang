struct UsdPreviewSurfaceOpacity {
    float coverage;
    float transmission;
    float shadow_opacity;
};

UsdPreviewSurfaceOpacity usd_preview_surface_opacity(
    float opacity, int mode, float threshold)
{
    UsdPreviewSurfaceOpacity result;
    opacity = saturate(opacity);
    if (threshold > 0.0) {
        result.coverage = opacity >= threshold ? 1.0 : 0.0;
        result.transmission = 0.0;
        result.shadow_opacity = result.coverage;
    }
    else {
        bool presence = mode == 1;
        result.coverage = presence ? opacity : 1.0;
        result.transmission = presence ? 0.0 : 1.0 - opacity;
        // Straight visibility rays approximate transparent shadow transport.
        result.shadow_opacity = opacity;
    }
    return result;
}
