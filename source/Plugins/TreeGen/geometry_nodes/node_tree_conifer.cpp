// A whorled evergreen prototype for stands and close-ups. Separate streams
// keep the trunk and primary limbs fixed when foliage tessellation changes.
#include <algorithm>
#include <cmath>
#include <random>

#include "GCore/Components/MeshComponent.h"
#include "geom_node_base.h"

namespace {
using glm::vec3;
constexpr float tau = 6.28318530718f;
struct Triangles {
    std::vector<vec3> vertices;
    std::vector<int> indices;
    std::vector<vec3> centers;
    std::vector<float> radii;
    void quad(int a, int b, int c, int d)
    {
        indices.insert(indices.end(), { a, b, c, a, c, d });
    }
    void limb(vec3 a, vec3 b, float ra, float rb, int sides)
    {
        auto t = glm::normalize(b - a);
        auto u = glm::normalize(
            glm::cross(t, std::abs(t.y) > .9f ? vec3(0, 0, 1) : vec3(0, 1, 0)));
        auto v = glm::cross(t, u);
        int base = int(vertices.size());
        // One pair per segment. The remaining ring samples are only
        // needed by the triangle fallback and carry a zero radius.
        centers.resize(base + 2 * sides, vec3(0));
        radii.resize(base + 2 * sides);
        centers[base] = a;
        centers[base + 1] = b;
        radii[base] = ra;
        radii[base + 1] = rb;
        for (int k = 0; k < sides; ++k) {
            float angle = tau * k / sides;
            vec3 radial = u * std::cos(angle) + v * std::sin(angle);
            vertices.push_back(a + ra * radial);
            vertices.push_back(b + rb * radial);
            int p = base + 2 * k, q = base + 2 * ((k + 1) % sides);
            quad(p, q, q + 1, p + 1);
        }
    }
    Ruzino::Geometry mesh() const
    {
        auto g = Ruzino::Geometry::CreateMesh();
        auto m = g.get_component<Ruzino::MeshComponent>();
        m->set_vertices(vertices);
        m->set_face_vertex_counts(std::vector<int>(indices.size() / 3, 3));
        m->set_face_vertex_indices(indices);
        if (!radii.empty()) {
            m->add_vertex_vector_quantity("rzLssCenter", centers);
            m->add_vertex_scalar_quantity("rzLssRadius", radii);
        }
        return g;
    }
};
}  // namespace
NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(tree_conifer)
{
    b.add_input<int>("Seed").min(0).max(100000).default_val(71);
    b.add_input<float>("Height").min(.1f).max(100).default_val(16.f);
    b.add_input<float>("Crown Radius").min(.1f).max(12).default_val(2.4f);
    b.add_input<float>("Crown Base").min(.02f).max(.92f).default_val(.16f);
    b.add_input<float>("Droop").min(0).max(1).default_val(.42f);
    b.add_input<int>("Whorls").min(3).max(48).default_val(16);
    b.add_input<int>("Detail").min(1).max(4).default_val(2);
    b.add_input<float>("Fullness").min(.25f).max(2.f).default_val(1.f);
    b.add_input<bool>("Needle Cards").default_val(true);
    b.add_input<bool>("Solid Needles").default_val(false);
    b.add_output<Geometry>("Branch Mesh");
    b.add_output<Geometry>("Leaf Mesh");
}
NODE_EXECUTION_FUNCTION(tree_conifer)
{
    int seed = params.get_input<int>("Seed");
    int tiers = std::clamp(params.get_input<int>("Whorls"), 3, 48);
    int detail = std::clamp(params.get_input<int>("Detail"), 1, 4);
    float height = std::clamp(params.get_input<float>("Height"), .1f, 100.f);
    float radius =
        std::clamp(params.get_input<float>("Crown Radius"), .1f, 12.f);
    float base = std::clamp(params.get_input<float>("Crown Base"), .02f, .92f);
    float droop = std::clamp(params.get_input<float>("Droop"), 0.f, 1.f);
    std::mt19937 skeleton(seed), foliage(unsigned(seed) ^ 0xb5297a4du);
    auto unit = [&]() { return skeleton() / 4294967296.f; };
    auto leaf = [&]() { return foliage() / 4294967296.f; };
    const bool cutout = params.get_input<bool>("Needle Cards");
    const bool solid = params.get_input<bool>("Solid Needles");
    std::mt19937 tips(unsigned(seed) ^ 0xcd31a283u);
    auto jitter = [&]() { return tips() / 4294967296.f; };
    float fullness = std::clamp(params.get_input<float>("Fullness"), .25f, 2.f);
    Triangles bark, green;
    // Two folded wings share a rachis. Every triangle has a fixed vertex
    // convention (root, tip, outside) for the micromap and alpha fallback.
    auto spray = [&](vec3 a, vec3 b, vec3 lateral, float width) {
        vec3 axis = b - a;
        vec3 normal = glm::cross(axis, lateral);
        if (glm::dot(normal, normal) < 1e-14f)
            return;
        normal = glm::normalize(normal);
        vec3 across = glm::normalize(glm::cross(normal, axis));
        float size = glm::length(axis);
        float twig = std::min(.0017f, .011f * size);
        if (solid) {
            green.limb(a, b, twig, twig * .34f, 4);
            int n = 8 + detail * 5;
            for (int i = 0; i < n * 2; ++i) {
                float t = .025f + .945f * (i + jitter()) / (n * 2);
                float s = (i & 1) ? 1.f : -1.f;
                float turn = (jitter() - .44f) * 1.52f;
                vec3 dir =
                    across * (s * std::cos(turn)) + normal * std::sin(turn);
                float w = width * (.58f + .54f * jitter()) * std::sqrt(1.f - t);
                vec3 p = a + t * axis;
                vec3 q = p + w * dir + axis * (.06f + .16f * jitter());
                float r =
                    std::min(.00078f, .015f * width) * (.74f + .42f * jitter());
                green.limb(p, q, r, .12f * r, 3);
            }
            return;
        }
        for (float sign : { -1.f, 1.f }) {
            int k = int(green.vertices.size());
            green.vertices.insert(
                green.vertices.end(),
                { a,
                  b,
                  a + axis * .26f +
                      width *
                          (sign * across + normal * (.12f + .31f * leaf())) });
            green.indices.insert(green.indices.end(), { k, k + 1, k + 2 });
        }
    };
    const vec3 up(0, 1, 0);
    float lean = (unit() - .5f) * .065f;
    auto stem = [&](float f) {
        return height * vec3(lean * f * f, f, .005f * std::sin(f * 6));
    };
    float thick = height * .0105f;
    auto width = [&](float t) {
        return thick * std::pow(std::max(.003f, 1.f - t), .81f);
    };
    auto root = stem(-.025f);
    for (int k = 0; k < 12; ++k) {
        float f = (k + 1) / 12.f;
        bark.limb(
            root,
            stem(f),
            k == 0 ? thick * 1.6f : width(k / 12.f) * 1.02f,
            width(f),
            11);
        root = stem(f);
    }
    for (int level = 0; level < tiers; ++level) {
        int arms = 4 + int(3 * unit());
        float phase = level * 2.4f + unit();
        for (int arm = 0; arm < arms; ++arm) {
            float t = (level + .75f * unit()) / tiers;
            float f = base + (1 - base) * t;
            float angle = phase + tau * (arm + .35f * unit()) / arms;
            vec3 out(std::cos(angle), 0, std::sin(angle)),
                side = glm::cross(out, up);
            float len =
                radius * std::pow(1 - .97f * t, .76f) * (.58f + .54f * unit());
            float slope = .42f * t - droop * (1 - t) + .22f * (unit() - .5f);
            float bend = (unit() - .5f) * .26f;
            auto branch = [&](float u) {
                return stem(f) +
                       len * u *
                           (out + up * (slope + .23f * u) + side * (bend * u));
            };
            float r = width(f) * .165f;
            bark.limb(branch(0), branch(.54f), r, .55f * r, 5);
            bark.limb(branch(.54f), branch(1), .57f * r, .065f * r, 4);
            int sprays = cutout ? int((7 + 4 * detail) * fullness + .5f)
                                : 5 + detail * 3,
                teeth = 2 + detail * 2;
            for (int k = 0; k < sprays; ++k) {
                float u = .08f + .88f * (k + leaf()) / sprays;
                float spread = (.32f - .21f * u) * len * (.55f + .65f * leaf());
                float sign = k % 2 == 0 ? 1.f : -1.f;
                vec3 start = branch(u);
                vec3 delta =
                    spread * (side * sign + out * (.34f + leaf() * .64f));
                float sag = spread * (leaf() * .8f + droop);
                auto tip = [&](float a) {
                    return start + delta * a -
                           up * (sag * a * (1.33f - .33f * a));
                };
                if (cutout || solid) {
                    // Pendant secondary shoots. One pair near the trunk
                    // becomes several overlapping, twisted tips at high LOD.
                    vec3 across = out + up * (leaf() - .5f);
                    spray(
                        start, tip(1), across, spread * (.46f + .22f * leaf()));
                    for (int q = 0; q < detail; ++q) {
                        float t = .14f + .68f * (q + leaf()) / detail;
                        float direction = (q + k) % 2 ? 1.f : -1.f;
                        float span =
                            spread * (.74f - .33f * t) * (.67f + .52f * leaf());
                        vec3 end =
                            tip(t) +
                            span * (out * direction + side * sign * .46f -
                                    up * (.26f + leaf() * .84f));
                        spray(
                            tip(t),
                            end,
                            side + up * (leaf() - .5f),
                            span * .57f);
                    }
                    continue;
                }
                for (int j = 0; j < teeth; ++j) {
                    float a = float(j) / teeth, b = float(j + 1) / teeth;
                    int p = int(green.vertices.size());
                    green.vertices.push_back(tip(a));
                    green.vertices.push_back(tip(b));
                    for (float sideSign : { -1.f, 1.f }) {
                        float w = spread * (.49f - .34f * a) * (.45f + leaf());
                        green.vertices.push_back(
                            tip(b) +
                            (out * sideSign - up * (.25f + leaf())) * w);
                    }
                    green.indices.insert(
                        green.indices.end(),
                        { p, p + 1, p + 2, p, p + 3, p + 1 });
                }
            }
        }
    }
    params.set_output("Branch Mesh", bark.mesh());
    auto leaves = green.mesh();
    if (solid) {
        // Match the longitudinal coordinates used by sweptVertex.
        std::vector<glm::vec2> uv(green.vertices.size());
        for (size_t i = 0; i < uv.size(); ++i)
            uv[i] = { float(i % 2), .5f };
        leaves.get_component<MeshComponent>()->set_texcoords_array(uv);
    }
    if (cutout && !solid) {
        auto mesh = leaves.get_component<MeshComponent>();
        mesh->add_vertex_scalar_quantity(
            "rzNeedles", std::vector<float>(green.vertices.size(), 1.f));
        std::vector<glm::vec2> uv;
        for (size_t i = 0; i < green.vertices.size(); i += 3)
            uv.insert(uv.end(), { { 0, 0 }, { 1, 0 }, { 0, 1 } });
        mesh->set_texcoords_array(uv);
    }
    params.set_output("Leaf Mesh", std::move(leaves));
    return true;
}
NODE_DECLARATION_UI(tree_conifer)
{
    return "Conifer";
}
NODE_DEF_CLOSE_SCOPE
