
import stdlib.genslang.mx_surfaceshader;
import Scene.UsdPreviewSurfaceOpacity;

__exported import stdlib.genslang.mx_surfaceshader;
__exported import VertexData;
import utils.Math.ShadingFrame;

import pbrlib.genslang.mx_roughness_anisotropy;

import pbrlib.genslang.mx_artistic_ior;

import pbrlib.genslang.mx_uniform_edf;

import stdlib.genslang.mx_normalmap;

import pbrlib.genslang.mx_generalized_schlick_bsdf;

import pbrlib.genslang.mx_oren_nayar_diffuse_bsdf;

import pbrlib.genslang.mx_dielectric_bsdf;

import pbrlib.genslang.mx_conductor_bsdf;

import pbrlib.genslang.mx_mix_bsdf;

import pbrlib.genslang.mx_layer_bsdf;

bool is_close(float3 a, float3 b)
{
    const float EPSILON = 1e-5;
    return all(abs(a - b) < float3(EPSILON, EPSILON, EPSILON));
}

void IMP_UsdPreviewSurface_surfaceshader(
    VertexData vd,
    float3 L,
    float3 V,
    uint eta_flipped,
    float3 diffuseColor,
    float3 emissiveColor,
    int useSpecularWorkflow,
    float3 specularColor,
    float metallic,
    float roughness,
    float clearcoat,
    float clearcoatRoughness,
    float opacity,
    int opacityMode,
    float opacityThreshold,
    float ior,
    float3 normal,
    float displacement,
    float occlusion,
    out surfaceshader out1)
{
    float3 geomprop_Tworld_out1 = normalize(vd.tangentWorld);
    const float one_minus_ior_in1_tmp = 1.000000;
    float one_minus_ior_out = one_minus_ior_in1_tmp - ior;
    const float one_plus_ior_in1_tmp = 1.000000;
    float one_plus_ior_out = one_plus_ior_in1_tmp + ior;
    float2 coat_roughness_out = float2(0.0);
    mx_roughness_anisotropy(clearcoatRoughness, 0.000000, coat_roughness_out);
    float3 geomprop_Nworld_out1 = normalize(vd.normalWorld);
    float3 geomprop_Bworld_out1 = normalize(vd.bitangentWorld);
    const float scale_normal_in2_tmp = 0.500000;
    float3 scale_normal_out = normal * scale_normal_in2_tmp;
    float2 specular_roughness_out = float2(0.0);
    mx_roughness_anisotropy(roughness, 0.000000, specular_roughness_out);
    const float inverse_metalness_in1_tmp = 1.000000;
    float inverse_metalness_out = inverse_metalness_in1_tmp - metallic;
    float use_specular_workflow_float_out = float(useSpecularWorkflow);
    float transmission_mix_amount_out = 1.0 -
        usd_preview_surface_opacity(opacity, opacityMode, opacityThreshold)
            .transmission;
    float3 artistic_ior_ior = float3(0.0);
    float3 artistic_ior_extinction = float3(0.0);
    mx_artistic_ior(
        diffuseColor, diffuseColor, artistic_ior_ior, artistic_ior_extinction);
    const float3 specular_color_metallic_bg_tmp =
        float3(1.000000, 1.000000, 1.000000);
    float3 specular_color_metallic_out =
        lerp(specular_color_metallic_bg_tmp, diffuseColor, metallic);
    float R_out = one_minus_ior_out / one_plus_ior_out;
    const float bias_normal_in2_tmp = 0.500000;
    float3 bias_normal_out = scale_normal_out + bias_normal_in2_tmp;
    const float diffuse_bsdf_weight_fg_tmp = 1.000000;
    float diffuse_bsdf_weight_out = lerp(
        inverse_metalness_out,
        diffuse_bsdf_weight_fg_tmp,
        use_specular_workflow_float_out);
    float R_sq_out = R_out * R_out;
    float3 surface_normal_out = float3(0.0);
    mx_normalmap_float(
        bias_normal_out,
        1.000000,
        geomprop_Nworld_out1,
        geomprop_Tworld_out1,
        geomprop_Bworld_out1,
        surface_normal_out);
    float3 coat_F0_out = float3(R_sq_out);
    float3 specular_color_metallic_R_sq_out =
        specular_color_metallic_out * R_sq_out;
    float3 F0_out = lerp(
        specular_color_metallic_R_sq_out,
        specular_color_metallic_out,
        metallic);
    surfaceshader surface_constructor_out =
        surfaceshader(float3(0.0), float3(0.0));
    {
        float3 N = normalize(vd.normalWorld);
        float3 P = vd.positionWorld;
        float occlusion = 1.0;

        // Shadow occlusion

        // Calculate the BSDF response for this light source
        {
            ClosureData closureData =
                ClosureData(CLOSURE_TYPE_REFLECTION, L, V, N, P, occlusion);
            BSDF coat_dielectric_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_generalized_schlick_bsdf(
                closureData,
                clearcoat,
                coat_F0_out,
                float3(1.000000, 1.000000, 1.000000),
                float3(1.000000, 1.000000, 1.000000),
                5.000000,
                coat_roughness_out,
                0.000000,
                1.500000,
                surface_normal_out,
                geomprop_Tworld_out1,
                0,
                0,
                coat_dielectric_bsdf_out);
            BSDF specular_bsdf1_out = BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_generalized_schlick_bsdf(
                closureData,
                1.000000,
                specularColor,
                float3(1.000000, 1.000000, 1.000000),
                float3(1.000000, 1.000000, 1.000000),
                5.000000,
                specular_roughness_out,
                0.000000,
                1.500000,
                surface_normal_out,
                geomprop_Tworld_out1,
                0,
                0,
                specular_bsdf1_out);
            BSDF diffuse_bsdf_out = BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_oren_nayar_diffuse_bsdf(
                closureData,
                diffuse_bsdf_weight_out,
                diffuseColor,
                0.000000,
                surface_normal_out,
                false,
                diffuse_bsdf_out);
            BSDF transmission_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_dielectric_bsdf(
                closureData,
                1.000000,
                float3(1.000000, 1.000000, 1.000000),
                ior,
                float2(0.000000, 0.000000),
                0.000000,
                1.500000,
                surface_normal_out,
                geomprop_Tworld_out1,
                0,
                1,
                transmission_bsdf_out);
            BSDF transmission_mix_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_mix_bsdf(
                closureData,
                diffuse_bsdf_out,
                transmission_bsdf_out,
                transmission_mix_amount_out,
                transmission_mix_out);
            BSDF specular_workflow_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_layer_bsdf(
                closureData,
                specular_bsdf1_out,
                transmission_mix_out,
                specular_workflow_bsdf_out);
            BSDF metalness_metal_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_conductor_bsdf(
                closureData,
                1.000000,
                artistic_ior_ior,
                artistic_ior_extinction,
                specular_roughness_out,
                0.000000,
                1.500000,
                surface_normal_out,
                geomprop_Tworld_out1,
                0,
                metalness_metal_bsdf_out);
            BSDF specular_bsdf2_out = BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_generalized_schlick_bsdf(
                closureData,
                1.000000,
                F0_out,
                float3(1.000000, 1.000000, 1.000000),
                specular_color_metallic_out,
                5.000000,
                specular_roughness_out,
                0.000000,
                1.500000,
                surface_normal_out,
                geomprop_Tworld_out1,
                0,
                0,
                specular_bsdf2_out);
            BSDF metalness_specular_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_layer_bsdf(
                closureData,
                specular_bsdf2_out,
                transmission_mix_out,
                metalness_specular_bsdf_out);
            BSDF metalness_workflow_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_mix_bsdf(
                closureData,
                metalness_metal_bsdf_out,
                metalness_specular_bsdf_out,
                metallic,
                metalness_workflow_bsdf_out);
            BSDF workflow_selector_bsdf_out =
                BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_mix_bsdf(
                closureData,
                specular_workflow_bsdf_out,
                metalness_workflow_bsdf_out,
                use_specular_workflow_float_out,
                workflow_selector_bsdf_out);
            BSDF coat_bsdf_out = BSDF(float3(0.0), float3(1.0), 0.0, 0.0);
            mx_layer_bsdf(
                closureData,
                coat_dielectric_bsdf_out,
                workflow_selector_bsdf_out,
                coat_bsdf_out);

            // Accumulate the light's contribution
            surface_constructor_out.color += coat_bsdf_out.response;
        }

        // // Calculate the BSDF transmission for viewing direction
        {
            surface_constructor_out.color += emissiveColor;
        }
    }

    out1 = surface_constructor_out;
}

