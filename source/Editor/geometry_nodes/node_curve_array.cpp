#include <random>

#include "GCore/Components/MeshComponent.h"
#include "curve_frames.hpp"
#include "geom_node_base.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(curve_array)
{
    b.add_input<Geometry>("Curve");
    b.add_input<Geometry>("Mesh").optional(true);
    b.add_input<float>("Spacing").min(.001f).max(100.f).default_val(1.f);
    b.add_input<float>("Start").min(0.f).max(100.f).default_val(0.f);
    b.add_input<float>("Side").min(-20.f).max(20.f).default_val(0.f);
    b.add_input<float>("Lift").min(-20.f).max(20.f).default_val(0.f);
    b.add_input<float>("Height Jitter").min(0.f).max(1.f).default_val(0.f);
    b.add_input<float>("Roll Jitter").min(0.f).max(90.f).default_val(0.f);
    b.add_input<int>("Seed").default_val(42);
    b.add_output<Geometry>("Mesh");
    b.add_output<Geometry>("Offset Curve");
}

NODE_EXECUTION_FUNCTION(curve_array)
{
    auto guide = params.get_input<Geometry>("Curve");
    guide.apply_transform();
    std::vector<sweep::Path> paths;
    auto curve = guide.get_const_component<CurveComponent>();
    const float step = params.get_input<float>("Spacing");
    const float start = params.get_input<float>("Start");
    if (!curve || !sweep::paths(*curve, paths) || !(step >= .001f) ||
        !(start >= 0)) {
        params.set_error(
            "Expected a nonempty guide, positive spacing and nonnegative "
            "start");
        return false;
    }
    const float side = params.get_input<float>("Side"),
                lift = params.get_input<float>("Lift");
    const float dy = params.get_input<float>("Height Jitter");
    const float roll = glm::radians(params.get_input<float>("Roll Jitter"));
    std::mt19937 rng(params.get_input<int>("Seed"));
    std::uniform_real_distribution<float> random(-1, 1);

    Geometry prototype;
    std::shared_ptr<const MeshComponent> src;
    std::vector<int> src_faces, src_counts;
    if (params.has_input("Mesh")) {
        prototype = params.get_input<Geometry>("Mesh");
        prototype.apply_transform();
        src = prototype.get_const_component<MeshComponent>();
        if (!src || src->get_vertices().empty()) {
            params.set_error("Mesh input requires a non-empty prototype");
            return false;
        }
        src_faces = src->get_face_vertex_indices();
        src_counts = src->get_face_vertex_counts();
    }
    std::vector<glm::vec3> offsets, vertices, normals;
    std::vector<glm::vec2> uvs;
    std::vector<int> counts, faces, sizes;
    for (auto& path : paths) {
        counts.push_back(static_cast<int>(path.frames.size()));
        for (auto& f : path.frames)
            offsets.push_back(f.local({ side, lift, 0 }));
        if (!src)
            continue;
        // Sample the centreline before offsetting, keeping both sides aligned.
        for (size_t i = 0;; ++i) {
            double d = start + double(i) * step;
            if (d > path.length || (path.closed && d >= path.length))
                break;
            if (vertices.size() + src->get_vertices().size() > 8000000 ||
                faces.size() + src_faces.size() > 32000000) {
                params.set_error("Array too large. Increase Spacing");
                return false;
            }
            auto frame = path.sample(float(d));
            frame.p = frame.local({ side, lift + dy * random(rng), 0 });
            frame.right =
                glm::angleAxis(roll * random(rng), frame.tangent) * frame.right;
            int first = static_cast<int>(vertices.size());
            for (auto p : src->get_vertices())
                vertices.push_back(frame.local(p));
            for (auto n : src->get_normals())
                normals.push_back(
                    frame.right * n.x + frame.up() * n.y - frame.tangent * n.z);
            auto& tex = src->get_texcoords_array();
            uvs.insert(uvs.end(), tex.begin(), tex.end());
            sizes.insert(sizes.end(), src_counts.begin(), src_counts.end());
            for (int index : src_faces)
                faces.push_back(first + index);
        }
    }
    auto offset = Geometry::CreateCurve();
    auto c = offset.get_component<CurveComponent>();
    c->set_vertices(offsets);
    c->set_periodic(curve->get_periodic());
    c->set_curve_counts(counts);
    auto result = Geometry::CreateMesh();
    auto mesh = result.get_component<MeshComponent>();
    mesh->set_vertices(vertices);
    mesh->set_face_vertex_counts(sizes);
    mesh->set_face_vertex_indices(faces);
    mesh->set_normals(normals);
    mesh->set_texcoords_array(uvs);
    params.set_output("Mesh", std::move(result));
    params.set_output("Offset Curve", std::move(offset));
    return true;
}
NODE_DECLARATION_UI(curve_array)
{
    return "Array Along Curve";
}
NODE_DEF_CLOSE_SCOPE
