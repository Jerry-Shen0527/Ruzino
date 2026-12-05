import pbrlib.genslang.lib.mx_microfacet_specular;

// Convert a visible microfacet normal density to a refracted direction density.
// V and L point away from the interface, and eta is eta_outgoing / eta_incident.
float mx_rough_transmission_jacobian(
    float3 N, float3 V, float3 L, float eta, out float3 H, out float VdotH)
{
    float3 weighted_half = V + eta * L;
    float length_squared = dot(weighted_half, weighted_half);
    H = float3(0.0);
    VdotH = 0.0;
    if (!(eta > 0.0 && eta != 1.0 && length_squared > 0.0))
        return 0.0;

    H = weighted_half * rsqrt(length_squared);
    if (dot(H, N) < 0.0)
        H = -H;

    VdotH = min(dot(V, H), 1.0);
    float LdotH = dot(L, H);
    if (!(VdotH > 0.0 && LdotH < 0.0))
        return 0.0;

    return eta * eta * (-LdotH) / length_squared;
}

float3 mx_surface_transmission(
    float3 N,
    float3 V,
    float3 L,
    float3 X,
    float2 alpha,
    int distribution,
    FresnelData fd,
    float3 tint)
{
    float eta = fd.ior.x;
    float3 H;
    float VdotH;
    float jacobian = mx_rough_transmission_jacobian(N, V, L, eta, H, VdotH);
    if (jacobian == 0.0)
        return float3(0.0);

    float3 Y = cross(N, X);
    float NdotL = clamp(abs(dot(N, L)), M_FLOAT_EPS, 1.0);
    float NdotV = clamp(dot(N, V), M_FLOAT_EPS, 1.0);
    float3 Ht = float3(dot(H, X), dot(H, Y), dot(H, N));

    float3 T = float3(1.0) - mx_compute_fresnel(VdotH, fd);
    float D = mx_ggx_NDF(Ht, alpha);
    float G = mx_ggx_smith_G2(NdotL, NdotV, mx_average_alpha(alpha));
    // Closure response already includes |N dot L|. Radiance transport also
    // scales by the inverse square of the relative IOR.
    return T * D * G * VdotH * jacobian * tint / (NdotV * eta * eta);
}
