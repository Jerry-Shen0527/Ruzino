// CloudVolumeImpl implementation.
//
// Extracted from the old Hd_RUZINO_WetbrushVolume cloud branch: reads the cloud
// shaping primvars and fills a cloud-flavoured VolumeDesc. The density itself
// is never stored — it is generated on the GPU by cloud_intersection.slang, so
// buildDensityResource is a no-op that always succeeds.
#include "cloud_volume_impl.h"

#include <algorithm>

#include <spdlog/spdlog.h>

#include "../../hydra2Ingest.h"

RUZINO_NAMESPACE_OPEN_SCOPE
using namespace pxr;

bool CloudVolumeImpl::parsePrimvars(
    HdSceneDelegate* sceneDelegate,
    const SdfPath& id,
    HdDirtyBits* /*dirtyBits*/)
{
    // Cloud params (all optional, with sensible defaults). Hydra 2.0 direct
    // read with legacy fallback (shared helper).
    auto readFloat = [&](const char* name, float def) -> float {
        VtValue v;
        if (!Ruzino_Hydra2::ReadPrimvar(sceneDelegate, id, TfToken(name), &v)) {
            v = sceneDelegate->Get(id, TfToken(name));
        }
        if (v.IsHolding<float>())
            return v.UncheckedGet<float>();
        if (v.IsHolding<double>())
            return float(v.UncheckedGet<double>());
        return def;
    };
    auto readVec3f = [&](const char* name, GfVec3f def) -> GfVec3f {
        VtValue v;
        if (!Ruzino_Hydra2::ReadPrimvar(sceneDelegate, id, TfToken(name), &v)) {
            v = sceneDelegate->Get(id, TfToken(name));
        }
        if (v.IsHolding<GfVec3f>())
            return v.UncheckedGet<GfVec3f>();
        return def;
    };
    GfVec3f bm = readVec3f("boundsMin", GfVec3f(-50.0f, 0.0f, -50.0f));
    GfVec3f bM = readVec3f("boundsMax", GfVec3f(50.0f, 20.0f, 50.0f));
    cloud_bounds_min = bm;
    cloud_bounds_max = bM;
    cloud_coverage = readFloat("coverage", 0.35f);
    // densityScale is the PHYSICAL extinction coefficient sigma_t in 1/m
    // (typical cumulus ~0.05/m, i.e. mean free path ~20 m).
    cloud_densityScale = std::max(0.0f, readFloat("densityScale", 0.06f));
    cloud_phaseG = std::clamp(readFloat("phaseG", 0.7f), -0.99f, 0.99f);
    cloud_layerTop = readFloat("layerTop", 1.0f);
    cloud_layerBottom = readFloat("layerBottom", 0.0f);
    cloud_noiseFreq = readVec3f("noiseFreq", GfVec3f(4.0f));
    cloud_worleyFreq = readVec3f("worleyFreq", GfVec3f(4.0f));
    cloud_detailErosion = readFloat("detailErosion", 0.7f);

    // Absolute time keeps scrubbing, reopening and offline samples deterministic.
    weather_time = readFloat("weatherTime", 0.0f);
    evolution_rate = readFloat("evolutionRate", 0.0f);
    wind = readVec3f("windVelocity", GfVec3f(0.0f));
    precipitation_ = GfVec4f(
        std::clamp(readFloat("rainIntensity", 0.f), 0.f, 1.f),
        std::max(readFloat("fogDensity", 0.f), 0.f),
        std::max(readFloat("fogHeight", 12.f), 0.01f),
        readFloat("fogBase", 0.f));
    fog_optics_ = GfVec4f(
        std::clamp(readFloat("fogAlbedo", 0.94f), 0.f, 1.f),
        std::clamp(readFloat("fogPhaseG", 0.45f), -0.99f, 0.99f),
        std::clamp(readFloat("fogVariation", 1.f), 0.f, 1.f),
        0.f);
    spdlog::debug(
        "CloudVolumeImpl {} [CLOUD]: bounds [({:.1f},{:.1f},{:.1f}).."
        "({:.1f},{:.1f},{:.1f})] coverage={:.2f} density={:.2f} g={:.2f}",
        id.GetText(),
        bm[0],
        bm[1],
        bm[2],
        bM[0],
        bM[1],
        bM[2],
        cloud_coverage,
        cloud_densityScale,
        cloud_phaseG);

    // Default bounds and parameter-only edits also require a GPU descriptor.
    return true;
}

void CloudVolumeImpl::fillVolumeDesc(VolumeDesc& vd) const
{
    // bindlessIndex/gridRes/cellSize/gridMin are unused; the cloud fields drive
    // the procedural density.
    vd.bindlessIndex = 0;
    vd.gridResX = 0;
    vd.gridResY = 0;
    vd.gridResZ = 0;
    vd.cellSize = float3(0.0f, 0.0f, 0.0f);
    vd.gridMin =
        float3(cloud_bounds_min[0], cloud_bounds_min[1], cloud_bounds_min[2]);
    vd.volumeKind = uint32_t(kind());
    vd.coverage = cloud_coverage;
    vd.densityScale = cloud_densityScale;
    vd.phaseG = cloud_phaseG;
    vd.layerTop = cloud_layerTop;
    vd.layerBottom = cloud_layerBottom;
    vd.noiseFreq =
        float3(cloud_noiseFreq[0], cloud_noiseFreq[1], cloud_noiseFreq[2]);
    vd.worleyFreq =
        float3(cloud_worleyFreq[0], cloud_worleyFreq[1], cloud_worleyFreq[2]);
    vd.detailErosion = cloud_detailErosion;
    vd.weatherTime = weather_time;
    vd.evolutionRate = evolution_rate;
    vd.windXZ = float2(wind[0], wind[2]);
}

RUZINO_NAMESPACE_CLOSE_SCOPE
