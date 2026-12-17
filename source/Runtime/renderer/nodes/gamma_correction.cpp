#include <cmath>

#include "hd_RUZINO/image_filter.hpp"
#include "nodes/core/def/node_def.hpp"
#include "nvrhi/nvrhi.h"

NODE_DEF_OPEN_SCOPE

NODE_DECLARATION_FUNCTION(gamma_correction)
{
    b.add_input<nvrhi::TextureHandle>("Texture");
    b.add_input<float>("Gamma").min(0.1f).max(5.0f).default_val(2.2f);
    b.add_output<nvrhi::TextureHandle>("Corrected");
}

NODE_EXECUTION_FUNCTION(gamma_correction)
{
    const auto gamma = params.get_input<float>("Gamma");
    if (!std::isfinite(gamma) || gamma <= 0.f) {
        params.set_error("Gamma must be finite and positive");
        return false;
    }
    static const ImageFilter filter{
        "gamma_correction.slang", "Gamma", 32, 32
    };
    return filter.run(params, "Texture", "Corrected", gamma);
}

NODE_DECLARATION_UI(gamma_correction);
NODE_DEF_CLOSE_SCOPE
