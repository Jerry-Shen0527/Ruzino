#include "GCore/Components/MeshComponent.h"
#include "geom_node_base.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(mesh_shading)
{
    b.add_input<Geometry>("Mesh");
    b.add_input<std::string>("Mode").default_val("auto");
    b.add_input<float>("Angle").min(0).max(180).default_val(45.f);
    b.add_output<Geometry>("Mesh");
}

NODE_EXECUTION_FUNCTION(mesh_shading)
{
    Geometry g = params.get_input<Geometry>("Mesh");
    auto mesh = g.get_component<MeshComponent>();
    auto mode = params.get_input<std::string>("Mode");
    if (!mesh || (mode != "preserve" && mode != "flat" && mode != "smooth" &&
                  mode != "auto")) {
        params.set_error(
            "Expected Mesh and mode preserve, flat, smooth or auto");
        return false;
    }
    if (mode == "preserve") {
        params.set_output("Mesh", std::move(g));
        return true;
    }
    const auto& p = mesh->get_vertices();
    const auto& ix = mesh->get_face_vertex_indices();
    std::vector<std::vector<int>> adjacent(p.size());
    std::vector<glm::vec3> areas;
    std::vector<int> faces;
    size_t at = 0;
    auto unit = [](glm::vec3 v) {
        float d = glm::dot(v, v);
        return d > 1e-20f && std::isfinite(d) ? v / std::sqrt(d)
                                              : glm::vec3(0, 1, 0);
    };
    for (int count : mesh->get_face_vertex_counts()) {
        if (count < 3 || at + count > ix.size())
            return false;
        glm::vec3 area(0.f);
        for (int k = 0; k < count; ++k) {
            int v = ix[at + k], w = ix[at + (k + 1) % count];
            if (v < 0 || w < 0 || v >= p.size() || w >= p.size())
                return false;
            area += glm::cross(p[v] - p[ix[at]], p[w] - p[ix[at]]);
            adjacent[v].push_back(int(areas.size()));
            faces.push_back(int(areas.size()));
        }
        areas.push_back(area);
        at += count;
    }
    if (at != ix.size())
        return false;
    const float limit = std::cos(
        glm::radians(std::clamp(params.get_input<float>("Angle"), 0.f, 180.f)));
    std::vector<glm::vec3> result;
    for (size_t k = 0; k < ix.size(); ++k) {
        const auto n = unit(areas[faces[k]]);
        glm::vec3 sum(0);
        if (mode != "flat") {
            for (int face : adjacent[ix[k]])
                if (mode == "smooth" || glm::dot(n, unit(areas[face])) >= limit)
                    sum += areas[face];
        }
        result.push_back(glm::dot(sum, sum) > 1e-20f ? unit(sum) : n);
    }
    if (result.size() == p.size()) {
        // MeshComponent resolves equal counts as vertex interpolation.
        std::vector<glm::vec3> vertex(p.size(), glm::vec3(0, 1, 0));
        for (size_t k = 0; k < ix.size(); ++k)
            vertex[ix[k]] = result[k];
        result.swap(vertex);
    }
    mesh->set_normals(result);
    params.set_output("Mesh", std::move(g));
    return true;
}
NODE_DECLARATION_UI(mesh_shading)
{
    return "Mesh Shading";
}
NODE_DEF_CLOSE_SCOPE
