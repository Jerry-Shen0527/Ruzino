// Cut/fill a terrain along linear guides. The same field can exclude trees,
// define a bank planting band or mask a later height operation.
#include "GCore/Components/CurveComponent.h"
#include "geom_node_base.h"
#include "terrain_carry.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(terrain_grade)
{
    b.add_input<Geometry>("Height Field");
    b.add_input<Geometry>("Curve");
    b.add_input<float>("Half Width").min(0).max(100).default_val(2.f);
    b.add_input<float>("Falloff").min(0).max(100).default_val(4.f);
    b.add_input<float>("Offset").min(-100).max(100).default_val(0.f);
    b.add_input<float>("Strength").min(0).max(1).default_val(1.f);
    b.add_output<Geometry>("Height Field");
}
NODE_EXECUTION_FUNCTION(terrain_grade)
{
    Geometry terrain = params.get_input<Geometry>("Height Field");
    Geometry guide = params.get_input<Geometry>("Curve");
    guide.apply_transform();
    auto curve = guide.get_const_component<CurveComponent>();
    TerrainGen::Heightfield hf;
    std::string error;
    if (!curve || !terrain_carry::heightfield_from_mesh(terrain, hf, error)) {
        params.set_error(curve ? error.c_str() : "A guide curve is required");
        return false;
    }
    const float radius = std::max(0.f, params.get_input<float>("Half Width"));
    const float falloff = std::max(0.f, params.get_input<float>("Falloff"));
    const float offset = params.get_input<float>("Offset");
    const float strength =
        std::clamp(params.get_input<float>("Strength"), 0.f, 1.f);
    const float reach = radius + falloff;
    const float cell = hf.cell_size(), half = hf.world_size * .5f;
    auto positions = curve->get_vertices();
    auto counts = curve->get_curve_counts();
    if (counts.empty())
        counts.push_back(static_cast<int>(positions.size()));
    std::vector<float> distance(hf.height.size(), reach + cell),
        target(hf.height.size());
    size_t start = 0;
    bool valid = false;
    for (int count : counts) {
        if (count < 2 || start + count > positions.size()) {
            params.set_error("Invalid curve vertex counts");
            return false;
        }
        for (int i = 0; i < count - int(!curve->get_periodic()); ++i) {
            auto a = positions[start + i],
                 b = positions[start + (i + 1) % count];
            glm::vec2 segment(b.x - a.x, b.z - a.z);
            float len2 = glm::dot(segment, segment);
            if (len2 < 1e-12f)
                continue;
            valid = true;
            // Only visit grid cells inside each expanded segment box.
            auto index = [&](float w) {
                return int(
                    std::clamp((w + half) / cell, 0.f, float(hf.res - 1)));
            };
            int x0 = index(std::min(a.x, b.x) - reach),
                x1 = index(std::max(a.x, b.x) + reach);
            int z0 = index(std::min(a.z, b.z) - reach),
                z1 = index(std::max(a.z, b.z) + reach);
            for (int z = z0; z <= z1; ++z)
                for (int x = x0; x <= x1; ++x) {
                    glm::vec2 p(x * cell - half - a.x, z * cell - half - a.z);
                    float t = std::clamp(glm::dot(p, segment) / len2, 0.f, 1.f);
                    float d = glm::length(p - segment * t);
                    size_t k = size_t(z) * hf.res + x;
                    if (d <= reach && d < distance[k]) {
                        distance[k] = d;
                        target[k] = glm::mix(a.y, b.y, t) + offset;
                    }
                }
        }
        start += count;
    }
    if (!valid || start != positions.size()) {
        params.set_error(
            "Expected at least one non-vertical segment and valid counts");
        return false;
    }
    std::vector<float> mask(distance.size());
    for (size_t k = 0; k < distance.size(); ++k) {
        float d = distance[k];
        mask[k] =
            d <= radius
                ? 1.f
                : (d >= reach ? 0.f : 1.f - glm::smoothstep(radius, reach, d));
        hf.height[k] = glm::mix(hf.height[k], target[k], strength * mask[k]);
        distance[k] = std::min(d, reach);
    }
    auto result = terrain_carry::mesh_from_heightfield(hf);
    auto data = result.get_component<MeshComponent>();
    auto src = terrain.get_const_component<MeshComponent>();
    for (const auto& key : src->get_vertex_scalar_quantity_names())
        data->add_vertex_scalar_quantity(
            key, src->get_vertex_scalar_quantity(key));
    data->add_vertex_scalar_quantity("path_distance", distance);
    data->add_vertex_scalar_quantity("path_mask", mask);
    params.set_output("Height Field", std::move(result));
    return true;
}
NODE_DECLARATION_UI(terrain_grade)
{
    return "Grade Along Curve";
}
NODE_DEF_CLOSE_SCOPE