import pbrlib.genslang.mx_roughness_anisotropy;
import pbrlib.genslang.lib.mx_microfacet;
import pbrlib.genslang.lib.mx_microfacet_specular;
import pbrlib.genslang.lib.mx_microfacet_diffuse;
import utils.Math.MathHelpers;
#include "utils/Math/MathConstants.slangh"
#include "utils/random.slangh"

// Calculate luminance of a color
float luminance(float3 color)
{
    return dot(color, float3(0.212671, 0.715160, 0.072169));
}

// Exact Fresnel reflectance for USD Preview Surface
float fresnel_dielectric(float cosTheta, float eta)
{
    float sinThetaT2 = (1.0 - cosTheta * cosTheta) / (eta * eta);

    // Check for total internal reflection
    if (sinThetaT2 >= 1.0) {
        return 1.0;
    }

    float cosThetaT = sqrt(1.0 - sinThetaT2);

    float Rs = (cosTheta - eta * cosThetaT) / (cosTheta + eta * cosThetaT);
    float Rp = (eta * cosTheta - cosThetaT) / (eta * cosTheta + cosThetaT);

    return 0.5 * (Rs * Rs + Rp * Rp);
}

struct PreviewSurfaceSampling {
    ShadingFrame frame;
    float3 V;
    float2 base_alpha;
    float2 coat_alpha;
    float diffuse_probability;
    float base_probability;
    float coat_probability;
    float transmission_probability;
    float transmission_throughput;
    float3 transmitted_direction;
};

