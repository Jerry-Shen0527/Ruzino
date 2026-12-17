#include <numeric>
#include <optional>

#include "TerrainGen/NoiseCore.h"
#include "geom_node_base.h"
#include "terrain_carry.hpp"
#include "terrain_surface.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(terrain_habitat)
{
    b.add_input<Geometry>("Height Field");
    b.add_input<Geometry>("Water").optional(true);
    b.add_input<float>("Water Level").default_val(0.f);
    b.add_input<float>("Bank Height").min(.01f).default_val(.8f);
    b.add_input<float>("Rainfall").min(0.f).max(1.f).default_val(.55f);
    b.add_input<float>("Patch Size").min(.1f).default_val(5.f);
    b.add_input<int>("Seed").default_val(0);
    b.add_output<Geometry>("Height Field");
}
NODE_EXECUTION_FUNCTION(terrain_habitat)
{
    auto field = params.get_input<Geometry>("Height Field");
    field.apply_transform();
    TerrainGen::Heightfield hf;
    std::string error;
    if (!terrain_carry::heightfield_from_mesh(field, hf, error)) {
        params.set_error(error.c_str());
        return false;
    }
    auto m = field.get_component<MeshComponent>();
    const auto& v = m->get_vertices();
    Geometry river;
    std::optional<terrain::Surface> surface;
    if (params.has_input("Water")) {
        river = params.get_input<Geometry>("Water");
        river.apply_transform();
        auto mesh = river.get_const_component<MeshComponent>();
        if (!mesh) {
            params.set_error("Water requires a surface mesh");
            return false;
        }
        try {
            surface.emplace(*mesh);
        }
        catch (const std::invalid_argument& e) {
            params.set_error(e.what());
            return false;
        }
    }
    const float datum = params.get_input<float>("Water Level");
    const float band = std::max(.01f, params.get_input<float>("Bank Height"));
    const float rain =
        std::clamp(params.get_input<float>("Rainfall"), 0.f, 1.f);
    const float size = std::max(.1f, params.get_input<float>("Patch Size"));
    const unsigned seed = params.get_input<int>("Seed");
    const int n = hf.res;
    const float cell = hf.cell_size();
    for (int i = 0; i < int(v.size()); ++i) {
        auto offset = terrain::xz(v[i]) - terrain::xz(v.front()) -
                      glm::vec2(i % n, i / n) * cell;
        if (!(glm::length(offset) < .001f * cell + 1e-5f) ||
            !std::isfinite(v[i].y)) {
            params.set_error(
                "Habitat needs a regular XZ grid before adaptive meshing");
            return false;
        }
    }
    // One downhill edge per cell. Strict descent makes a DAG, so each
    // contribution is counted once. Flat sinks retain their catchment.
    std::vector<int> order(v.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return v[a].y > v[b].y || (v[a].y == v[b].y && a < b);
    });
    std::vector<float> area(v.size(), cell * cell);
    for (int i : order) {
        int dest = i;
        float best = 0.f;
        for (int z = -1; z <= 1; ++z)
            for (int x = -1; x <= 1; ++x) {
                if (i % n + x < 0 || i % n + x >= n || i / n + z < 0 ||
                    i / n + z >= n)
                    continue;
                int j = i + n * z + x;
                float fall = (v[i].y - v[j].y) * ((x && z) ? .70710678f : 1.f);
                if (fall > best) {
                    best = fall;
                    dest = j;
                }
            }
        if (dest != i)
            area[dest] += area[i];
    }
    std::vector<float> moisture(v.size()), slope(v.size()), clearance(v.size()),
        patch(v.size()), shore(v.size()), water_coverage(v.size());
    for (int i = 0; i < int(v.size()); ++i) {
        auto p = v[i];
        terrain::Sample hit;
        const bool inside = !surface || surface->sample(terrain::xz(p), hit);
        // Interpolated clearance alone cannot distinguish a dry vertex
        // outside the water mesh from a real point above the waterline.
        // A fractional footprint marks triangles crossing this discontinuity.
        water_coverage[i] = inside ? 1.f : 0.f;
        // With an explicit water mesh, do not flood unrelated low basins.
        float h = inside ? p.y - (surface ? hit.y : datum) : band;
        clearance[i] = h;
        shore[i] = inside ? 1.f - glm::smoothstep(0.f, band, std::abs(h)) : 0.f;
        slope[i] = std::acos(std::clamp(hf.normal(i % n, i / n).y, 0.f, 1.f)) *
                   57.29578f;
        float noise = TerrainGen::NoiseCore::fbm(
            p.x / size, p.z / size, seed, 4, 1.f, .55f, 2.1f);
        patch[i] = glm::smoothstep(-.38f, .38f, noise);
        float flow = area[i] / (area[i] + 3.f);
        float infiltration =
            rain * (.48f + .52f * flow + .15f * patch[i]) *
            (1.f - .64f * glm::smoothstep(12.f, 62.f, slope[i]));
        float pooled =
            hf.has_water ? glm::smoothstep(0.f, .05f, hf.water[i]) : 0.f;
        float bank = inside ? 1.f - glm::smoothstep(0.f, band, h) : 0.f;
        moisture[i] = 1.f - (1.f - bank) * (1.f - pooled) *
                                (1.f - std::min(1.f, infiltration));
    }
    m->add_vertex_scalar_quantity("catchment", area);
    m->add_vertex_scalar_quantity("moisture", moisture);
    m->add_vertex_scalar_quantity("slope", slope);
    m->add_vertex_scalar_quantity("clearance", clearance);
    m->add_vertex_scalar_quantity("water_coverage", water_coverage);
    m->add_vertex_scalar_quantity("shore", shore);
    m->add_vertex_scalar_quantity("patch", patch);
    params.set_output("Height Field", std::move(field));
    return true;
}
NODE_DECLARATION_UI(terrain_habitat)
{
    return "Terrain Habitat";
}
NODE_DEF_CLOSE_SCOPE
