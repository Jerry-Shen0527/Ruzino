#ifdef GEOM_USD_EXTENSION

#include "GCore/Components/PointsComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"
#include "volume_utils.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(points_to_volume)
{
    b.add_input<Geometry>("Points");
    // Defaults stay coherent with Radius: a sphere thinner than ~2 voxels
    // has no representable zero crossing, so the density field comes out
    // empty.
    b.add_input<float>("Voxel Size").min(0.01f).max(5.0f).default_val(0.05f);
    b.add_input<float>("Radius").min(0.001f).max(5.0f).default_val(0.1f);
    b.add_input<float>("Half Width")
        .min(1.0f)
        .max(16.0f)
        .default_val(volume_utils::kDefaultHalfWidth);

    b.add_output<Geometry>("Volume");
}

NODE_EXECUTION_FUNCTION(points_to_volume)
{
    auto points_geometry = params.get_input<Geometry>("Points");
    // Same contract as the other geometry nodes: an xform hanging off the
    // input is baked into the data, not dropped.
    points_geometry.apply_transform();
    auto points = points_geometry.get_const_component<PointsComponent>();
    if (!points || points->get_vertices().empty()) {
        return false;
    }

    const std::vector<glm::vec3> vertices = points->get_vertices();
    const std::vector<float> radii = volume_utils::resolve_point_radii(
        points->get_width(),
        vertices.size(),
        params.get_input<float>("Radius"));

    // Same rasterizer as points_to_sdf; the level set is then turned into a
    // density field so the result reads as a soft-edged volume instead of a
    // solid surface.
    auto grid = volume_utils::rasterize_points_to_level_set(
        vertices,
        radii,
        params.get_input<float>("Voxel Size"),
        params.get_input<float>("Half Width"));
    volume_utils::level_set_to_fog_volume(grid);

    auto volume_geometry = Geometry();
    volume_utils::make_volume_component(volume_geometry, grid);

    params.set_output("Volume", std::move(volume_geometry));
    return true;
}

NODE_DECLARATION_UI(points_to_volume);
NODE_DEF_CLOSE_SCOPE

#endif
