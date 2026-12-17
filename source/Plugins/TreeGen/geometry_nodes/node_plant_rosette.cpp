// Crown of folded, arching blades. Positive leaflet count switches to a
// narrow rachis supporting alternating pairs of tapered pinnae.
#include <algorithm>
#include <cmath>
#include <random>

#include "GCore/Components/MeshComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(plant_rosette)
{
    b.add_input<float>("Height").min(.01f).default_val(.55f);
    b.add_input<float>("Radius").min(.01f).default_val(.48f);
    b.add_input<float>("Width").min(.001f).default_val(.035f);
    b.add_input<int>("Fronds").min(1).max(128).default_val(9);
    b.add_input<int>("Leaflets").min(0).max(36).default_val(12);
    b.add_input<int>("Seed").default_val(42);
    b.add_output<Geometry>("Mesh");
}
NODE_EXECUTION_FUNCTION(plant_rosette)
{
    using V = glm::vec3;
    const V up(0, 1, 0);
    const float h = params.get_input<float>("Height"),
                r = params.get_input<float>("Radius"),
                w = params.get_input<float>("Width");
    const int count = params.get_input<int>("Fronds"),
              pairs = params.get_input<int>("Leaflets");
    if (!(h > 0 && r > 0 && w > 0 && std::isfinite(h + r + w) && count >= 1 &&
          count <= 128 && pairs >= 0 && pairs <= 36)) {
        params.set_error("Invalid plant dimensions or subdivision count");
        return false;
    }
    std::mt19937 rng(params.get_input<int>("Seed"));
    auto rand01 = [&]() { return float(rng() >> 8) / 16777216.f; };
    std::vector<V> verts;
    std::vector<int> tris;
    auto ribbon = [&](auto curve, V side, float width, int steps, float twist) {
        for (int i = 0; i <= steps; ++i) {
            float t = float(i) / steps;
            auto p = curve(t);
            auto across = glm::normalize(side + up * (twist * (t - .3f)));
            float half = width * .5f *
                         (.02f + std::sqrt(1.f - t * t) *
                                     (.65f + .35f * std::sin(3.14159f * t)));
            int k = int(verts.size());
            verts.insert(
                verts.end(),
                { p - across * half,
                  p - up * (.28f * half),
                  p + across * half });
            if (i)
                for (int j = k; j < k + 2; ++j)
                    tris.insert(
                        tris.end(), { j - 3, j, j - 2, j - 2, j, j + 1 });
        }
    };
    for (int i = 0; i < count; ++i) {
        float angle = i * 2.399963f + rand01() * .47f;
        V dir(std::cos(angle), 0, std::sin(angle)), side = glm::cross(up, dir);
        float age = (float(i) + rand01()) / count;
        float reach = r * (.16f + .94f * age) * (.8f + .38f * rand01());
        float lift = h * (1.75f - .47f * age) * (.77f + .44f * rand01());
        float bend = .43f + .48f * age;
        float sway = reach * (rand01() - .5f) * .53f;
        auto spine = [&](float t) {
            return dir * (reach * (.06f + .94f * t * t)) +
                   side * (sway * t * t * t) +
                   up * (lift * t * (1.f - bend * t) - .015f * h);
        };
        ribbon(
            spine,
            side,
            pairs ? .15f * w : w,
            std::max(8, pairs),
            rand01() - .5f);
        for (int j = 0; j < pairs; ++j)
            for (int sign : { -1, 1 }) {
                float u = (j + (sign > 0 ? .55f : .15f)) / pairs;
                float t = .2f + .79f * u;
                auto p = spine(t);
                float size = (.12f + .88f * std::pow(1.f - u, .62f)) *
                             (.72f + .28f * std::sin(3.14159f * u));
                V axis = glm::normalize(
                    side * float(sign) + dir * (.28f + .62f * u));
                float length = .36f * r * size * (.8f + .4f * rand01());
                ribbon(
                    [&](float s) {
                        return p +
                               length * (axis * s + up * s * (.46f - .64f * s) +
                                         dir * (.23f * s * s));
                    },
                    glm::cross(up, axis),
                    w * size,
                    4,
                    rand01() - .5f);
            }
    }
    auto result = Geometry::CreateMesh();
    auto mesh = result.get_component<MeshComponent>();
    mesh->set_vertices(verts);
    mesh->set_face_vertex_counts(std::vector<int>(tris.size() / 3, 3));
    mesh->set_face_vertex_indices(tris);
    params.set_output("Mesh", std::move(result));
    return true;
}
NODE_DECLARATION_UI(plant_rosette)
{
    return "Plant Rosette";
}
NODE_DEF_CLOSE_SCOPE
