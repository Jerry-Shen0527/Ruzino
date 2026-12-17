// Local stochastic thinning on a fixed world grid. Independent channels for
// position, acceptance, priority and size keep edits local and reproducible.
#define exprtk_disable_string_capabilities
#define exprtk_disable_rtl_io
#define exprtk_disable_rtl_io_file
#define exprtk_disable_rtl_vecops
#define exprtk_disable_return_statement
#define exprtk_disable_break_continue
#define exprtk_disable_enhanced_features
#include <exprtk/exprtk.hpp>

#include "GCore/Components/PointsComponent.h"
#include "GCore/GOP.h"
#include "TerrainGen/NoiseCore.h"
#include "geom_node_base.h"
#include "terrain_surface.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(terrain_population)
{
    b.add_input<Geometry>("Height Field");
    b.add_input<std::string>("Rule").default_val("1");
    b.add_input<float>("Min Distance").min(.01f).default_val(1.f);
    b.add_input<float>("Density").min(0.f).default_val(.6f);
    b.add_input<float>("Scale Min").min(.01f).default_val(.7f);
    b.add_input<float>("Scale Max").min(.01f).default_val(1.3f);
    b.add_input<bool>("Align to Normal").default_val(false);
    b.add_input<int>("Seed").default_val(42);
    b.add_output<Geometry>("Points");
}

NODE_EXECUTION_FUNCTION(terrain_population)
{
    auto fail = [&](const std::string& s) {
        params.set_error(("terrain_population: " + s).c_str());
        return false;
    };
    auto field = params.get_input<Geometry>("Height Field");
    field.apply_transform();
    auto mesh = field.get_const_component<MeshComponent>();
    if (!mesh)
        return fail("expected a surface mesh");
    float d = params.get_input<float>("Min Distance");
    float density = params.get_input<float>("Density");
    float small = params.get_input<float>("Scale Min"),
          large = params.get_input<float>("Scale Max");
    if (!(d >= .01f && density >= 0 && small > 0 && large >= small &&
          std::isfinite(d + density + large)))
        return fail("invalid spacing, density or scale range");
    bool align = params.get_input<bool>("Align to Normal");
    uint32_t seed = params.get_input<int>("Seed");
    auto rule = params.get_input<std::string>("Rule");
    if (rule.size() > 1024)
        return fail("limit Rule to 1024 bytes");

    struct Field {
        const std::vector<float>* values;
        double value;
    };
    std::vector<Field> fields;
    auto names = mesh->get_vertex_scalar_quantity_names();
    fields.reserve(names.size());
    double x = 0, y = 0, z = 0;
    exprtk::symbol_table<double> symbols;
    symbols.add_constants();
    symbols.add_variable("x", x);
    symbols.add_variable("y", y);
    symbols.add_variable("z", z);
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
        const auto& q = mesh->get_vertex_scalar_quantity(name);
        if (q.size() != mesh->get_vertices().size() || name.empty())
            continue;
        fields.push_back({ &q, 0 });
        if (!symbols.add_variable(name, fields.back().value))
            fields.pop_back();
    }
    exprtk::expression<double> expr;
    expr.register_symbol_table(symbols);
    exprtk::parser<double> parser;
    auto& settings = parser.settings();
    settings.disable_all_control_structures()
        .disable_all_assignment_ops()
        .disable_local_vardef();
    settings.enable_control_structure(
        exprtk::parser<double>::settings_store::e_ctrl_ifelse);
    settings.set_max_stack_depth(64);
    if (!parser.compile(rule, expr))
        return fail(parser.error());

    try {
        terrain::Surface surface(*mesh);
        const auto a = glm::floor(surface.lo / d),
                   b = glm::floor(surface.hi / d);
        if (glm::any(
                glm::greaterThan(
                    glm::max(glm::abs(a), glm::abs(b)), glm::vec2(8000000.f))))
            return fail("spacing below world coordinate precision");
        const int nx = int(b.x) - int(a.x) + 1, nz = int(b.y) - int(a.y) + 1;
        if (int64_t(nx) * nz > 2000000)
            return fail("over two million candidates, increase Min Distance");
        struct Site {
            glm::vec3 p, normal;
            float scale = 0;
            uint32_t priority;
        };
        std::vector<Site> sites(size_t(nx) * nz);
        auto hash = TerrainGen::NoiseCore::hash_u32;
        for (int j = 0; j < nz; ++j)
            for (int i = 0; i < nx; ++i) {
                int ix = int(a.x) + i, iz = int(a.y) + j;
                uint32_t key =
                    hash(hash(hash(uint32_t(ix)) ^ uint32_t(iz)) ^ seed);
                auto random = [&](unsigned k) {
                    return float(hash(key + k) >> 8) * (1.f / 16777216.f);
                };
                glm::vec2 p =
                    (glm::vec2(ix, iz) + glm::vec2(random(1), random(2))) * d;
                terrain::Sample hit;
                if (!surface.sample(p, hit))
                    continue;
                x = p.x;
                y = hit.y;
                z = p.y;
                for (auto& f : fields)
                    f.value = hit.interpolate(*f.values);
                double score = expr.value();
                if (!std::isfinite(score))
                    return fail("Rule returned a non-finite value");
                if (random(3) >= std::clamp(score * density, 0., 1.))
                    continue;
                sites[j * nx + i] = { { p.x, hit.y, p.y },
                                      hit.normal,
                                      glm::mix(small, large, random(4)),
                                      hash(key + 5) };
            }
        std::vector<glm::vec3> positions, normals;
        std::vector<float> widths;
        // Compare with all eligible neighbors, including thinned sites.
        // A change cannot cascade through the rest of the population.
        for (int j = 0; j < nz; ++j)
            for (int i = 0; i < nx; ++i) {
                int index = j * nx + i;
                auto& s = sites[index];
                if (!s.scale)
                    continue;
                bool keep = true;
                for (int v = std::max(0, j - 1); v <= std::min(nz - 1, j + 1);
                     ++v)
                    for (int u = std::max(0, i - 1);
                         u <= std::min(nx - 1, i + 1);
                         ++u) {
                        int k = v * nx + u;
                        auto& t = sites[k];
                        if (!t.scale || t.priority < s.priority ||
                            (t.priority == s.priority && k <= index))
                            continue;
                        auto delta = terrain::xz(t.p - s.p);
                        if (glm::dot(delta, delta) < d * d)
                            keep = false;
                    }
                if (!keep)
                    continue;
                positions.push_back(s.p);
                normals.push_back(align ? s.normal : glm::vec3(0, 1, 0));
                widths.push_back(s.scale);
            }
        auto result = Geometry::CreatePoints();
        auto points = result.get_component<PointsComponent>();
        points->set_vertices(positions);
        points->set_width(widths);
        points->set_normals(normals);
        params.set_output("Points", std::move(result));
        return true;
    }
    catch (const std::invalid_argument& e) {
        return fail(e.what());
    }
}
NODE_DECLARATION_UI(terrain_population)
{
    return "Terrain Population";
}
NODE_DEF_CLOSE_SCOPE
