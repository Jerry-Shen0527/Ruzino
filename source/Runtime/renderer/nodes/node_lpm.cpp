#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>

// Use the actual OpenUSD internal namespace
using namespace pxr;

// Comparison operators for GfVec2f
inline bool operator<(const GfVec2f& lhs, const GfVec2f& rhs)
{
    if (lhs[0] != rhs[0])
        return lhs[0] < rhs[0];
    return lhs[1] < rhs[1];
}

inline bool operator>(const GfVec2f& lhs, const GfVec2f& rhs)
{
    return rhs < lhs;
}

// Comparison operators for GfVec3f
inline bool operator<(const GfVec3f& lhs, const GfVec3f& rhs)
{
    if (lhs[0] != rhs[0])
        return lhs[0] < rhs[0];
    if (lhs[1] != rhs[1])
        return lhs[1] < rhs[1];
    return lhs[2] < rhs[2];
}

inline bool operator>(const GfVec3f& lhs, const GfVec3f& rhs)
{
    return rhs < lhs;
}

#include <algorithm>

#include "nodes/core/socket_trait.inl"
template<>
struct ValueTrait<pxr::GfVec3f> {
    static constexpr bool has_min = true;
    static constexpr bool has_max = true;
    static constexpr bool has_default = true;
};
template<>
struct ValueTrait<pxr::GfVec2f> {
    static constexpr bool has_min = true;
    static constexpr bool has_max = true;
    static constexpr bool has_default = true;
};

#include "GPUContext/compute_context.hpp"
#define FFX_CPU
static float fs2S;
static float hdr10S;
static uint32_t ctl[24 * 4];

static void LpmSetupOut(uint32_t i, uint32_t* v)
{
    for (int j = 0; j < 4; ++j) {
        ctl[i * 4 + j] = v[j];
    }
}

#include "hd_RUZINO/render_node_base.h"
#include "nodes/core/def/node_def.hpp"

#include <FidelityFX/host/ffx_lpm.h>
#include <FidelityFX/gpu/ffx_core.h>
#include <FidelityFX/gpu/lpm/ffx_lpm.h>

NODE_DEF_OPEN_SCOPE

// Matches the SDK shader's cbLPM layout.
struct LpmConstants {
    uint32_t ctl[24 * 4];
    uint32_t shoulder;
    uint32_t con;
    uint32_t soft;
    uint32_t con2;
    uint32_t clip;
    uint32_t scaleOnly;
    uint32_t displayMode;
    uint32_t pad;
};
static_assert(sizeof(LpmConstants) == 26 * 16);

struct LPMStorage {
    constexpr static bool has_storage = false;

    GfVec2i image_size = GfVec2i(-1, -1);

    // Cached resources
    ProgramHandle cached_program;
    BufferHandle params_cb;
    TextureHandle bound_input, bound_output;
    std::unique_ptr<ProgramVars> cached_program_vars;
    std::unique_ptr<ComputeContext> cached_compute_context;
    nvrhi::SamplerHandle cached_sampler;

    // Cached parameters to detect changes
    float cached_shoulder = -1.0f;
    float cached_softGap = -1.0f;
    float cached_hdrMax = -1.0f;
    float cached_lpmExposure = -1.0f;
    float cached_contrast = -1.0f;
    float cached_shoulderContrast = -1.0f;
    GfVec3f cached_saturation = GfVec3f(-1, -1, -1);
    GfVec3f cached_crosstalk = GfVec3f(-1, -1, -1);
    int cached_colorSpace = -1;
    int cached_displayMode = -1;
    float cached_displayMinLuminance = -1.0f;
    float cached_displayMaxLuminance = -1.0f;
    GfVec2f cached_displayRedPrimary = GfVec2f(-1, -1);
    GfVec2f cached_displayGreenPrimary = GfVec2f(-1, -1);
    GfVec2f cached_displayBluePrimary = GfVec2f(-1, -1);
    GfVec2f cached_displayWhitePoint = GfVec2f(-1, -1);
};

