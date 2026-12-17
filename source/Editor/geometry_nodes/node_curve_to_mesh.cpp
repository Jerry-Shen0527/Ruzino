#include "GCore/Components/CurveComponent.h"
#include "GCore/Components/MeshComponent.h"
#include "curve_frames.hpp"
#include "geom_node_base.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(curve_to_mesh)
{
    b.add_input<Geometry>("Curve");
    b.add_input<Geometry>("Profile Curve");

    b.add_output<Geometry>("Mesh");
}
NODE_EXECUTION_FUNCTION(curve_to_mesh)
{
    auto guide = params.get_input<Geometry>("Curve");
    auto shape = params.get_input<Geometry>("Profile Curve");
    guide.apply_transform();
    shape.apply_transform();
    auto curve = guide.get_const_component<CurveComponent>();
    auto profile = shape.get_const_component<CurveComponent>();
    std::vector<sweep::Path> paths;
    if (!curve || !profile || !sweep::paths(*curve, paths)) {
        params.set_error(
            "Provide a guide with distinct vertices and a profile curve");
        return false;
    }
    auto ring = profile->get_vertices();
    const bool closed = profile->get_periodic();
    auto counts = profile->get_curve_counts();
    if (!counts.empty() && (counts.size() != 1 || counts[0] != ring.size())) {
        params.set_error("Expected a single profile curve");
        return false;
    }
    if (closed && !ring.empty() &&
        glm::distance(ring.front(), ring.back()) < 1e-6f)
        ring.pop_back();
    if (ring.size() < (closed ? 3 : 2)) {
        params.set_error("Profile requires at least 2 points (3 if closed)");
        return false;
    }
    size_t total = 0;
    for (auto& path : paths)
        total += path.frames.size();
    if (total > 8000000 / ring.size()) {
        params.set_error("Sweep exceeds eight million vertices");
        return false;
    }
    const int m = static_cast<int>(ring.size());
    std::vector<glm::vec3> vertices, normals;
    std::vector<glm::vec2> uv;
    std::vector<int> faces;
    for (auto& path : paths) {
        int offset = static_cast<int>(vertices.size());
        int n = static_cast<int>(path.frames.size());
        for (auto& f : path.frames) {
            for (int j = 0; j < m; ++j) {
                vertices.push_back(
                    f.p + f.right * ring[j].x + f.up() * ring[j].y +
                    f.tangent * ring[j].z);
                uv.emplace_back(
                    float(j) / (m - int(!closed)), f.distance / path.length);
            }
        }
        for (int i = 0; i < n - int(!path.closed); ++i) {
            int a = offset + i * m, b = offset + ((i + 1) % n) * m;
            for (int j = 0; j < m - int(!closed); ++j) {
                int k = (j + 1) % m;
                faces.insert(faces.end(), { a + j, b + j, b + k, a + k });
            }
        }
    }
    // Derive the normals from actual faces, including non-circular profiles.
    normals.resize(vertices.size(), glm::vec3(0));
    for (size_t i = 0; i < faces.size(); i += 4) {
        auto n = glm::cross(
            vertices[faces[i + 2]] - vertices[faces[i]],
            vertices[faces[i + 3]] - vertices[faces[i + 1]]);
        for (int k = 0; k < 4; ++k)
            normals[faces[i + k]] += n;
    }
    for (auto& n : normals)
        n = glm::length(n) > 1e-10f ? glm::normalize(n) : glm::vec3(0, 1, 0);
    auto result = Geometry::CreateMesh();
    auto mesh = result.get_component<MeshComponent>();
    mesh->set_vertices(vertices);
    mesh->set_face_vertex_counts(std::vector<int>(faces.size() / 4, 4));
    mesh->set_face_vertex_indices(faces);
    mesh->set_normals(normals);
    mesh->set_texcoords_array(uv);
    params.set_output("Mesh", std::move(result));
    return true;
}
NODE_DECLARATION_UI(curve_to_mesh);
NODE_DEF_CLOSE_SCOPE
