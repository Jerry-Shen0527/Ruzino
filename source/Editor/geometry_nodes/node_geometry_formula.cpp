// Numeric expressions only. A graph never evaluates host-language source.
#define exprtk_disable_string_capabilities
#define exprtk_disable_rtl_io
#define exprtk_disable_rtl_io_file
#define exprtk_disable_rtl_vecops
#define exprtk_disable_return_statement
#define exprtk_disable_break_continue
#define exprtk_disable_enhanced_features
#include <exprtk/exprtk.hpp>
#include <random>

#include "GCore/Components/CurveComponent.h"
#include "GCore/Components/MeshComponent.h"
#include "GCore/Components/PointsComponent.h"
#include "geom_node_base.h"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(geometry_formula)
{
    b.add_input<Geometry>("Geometry").optional(true);
    b.add_input<std::string>("Mode").default_val("curve");
    b.add_input<int>("U Count").min(1).max(65536).default_val(64);
    b.add_input<int>("V Count").min(1).max(4096).default_val(1);
    b.add_input<bool>("Wrap U").default_val(false);
    b.add_input<bool>("Wrap V").default_val(false);
    b.add_input<std::string>("X").default_val("x");
    b.add_input<std::string>("Y").default_val("y");
    b.add_input<std::string>("Z").default_val("z");
    b.add_input<float>("A").default_val(1.f);
    b.add_input<float>("B").default_val(1.f);
    b.add_input<float>("C").default_val(1.f);
    b.add_input<int>("Seed").default_val(42);
    b.add_output<Geometry>("Geometry");
}

NODE_EXECUTION_FUNCTION(geometry_formula)
{
    auto fail = [&](std::string msg) {
        params.set_error(("geometry_formula: " + msg).c_str());
        return false;
    };
    bool deform = params.has_input("Geometry");
    auto mode = params.get_input<std::string>("Mode");
    int nu = params.get_input<int>("U Count");
    int nv = params.get_input<int>("V Count");
    bool wu = params.get_input<bool>("Wrap U");
    bool wv = params.get_input<bool>("Wrap V");
    Geometry result;
    std::vector<glm::vec3> vertices;
    if (deform) {
        result = params.get_input<Geometry>("Geometry");
        result.apply_transform();
        if (auto m = result.get_const_component<MeshComponent>()) {
            vertices = m->get_vertices();
            mode = "mesh";
        }
        else if (auto cr = result.get_const_component<CurveComponent>()) {
            vertices = cr->get_vertices();
            mode = "curve";
        }
        else if (auto p = result.get_const_component<PointsComponent>()) {
            vertices = p->get_vertices();
            mode = "points";
        }
        else
            return fail("connect a mesh, curve or points");
        nu = static_cast<int>(vertices.size());
        nv = 1;
        wu = false;
    }
    else {
        if (mode != "curve" && mode != "mesh" && mode != "points")
            return fail("Mode must be curve, mesh or points");
        if (nu < 1 || nv < 1 || int64_t(nu) * nv > 2000000)
            return fail("expected 1 to 2000000 samples");
        if (mode != "points" &&
            (nu < (wu ? 3 : 2) || (mode == "mesh" && nv < (wv ? 3 : 2))))
            return fail("need 2 samples per axis, or 3 for a wrapped axis");
        vertices.resize(size_t(nu) * nv);
    }

    double x = 0, y = 0, z = 0, u = 0, v = 0, i = 0, j = 0, r = 0, s = 0;
    exprtk::symbol_table<double> symbols;
    symbols.add_constants();
    symbols.add_constant("tau", 6.283185307179586);
    symbols.add_constant("a", params.get_input<float>("A"));
    symbols.add_constant("b", params.get_input<float>("B"));
    symbols.add_constant("c", params.get_input<float>("C"));
    symbols.add_variable("x", x);
    symbols.add_variable("y", y);
    symbols.add_variable("z", z);
    symbols.add_variable("u", u);
    symbols.add_variable("v", v);
    symbols.add_variable("i", i);
    symbols.add_variable("j", j);
    symbols.add_variable("r", r);
    symbols.add_variable("s", s);
    exprtk::expression<double> xyz[3];
    exprtk::parser<double> parser;
    auto& settings = parser.settings();
    settings.disable_all_control_structures()
        .disable_all_assignment_ops()
        .disable_local_vardef();
    settings.enable_control_structure(
        exprtk::parser<double>::settings_store::e_ctrl_ifelse);
    settings.set_max_stack_depth(64);
    const char* names[] = { "X", "Y", "Z" };
    for (int k = 0; k < 3; ++k) {
        auto source = params.get_input<std::string>(names[k]);
        if (source.size() > 1024)
            return fail("limit each expression to 1024 bytes");
        xyz[k].register_symbol_table(symbols);
        if (!parser.compile(source, xyz[k]))
            return fail(std::string(names[k]) + " — " + parser.error());
    }
    std::mt19937 random(params.get_input<int>("Seed"));
    for (int row = 0; row < nv; ++row) {
        j = row;
        v = j / std::max(1, nv - int(!wv));
        s = random() / 4294967296.0;
        for (int col = 0; col < nu; ++col) {
            i = col;
            u = i / std::max(1, nu - int(!wu));
            r = random() / 4294967296.0;
            auto& p = vertices[size_t(row) * nu + col];
            x = deform ? p.x : u;
            y = deform ? p.y : v;
            z = deform ? p.z : 0.0;
            for (int k = 0; k < 3; ++k) {
                p[k] = static_cast<float>(xyz[k].value());
                if (!std::isfinite(p[k]))
                    return fail(
                        std::string(names[k]) + " non-finite at (" +
                        std::to_string(col) + ", " + std::to_string(row) + ")");
            }
        }
    }

    if (mode == "mesh") {
        if (!deform)
            result = Geometry::CreateMesh();
        auto mesh = result.get_component<MeshComponent>();
        mesh->set_vertices(vertices);
        mesh->set_normals({});
        if (!deform) {
            std::vector<int> indices;
            for (int row = 0; row < nv - int(!wv); ++row) {
                int t = row * nu, q = ((row + 1) % nv) * nu;
                for (int col = 0; col < nu - int(!wu); ++col) {
                    int next = (col + 1) % nu;
                    indices.insert(
                        indices.end(),
                        { t + col, t + next, q + next, q + col });
                }
            }
            mesh->set_face_vertex_indices(indices);
            mesh->set_face_vertex_counts(
                std::vector<int>(indices.size() / 4, 4));
        }
    }
    else if (mode == "curve") {
        if (!deform)
            result = Geometry::CreateCurve();
        auto curve = result.get_component<CurveComponent>();
        curve->set_vertices(vertices);
        curve->set_curve_normals({});
        if (!deform) {
            curve->set_curve_counts(std::vector<int>(nv, nu));
            curve->set_periodic(wu);
        }
    }
    else {
        if (!deform)
            result = Geometry::CreatePoints();
        result.get_component<PointsComponent>()->set_vertices(vertices);
    }
    params.set_output("Geometry", std::move(result));
    return true;
}
NODE_DECLARATION_UI(geometry_formula)
{
    return "Geometry Formula";
}
NODE_DEF_CLOSE_SCOPE
