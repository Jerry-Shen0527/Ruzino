#ifdef GEOM_USD_EXTENSION

#include "GCore/Components/PointsComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"
#include "volume_utils.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(points_to_mesh)
{
    b.add_input<Geometry>("Points");
    b.add_input<float>("Voxel Size").min(0.1).max(5).default_val(0.5f);
    b.add_output<Geometry>("Mesh");
}

NODE_EXECUTION_FUNCTION(points_to_mesh)
{
    auto points_geometry = params.get_input<Geometry>("Points");
    auto points = points_geometry.get_const_component<PointsComponent>();
    if (!points || points->get_vertices().empty()) {
        return false;
    }

    const std::vector<glm::vec3> vertices = points->get_vertices();
    const std::vector<float> radii = volume_utils::resolve_point_radii(
        points->get_width(), vertices.size(), 0.1f);

    // Same rasterizer as points_to_sdf / points_to_volume, then the surface is
    // extracted from the resulting level set.
    auto grid = volume_utils::rasterize_points_to_level_set(
        vertices,
        radii,
        params.get_input<float>("Voxel Size"),
        volume_utils::kDefaultHalfWidth);

    auto mesh_geometry = Geometry();
    volume_utils::make_mesh_component(
        mesh_geometry, volume_utils::grid_to_mesh_arrays(*grid, 0.0, 0.0));

    params.set_output("Mesh", std::move(mesh_geometry));

    return true;
}

NODE_DECLARATION_UI(points_to_mesh);
NODE_DEF_CLOSE_SCOPE

#endif
