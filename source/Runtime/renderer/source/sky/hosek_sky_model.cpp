#include "hosek_sky_model.h"

#include <cmath>
#include <numbers>

extern "C" {
#include <ArHosekSkyModel.h>
}

namespace ruzino {

HosekSkyState
hosek_cook(float turbidity, float groundAlbedo, float elevationRad)
{
    auto* reference = arhosek_rgb_skymodelstate_alloc_init(
        std::fmin(10.0, std::fmax(1.0, double(turbidity))),
        std::fmin(1.0, std::fmax(0.0, double(groundAlbedo))),
        std::fmin(std::numbers::pi / 2.0, std::fmax(0.0, double(elevationRad))));

    HosekSkyState state{};
    for (int channel = 0; channel < 3; ++channel) {
        for (int i = 0; i < 9; ++i) {
            state.configs[channel][i] = float(reference->configs[channel][i]);
        }
        state.radiances[channel] = float(reference->radiances[channel]);
    }
    arhosekskymodelstate_free(reference);
    return state;
}

}  // namespace ruzino