NODE_DECLARATION_FUNCTION(lpm)
{
    b.add_input<nvrhi::TextureHandle>("Input Color");
    b.add_input<float>("Shoulder").min(0.0f).max(2.0f).default_val(1.0f);
    b.add_input<float>("Soft Gap").min(0.0f).max(1.0f).default_val(0.0f);
    b.add_input<float>("HDR Max").min(1.0f).max(10000.0f).default_val(1000.0f);
    b.add_input<float>("LPM Exposure").min(-10.0f).max(10.0f).default_val(0.0f);
    b.add_input<float>("Contrast").min(0.0f).max(2.0f).default_val(1.0f);
    b.add_input<float>("Shoulder Contrast")
        .min(0.0f)
        .max(2.0f)
        .default_val(1.0f);
    b.add_input<pxr::GfVec3f>("Saturation")
        .min(GfVec3f(0.0f, 0.0f, 0.0f))
        .max(GfVec3f(2.0f, 2.0f, 2.0f))
        .default_val(GfVec3f(1.0f, 1.0f, 1.0f));
    b.add_input<pxr::GfVec3f>("Crosstalk")
        .min(GfVec3f(0.0f, 0.0f, 0.0f))
        .max(GfVec3f(1.0f, 1.0f, 1.0f))
        .default_val(GfVec3f(0.0f, 0.0f, 0.0f));
    b.add_input<int>("Color Space")
        .min(0)
        .max(2)
        .default_val(0);  // 0=REC709, 1=P3, 2=REC2020
    b.add_input<int>("Display Mode")
        .min(0)
        .max(5)
        .default_val(0);  // 0=LDR, 1=FSHDR_2084, etc.
    b.add_input<float>("Display Min Luminance")
        .min(0.0f)
        .max(1.0f)
        .default_val(0.0f);
    b.add_input<float>("Display Max Luminance")
        .min(1.0f)
        .max(10000.0f)
        .default_val(1000.0f);
    b.add_input<pxr::GfVec2f>("Display Red Primary")
        .min(GfVec2f(0.0f, 0.0f))
        .max(GfVec2f(1.0f, 1.0f))
        .default_val(GfVec2f(0.64f, 0.33f));
    b.add_input<pxr::GfVec2f>("Display Green Primary")
        .min(GfVec2f(0.0f, 0.0f))
        .max(GfVec2f(1.0f, 1.0f))
        .default_val(GfVec2f(0.30f, 0.60f));
    b.add_input<pxr::GfVec2f>("Display Blue Primary")
        .min(GfVec2f(0.0f, 0.0f))
        .max(GfVec2f(1.0f, 1.0f))
        .default_val(GfVec2f(0.15f, 0.06f));
    b.add_input<pxr::GfVec2f>("Display White Point")
        .min(GfVec2f(0.0f, 0.0f))
        .max(GfVec2f(1.0f, 1.0f))
        .default_val(GfVec2f(0.3127f, 0.3290f));

    b.add_output<nvrhi::TextureHandle>("Output Color");
}
LpmConstants fill_lpm_constants(
    float shoulder,
    float softGap,
    float hdrMax,
    float lpmExposure,
    float contrast,
    float shoulderContrast,
    GfVec3f saturation,
    GfVec3f crosstalk,
    int colorSpace,
    int displayMode,
    float displayMinLuminance,
    float displayMaxLuminance,
    GfVec2f displayRedPrimary,
    GfVec2f displayGreenPrimary,
    GfVec2f displayBluePrimary,
    GfVec2f displayWhitePoint)
{
    // Create constant buffer using FFX LPM constants structure
    LpmConstants lpmConstants = {};

    // Set display mode
    lpmConstants.displayMode = static_cast<uint32_t>(
        displayMode);  // Convert parameters to FFX types for calculation
    FfxFloat32x3 ffxSaturation;
    ffxSaturation[0] = saturation[0];
    ffxSaturation[1] = saturation[1];
    ffxSaturation[2] = saturation[2];

    FfxFloat32x3 ffxCrosstalk;
    ffxCrosstalk[0] = crosstalk[0];
    ffxCrosstalk[1] = crosstalk[1];
    ffxCrosstalk[2] = crosstalk[2];

    FfxFloat32x2 displayMinMaxLuminance;
    displayMinMaxLuminance[0] = displayMinLuminance;
    displayMinMaxLuminance[1] = displayMaxLuminance;

    FfxFloat32x2 fs2R, fs2G, fs2B, fs2W;
    if (displayMode != 0)  // Not LDR mode
    {
        fs2R[0] = displayRedPrimary[0];
        fs2R[1] = displayRedPrimary[1];
        fs2G[0] = displayGreenPrimary[0];
        fs2G[1] = displayGreenPrimary[1];
        fs2B[0] = displayBluePrimary[0];
        fs2B[1] = displayBluePrimary[1];
        fs2W[0] = displayWhitePoint[0];
        fs2W[1] = displayWhitePoint[1];
    }

    // Calculate required scalars for HDR modes
    if (displayMode == 1 || displayMode == 3)  // FSHDR_2084 or HDR10_2084
    {
        hdr10S = LpmHdr10RawScalar(displayMaxLuminance);
    }
    else if (displayMode == 2 || displayMode == 4)  // FSHDR_SCRGB or
                                                    // HDR10_SCRGB
    {
        if (displayMode == 2)  // HDR10_SCRGB
            hdr10S = LpmHdr10ScrgbScalar(displayMaxLuminance);
        else  // FSHDR_SCRGB
            fs2S = LpmFs2ScrgbScalar(displayMinLuminance, displayMaxLuminance);
    }

    // Clear the control array before calculation
    memset(ctl, 0, sizeof(ctl));

    const auto cook_preset = [&](bool con,
                                 bool soft,
                                 bool con2,
                                 bool clip,
                                 bool scale_only,
                                 auto... colors) {
        lpmConstants.con = con;
        lpmConstants.soft = soft;
        lpmConstants.con2 = con2;
        lpmConstants.clip = clip;
        lpmConstants.scaleOnly = scale_only;
        FfxCalculateLpmConsts(
            shoulder != 1.0f,
            con,
            soft,
            con2,
            clip,
            scale_only,
            colors...,
            softGap,
            hdrMax,
            lpmExposure,
            contrast,
            shoulderContrast,
            ffxSaturation,
            ffxCrosstalk);
    };

    // Calculate LPM constants based on color space and display mode
    FfxLpmColorSpace ffxColorSpace = static_cast<FfxLpmColorSpace>(colorSpace);
    FfxLpmDisplayMode ffxDisplayMode =
        static_cast<FfxLpmDisplayMode>(displayMode);

    switch (ffxColorSpace) {
        case FfxLpmColorSpace::FFX_LPM_ColorSpace_REC709: {
            switch (ffxDisplayMode) {
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_LDR: {
                    cook_preset(LPM_CONFIG_709_709, LPM_COLORS_709_709);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_2084: {
                    cook_preset(LPM_CONFIG_FS2RAWPQ_709, LPM_COLORS_FS2RAWPQ_709);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_SCRGB: {
                    cook_preset(LPM_CONFIG_FS2SCRGB_709, LPM_COLORS_FS2SCRGB_709);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_2084: {
                    cook_preset(LPM_CONFIG_HDR10RAW_709, LPM_COLORS_HDR10RAW_709);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_SCRGB: {
                    cook_preset(LPM_CONFIG_HDR10SCRGB_709, LPM_COLORS_HDR10SCRGB_709);
                } break;
            }
        } break;
        case FfxLpmColorSpace::FFX_LPM_ColorSpace_P3: {
            switch (ffxDisplayMode) {
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_LDR: {
                    cook_preset(LPM_CONFIG_709_P3, LPM_COLORS_709_P3);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_2084: {
                    cook_preset(LPM_CONFIG_FS2RAWPQ_P3, LPM_COLORS_FS2RAWPQ_P3);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_SCRGB: {
                    cook_preset(LPM_CONFIG_FS2SCRGB_P3, LPM_COLORS_FS2SCRGB_P3);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_2084: {
                    cook_preset(LPM_CONFIG_HDR10RAW_P3, LPM_COLORS_HDR10RAW_P3);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_SCRGB: {
                    cook_preset(LPM_CONFIG_HDR10SCRGB_P3, LPM_COLORS_HDR10SCRGB_P3);
                } break;
            }
        } break;
        case FfxLpmColorSpace::FFX_LPM_ColorSpace_REC2020: {
            switch (ffxDisplayMode) {
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_LDR: {
                    cook_preset(LPM_CONFIG_709_2020, LPM_COLORS_709_2020);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_2084: {
                    cook_preset(LPM_CONFIG_FS2RAWPQ_2020, LPM_COLORS_FS2RAWPQ_2020);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_FSHDR_SCRGB: {
                    cook_preset(LPM_CONFIG_FS2SCRGB_2020, LPM_COLORS_FS2SCRGB_2020);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_2084: {
                    cook_preset(LPM_CONFIG_HDR10RAW_2020, LPM_COLORS_HDR10RAW_2020);
                } break;
                case FfxLpmDisplayMode::FFX_LPM_DISPLAYMODE_HDR10_SCRGB: {
                    cook_preset(LPM_CONFIG_HDR10SCRGB_2020, LPM_COLORS_HDR10SCRGB_2020);
                } break;
            }
        } break;
        default: break;
    }

    // Copy the calculated control data to the constants structure
    memcpy(lpmConstants.ctl, ctl, sizeof(ctl));

    // Set display mode
    lpmConstants.displayMode = static_cast<uint32_t>(displayMode);

    lpmConstants.shoulder = (shoulderContrast != 1.0f) ? 1 : 0;
    lpmConstants.pad = 0;
    return lpmConstants;
}

NODE_EXECUTION_FUNCTION(lpm)
{
    auto& storage = params.get_storage<LPMStorage&>();

    auto inputColor = params.get_input<nvrhi::TextureHandle>("Input Color");
    auto shoulder = params.get_input<float>("Shoulder");
    auto softGap = params.get_input<float>("Soft Gap");
    auto hdrMax = params.get_input<float>("HDR Max");
    auto lpmExposure = params.get_input<float>("LPM Exposure");
    auto contrast = params.get_input<float>("Contrast");
    auto shoulderContrast = params.get_input<float>("Shoulder Contrast");
    auto saturation = params.get_input<GfVec3f>("Saturation");
    auto crosstalk = params.get_input<GfVec3f>("Crosstalk");
    auto colorSpace = params.get_input<int>("Color Space");
    auto displayMode = params.get_input<int>("Display Mode");
    auto displayMinLuminance = params.get_input<float>("Display Min Luminance");
    auto displayMaxLuminance = params.get_input<float>("Display Max Luminance");
    auto displayRedPrimary = params.get_input<GfVec2f>("Display Red Primary");
    auto displayGreenPrimary =
        params.get_input<GfVec2f>("Display Green Primary");
    auto displayBluePrimary = params.get_input<GfVec2f>("Display Blue Primary");
    auto displayWhitePoint = params.get_input<GfVec2f>("Display White Point");

    auto image_size =
        GfVec2i(inputColor->getDesc().width, inputColor->getDesc().height);

    // Check for size changes
    bool size_changed = (storage.image_size != image_size);
    if (size_changed) {
        storage.image_size = image_size;
    }

    // Check for parameter changes
    bool params_changed =
        storage.cached_shoulder != shoulder ||
        storage.cached_softGap != softGap || storage.cached_hdrMax != hdrMax ||
        storage.cached_lpmExposure != lpmExposure ||
        storage.cached_contrast != contrast ||
        storage.cached_shoulderContrast != shoulderContrast ||
        storage.cached_saturation != saturation ||
        storage.cached_crosstalk != crosstalk ||
        storage.cached_colorSpace != colorSpace ||
        storage.cached_displayMode != displayMode ||
        storage.cached_displayMinLuminance != displayMinLuminance ||
        storage.cached_displayMaxLuminance != displayMaxLuminance ||
        storage.cached_displayRedPrimary != displayRedPrimary ||
        storage.cached_displayGreenPrimary != displayGreenPrimary ||
        storage.cached_displayBluePrimary != displayBluePrimary ||
        storage.cached_displayWhitePoint != displayWhitePoint;

    // Create program if not cached
    if (!storage.cached_program) {
        ProgramDesc cs_program_desc;
        cs_program_desc.shaderType = nvrhi::ShaderType::Compute;
        cs_program_desc.set_path("lpm.slang").set_entry_name("main");

        std::vector<ShaderMacro> macros;
        macros.push_back({ "FFX_HALF", "0" });
        macros.push_back({ "FFX_GPU", "1" });
        macros.push_back({ "FFX_HLSL", "1" });
        macros.push_back({ "FFX_HLSL_SM", "65" });

        cs_program_desc.define(macros);
        storage.cached_program = resource_allocator.create(cs_program_desc);
        CHECK_PROGRAM_ERROR(storage.cached_program);
    }

    // Create sampler if not cached
    if (!storage.cached_sampler) {
        nvrhi::SamplerDesc samplerDesc;
        samplerDesc.addressU = nvrhi::SamplerAddressMode::Clamp;
        samplerDesc.addressV = nvrhi::SamplerAddressMode::Clamp;
        samplerDesc.addressW = nvrhi::SamplerAddressMode::Clamp;
        storage.cached_sampler = resource_allocator.create(samplerDesc);
    }

    // Create output texture
    auto inputDesc = inputColor->getDesc();
    auto outputColor = resource_allocator.create(inputDesc);

    bool any_change = size_changed || params_changed ||
                      storage.bound_input.Get() != inputColor.Get() ||
                      storage.bound_output.Get() != outputColor.Get();

    // Rebuild cached resources only when necessary
    if (any_change || !storage.cached_program_vars ||
        !storage.cached_compute_context) {
        storage.cached_compute_context.reset();
        storage.cached_program_vars.reset();
        storage.bound_input = inputColor;
        storage.bound_output = outputColor;
        // Update cached parameters
        storage.cached_shoulder = shoulder;
        storage.cached_softGap = softGap;
        storage.cached_hdrMax = hdrMax;
        storage.cached_lpmExposure = lpmExposure;
        storage.cached_contrast = contrast;
        storage.cached_shoulderContrast = shoulderContrast;
        storage.cached_saturation = saturation;
        storage.cached_crosstalk = crosstalk;
        storage.cached_colorSpace = colorSpace;
        storage.cached_displayMode = displayMode;
        storage.cached_displayMinLuminance = displayMinLuminance;
        storage.cached_displayMaxLuminance = displayMaxLuminance;
        storage.cached_displayRedPrimary = displayRedPrimary;
        storage.cached_displayGreenPrimary = displayGreenPrimary;
        storage.cached_displayBluePrimary = displayBluePrimary;
        storage.cached_displayWhitePoint = displayWhitePoint;

        // Calculate LPM constants
        LpmConstants lpmConstants = fill_lpm_constants(
            shoulder,
            softGap,
            hdrMax,
            lpmExposure,
            contrast,
            shoulderContrast,
            saturation,
            crosstalk,
            colorSpace,
            displayMode,
            displayMinLuminance,
            displayMaxLuminance,
            displayRedPrimary,
            displayGreenPrimary,
            displayBluePrimary,
            displayWhitePoint);

        // Create program vars
        storage.cached_program_vars = std::make_unique<ProgramVars>(
            resource_allocator, storage.cached_program);

        ProgramVars& program_vars = *storage.cached_program_vars;
        program_vars["r_input_color"] = inputColor;
        program_vars["rw_output_color"] = outputColor;

        storage.params_cb = create_constant_buffer(
            params, lpmConstants, OutputLifetime::Persistent);
        program_vars["cbLPM"] = storage.params_cb;

        program_vars["s_LinearClamp"] = storage.cached_sampler;

        program_vars.finish_setting_vars();

        // Create compute context
        storage.cached_compute_context =
            std::make_unique<ComputeContext>(resource_allocator, program_vars);
        storage.cached_compute_context->finish_setting_pso();
    }

    // Execute compute shader
    storage.cached_compute_context->begin();
    storage.cached_compute_context->dispatch(
        {}, *storage.cached_program_vars, image_size[0], 16, image_size[1], 16);
    storage.cached_compute_context->finish();

    params.set_output("Output Color", outputColor);

    return true;
}

NODE_DECLARATION_UI(lpm);

NODE_DEF_CLOSE_SCOPE