PreviewSurfaceSampling preview_surface_sampling(
    VertexData vd,
    float3 V,
    float3 diffuse_color,
    bool specular_workflow,
    float3 specular_color,
    float metallic,
    float roughness,
    float clearcoat,
    float clearcoat_roughness,
    float ior,
    float3 normal,
    float transmission,
    uint eta_flipped)
{
    float3 shading_normal;
    mx_normalmap_float(
        normal * 0.5 + 0.5, 1.0, normalize(vd.normalWorld),
        normalize(vd.tangentWorld), normalize(vd.bitangentWorld),
        shading_normal);
    if (dot(shading_normal, V) < 0.0)
        shading_normal = -shading_normal;

    PreviewSurfaceSampling sampling;
    bool valid;
    sampling.frame = ShadingFrame.createSafe(
        shading_normal, float4(vd.tangentWorld, 1.0), valid);
    sampling.V = sampling.frame.toLocal(V);
    mx_roughness_anisotropy(roughness, 0.0, sampling.base_alpha);
    mx_roughness_anisotropy(clearcoat_roughness, 0.0, sampling.coat_alpha);

    float NdotV = clamp(sampling.V.z, M_FLOAT_EPS, 1.0);
    float safe_ior = max(ior, M_FLOAT_EPS);
    float eta = eta_flipped != 0 ? 1.0 / safe_ior : safe_ior;
    float dielectric_fresnel = fresnel_dielectric(NdotV, eta);
    float fresnel = dielectric_fresnel;
    if (specular_workflow) {
        float f0 = saturate(luminance(specular_color));
        fresnel = lerp(f0, 1.0, pow(1.0 - NdotV, 5.0));
        metallic = 0.0;
    }

    float nonmetal = 1.0 - metallic;
    float diffuse_weight =
        (1.0 - fresnel) * (1.0 - transmission) *
        max(0.0, luminance(diffuse_color * nonmetal));
    float transmission_weight = (1.0 - dielectric_fresnel) * transmission;
    float dielectric_weight = diffuse_weight + fresnel + transmission_weight;

    float coat_fresnel = fresnel_dielectric(NdotV, safe_ior);
    sampling.coat_probability = saturate(clearcoat) * coat_fresnel;
    float base_probability = 1.0 - sampling.coat_probability;
    float dielectric_probability = base_probability * nonmetal /
        max(dielectric_weight, M_FLOAT_EPS);
    sampling.diffuse_probability =
        dielectric_probability * diffuse_weight;
    sampling.transmission_probability =
        dielectric_probability * transmission_weight;
    sampling.base_probability = base_probability -
        sampling.diffuse_probability - sampling.transmission_probability;
    sampling.transmitted_direction =
        refract(-sampling.V, float3(0.0, 0.0, 1.0), 1.0 / eta);
    // Radiance crossing a smooth interface is scaled by the squared IOR ratio.
    sampling.transmission_throughput = base_probability * nonmetal *
        transmission_weight / (eta * eta);
    return sampling;
}

float preview_reflection_pdf(float3 V, float3 H, float2 alpha)
{
    float NdotV = max(V.z, M_FLOAT_EPS);
    float D = mx_ggx_NDF(H, alpha);
    float G1 = mx_ggx_smith_G1_aniso(NdotV, V.x, V.y, alpha.x, alpha.y);
    return D * G1 / (4.0 * NdotV);
}

float preview_surface_pdf_local(PreviewSurfaceSampling sampling, float3 L)
{
    if (L.z <= 0.0)
        return 0.0;

    float3 H = normalize(sampling.V + L);
    return sampling.diffuse_probability * L.z * M_1_PI +
        sampling.base_probability *
            preview_reflection_pdf(sampling.V, H, sampling.base_alpha) +
        sampling.coat_probability *
            preview_reflection_pdf(sampling.V, H, sampling.coat_alpha);
}

float eval_preview_surface_pdf(PreviewSurfaceSampling sampling, float3 L)
{
    return preview_surface_pdf_local(sampling, sampling.frame.toLocal(L));
}

float3 sample_preview_surface(
    PreviewSurfaceSampling sampling,
    inout uint seed,
    out float pdf,
    out bool sampled_delta)
{
    float component = random_float(seed);
    sampled_delta = component < sampling.transmission_probability;
    if (sampled_delta) {
        pdf = sampling.transmission_probability;
        return sampling.frame.fromLocal(sampling.transmitted_direction);
    }
    component -= sampling.transmission_probability;
    float2 u = random_float2(seed);
    float3 L;
    if (component < sampling.diffuse_probability) {
        L = sample_cosine_hemisphere_concentric(u, pdf);
    }
    else {
        float2 alpha = component <
            sampling.diffuse_probability + sampling.base_probability
                ? sampling.base_alpha : sampling.coat_alpha;
        float3 H = mx_ggx_importance_sample_VNDF(u, sampling.V, alpha);
        L = reflect(-sampling.V, H);
    }

    pdf = preview_surface_pdf_local(sampling, L);
    return sampling.frame.fromLocal(L);
}
