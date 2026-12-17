#include <unordered_map>

#include "GCore/Components/PointsComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"
#include "terrain_surface.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(terrain_influence)
{
    b.add_input<Geometry>("Height Field");
    b.add_input<Geometry>("Points");
    b.add_input<std::string>("Result Name").default_val("canopy");
    b.add_input<float>("Radius").min(.01f).default_val(3.f);
    b.add_input<float>("Strength").min(0.f).max(1.f).default_val(.85f);
    b.add_input<bool>("Use Width").default_val(true);
    b.add_output<Geometry>("Height Field");
}
NODE_EXECUTION_FUNCTION(terrain_influence)
{
    auto field = params.get_input<Geometry>("Height Field");
    auto points = params.get_input<Geometry>("Points");
    field.apply_transform();
    points.apply_transform();
    auto src = points.get_const_component<PointsComponent>();
    auto dst = field.get_component<MeshComponent>();
    auto name = params.get_input<std::string>("Result Name");
    float radius = params.get_input<float>("Radius");
    float strength = params.get_input<float>("Strength");
    bool scaled = params.get_input<bool>("Use Width");
    if (!src || !dst || name.empty() ||
        !(radius > 0 && std::isfinite(radius) && strength >= 0 &&
          strength <= 1)) {
        params.set_error(
            "Expected mesh, points, field name, positive radius and strength "
            "in [0,1]");
        return false;
    }
    auto& vertices = dst->get_vertices();
    const auto& p = src->get_vertices();
    auto w = src->get_width();
    auto coverage = dst->get_vertex_scalar_quantity(name);
    if (coverage.empty())
        coverage.resize(vertices.size());
    if (coverage.size() != vertices.size() ||
        (scaled && !w.empty() && w.size() != p.size())) {
        params.set_error("Inconsistent field or width count");
        return false;
    }
    if (!scaled || w.empty())
        w.assign(p.size(), 1.f);
    float cell = radius;
    for (auto& r : w) {
        r *= radius;
        if (!(r >= 0 && std::isfinite(r))) {
            params.set_error("Invalid point radius");
            return false;
        }
        cell = std::max(cell, r);
    }
    auto key = [](int x, int z) {
        return uint64_t(uint32_t(x)) << 32 | uint32_t(z);
    };
    auto bin = [&](glm::vec3 v) {
        auto q = glm::floor(terrain::xz(v) / cell);
        if (!(glm::abs(q.x) < 1e9f && glm::abs(q.y) < 1e9f))
            throw std::invalid_argument("Invalid point coordinate");
        return glm::ivec2(q);
    };
    try {
        std::unordered_map<uint64_t, std::vector<size_t>> bins;
        for (size_t i = 0; i < p.size(); ++i) {
            auto b = bin(p[i]);
            if (w[i] > 0)
                bins[key(b.x, b.y)].push_back(i);
        }
        // Compose transmittance so multiple upstream cohorts can contribute.
        for (size_t k = 0; k < vertices.size(); ++k) {
            auto b = bin(vertices[k]);
            for (int z = b.y - 1; z <= b.y + 1; ++z)
                for (int x = b.x - 1; x <= b.x + 1; ++x) {
                    auto it = bins.find(key(x, z));
                    if (it == bins.end())
                        continue;
                    for (auto i : it->second) {
                        float d =
                            glm::length(terrain::xz(vertices[k] - p[i])) / w[i];
                        if (d < 1)
                            coverage[k] += (1.f - coverage[k]) * strength *
                                           (1.f - glm::smoothstep(.2f, 1.f, d));
                    }
                }
        }
    }
    catch (const std::invalid_argument& e) {
        params.set_error(e.what());
        return false;
    }
    dst->add_vertex_scalar_quantity(name, coverage);
    params.set_output("Height Field", std::move(field));
    return true;
}
NODE_DECLARATION_UI(terrain_influence)
{
    return "Terrain Influence";
}
NODE_DEF_CLOSE_SCOPE
