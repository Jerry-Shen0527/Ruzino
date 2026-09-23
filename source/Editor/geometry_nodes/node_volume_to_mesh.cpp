#ifdef GEOM_USD_EXTENSION

#include "GCore/Components/VolumeComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"
#include "volume_utils.hpp"

NODE_DEF_OPEN_SCOPE
NODE_DECLARATION_FUNCTION(volume_to_mesh)
{
    b.add_input<Geometry>("Volume");
    // 0 is the zero crossing of a signed distance field; the density surface
    // of a fog volume (points_to_volume) instead sits around 0.5.
    b.add_input<float>("Isovalue").min(-1.0f).max(1.0f).default_val(0.0f);
    b.add_input<float>("Adaptivity").min(0.0f).max(1.0f).default_val(0.0f);

    b.add_output<Geometry>("Mesh");
}

NODE_EXECUTION_FUNCTION(volume_to_mesh)
{
    auto volume_geometry = params.get_input<Geometry>("Volume");
    // Same contract as the other geometry nodes: an xform hanging off the
    // input is baked into the grid before the surface is extracted.
    volume_geometry.apply_transform();
    auto volume = volume_geometry.get_const_component<VolumeComponent>();
    if (!volume) {
        return false;
    }

    auto grid = volume->get_grid();
    if (!grid) {
        return false;
    }

    auto mesh_geometry = Geometry();
    volume_utils::make_mesh_component(
        mesh_geometry,
        volume_utils::grid_to_mesh_arrays(
            *grid,
            params.get_input<float>("Isovalue"),
            params.get_input<float>("Adaptivity")));

    params.set_output("Mesh", std::move(mesh_geometry));
    return true;
}

NODE_DECLARATION_UI(volume_to_mesh);
NODE_DEF_CLOSE_SCOPE

#endif
