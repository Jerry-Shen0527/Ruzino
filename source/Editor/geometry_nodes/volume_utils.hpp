// Point cloud <-> volume conversions for the node graph.
//
// No new socket type is involved: a point cloud travels as a Geometry carrying
// a PointsComponent, a volume as a Geometry carrying a VolumeComponent (an
// openvdb::FloatGrid), and a surface as a Geometry carrying a MeshComponent.
// The point-to-surface family shares one OpenVDB rasterizer and one
// volume-to-mesh conversion, so that code lives here rather than being
// duplicated per node:
//
//   points_to_sdf     points -> level set (signed distance field)
//   points_to_volume  points -> fog volume (density)
//   points_to_mesh    points -> surface mesh (rasterize, then mesh)
//   volume_to_mesh    volume -> surface mesh
//
// Everything here is `inline` so multiple node .cpp files can include this
// header without ODR violations. It has to stay a header: add_nodes() turns
// every *.cpp in the node source directory into its own node module.

#pragma once

#ifdef GEOM_USD_EXTENSION

#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetUtil.h>
#include <openvdb/tools/ParticlesToLevelSet.h>
#include <openvdb/tools/VolumeToMesh.h>

#include <algorithm>
#include <glm/glm.hpp>
#include <limits>
#include <vector>

#include "GCore/Components/MeshComponent.h"
#include "GCore/Components/VolumeComponent.h"
#include "GCore/GOP.h"

namespace Ruzino {
namespace volume_utils {

    using FloatGridPtr = openvdb::FloatGrid::Ptr;

    // Default narrow band half width, in voxel units. Matches the value
    // points_to_mesh has always used, and must stay above one voxel or zero
    // crossings are not guaranteed.
    inline constexpr float kDefaultHalfWidth =
        static_cast<float>(openvdb::LEVEL_SET_HALF_WIDTH);

    // openvdb::tools::ParticlesToLevelSet reads a raw point list through this
    // interface.
    struct WrappingParticleList {
        using PosType = openvdb::Vec3R;

        WrappingParticleList(
            const std::vector<glm::vec3>& positions,
            const std::vector<float>& radii)
            : positions(positions),
              radii(radii)
        {
        }

        // Total number of particles. Always required.
        size_t size() const
        {
            return positions.size();
        }

        // Required by rasterizeSpheres().
        void getPos(size_t n, openvdb::Vec3R& xyz) const
        {
            const auto& point = positions[n];
            xyz = { point[0], point[1], point[2] };
        }

        // Required by rasterizeSpheres().
        void getPosRad(size_t n, openvdb::Vec3R& xyz, openvdb::Real& radius)
            const
        {
            getPos(n, xyz);
            radius = radii[n];
        }

        // Required by rasterizeTrails(), which the volume nodes do not use.
        void getPosRadVel(
            size_t n,
            openvdb::Vec3R& xyz,
            openvdb::Real& radius,
            openvdb::Vec3R& velocity) const
        {
            getPosRad(n, xyz, radius);
            velocity = { 0.0, 0.0, 0.0 };
        }

        const std::vector<glm::vec3>& positions;
        const std::vector<float>& radii;
    };

    // Sphere radius per point: the authored widths, with points that carry no
    // width falling back to a uniform radius.
    inline std::vector<float> resolve_point_radii(
        const std::vector<float>& widths,
        size_t point_count,
        float fallback_radius)
    {
        std::vector<float> radii = widths;
        if (radii.size() < point_count) {
            radii.resize(
                point_count, fallback_radius > 0.0f ? fallback_radius : 0.1f);
        }
        return radii;
    }

    // Narrow-band level set around the given spheres. The grid is world-space
    // and its transform is the uniform voxel-size scaling, so the field lines
    // up with the input point coordinates and with the meshes this module
    // extracts from it.
    inline FloatGridPtr rasterize_points_to_level_set(
        const std::vector<glm::vec3>& positions,
        const std::vector<float>& radii,
        float voxel_size,
        float half_width)
    {
        const double voxel = static_cast<double>(
            std::clamp(voxel_size, 0.001f, std::numeric_limits<float>::max()));
        const double band = static_cast<double>(std::max(half_width, 1.0f));

        FloatGridPtr grid =
            openvdb::createLevelSet<openvdb::FloatGrid>(voxel, band);

        openvdb::tools::ParticlesToLevelSet<openvdb::FloatGrid> raster(*grid);
        raster.setGrainSize(1);  // a value of zero disables threading

        const WrappingParticleList particles(positions, radii);
        raster.rasterizeSpheres(particles);
        return grid;
    }

    // Convert a level set into a sparse fog volume: the interior becomes
    // density 1, the exterior 0, with a linear ramp across the narrow band.
    // The conversion happens in place, so only pass a grid nobody else refers
    // to. sdfToFogVolume() also retags the grid as a fog volume for us.
    inline void level_set_to_fog_volume(const FloatGridPtr& grid)
    {
        if (grid) {
            openvdb::tools::sdfToFogVolume(*grid);
        }
    }

    // Surface extracted from a scalar field, in the layout a MeshComponent
    // consumes.
    struct MeshArrays {
        std::vector<glm::vec3> vertices;
        std::vector<int> face_vertex_counts;
        std::vector<int> face_vertex_indices;
    };

    // `isovalue` selects the level to mesh: 0 is the zero crossing of an SDF,
    // while the density surface of a fog volume sits around 0.5.
    inline MeshArrays grid_to_mesh_arrays(
        const openvdb::FloatGrid& grid,
        double isovalue,
        double adaptivity)
    {
        std::vector<openvdb::Vec3s> points;
        std::vector<openvdb::Vec3I> triangles;
        std::vector<openvdb::Vec4I> quads;

        openvdb::tools::volumeToMesh(
            grid, points, triangles, quads, isovalue, adaptivity, true);

        MeshArrays mesh;
        mesh.vertices.reserve(points.size());
        for (const auto& point : points) {
            mesh.vertices.emplace_back(point[0], point[1], point[2]);
        }

        mesh.face_vertex_counts.reserve(quads.size() + triangles.size());
        mesh.face_vertex_indices.reserve(
            quads.size() * 4 + triangles.size() * 3);

        for (const auto& quad : quads) {
            mesh.face_vertex_counts.emplace_back(4);
            // Reverse winding order: CCW -> CW or CW -> CCW
            mesh.face_vertex_indices.emplace_back(quad[0]);
            mesh.face_vertex_indices.emplace_back(quad[3]);
            mesh.face_vertex_indices.emplace_back(quad[2]);
            mesh.face_vertex_indices.emplace_back(quad[1]);
        }

        for (const auto& triangle : triangles) {
            mesh.face_vertex_counts.emplace_back(3);
            // Reverse winding order: CCW -> CW or CW -> CCW
            mesh.face_vertex_indices.emplace_back(triangle[0]);
            mesh.face_vertex_indices.emplace_back(triangle[2]);
            mesh.face_vertex_indices.emplace_back(triangle[1]);
        }

        return mesh;
    }

    // Attach a fresh MeshComponent holding `mesh` to `geometry`.
    inline std::shared_ptr<MeshComponent> make_mesh_component(
        Geometry& geometry,
        const MeshArrays& mesh)
    {
        auto component = std::make_shared<MeshComponent>(&geometry);
        component->set_vertices(mesh.vertices);
        component->set_face_vertex_counts(mesh.face_vertex_counts);
        component->set_face_vertex_indices(mesh.face_vertex_indices);
        geometry.attach_component(component);
        return component;
    }

    // Attach a fresh VolumeComponent holding `grid` to `geometry`.
    inline std::shared_ptr<VolumeComponent> make_volume_component(
        Geometry& geometry,
        const FloatGridPtr& grid)
    {
        auto component = std::make_shared<VolumeComponent>(&geometry);
        component->add_grid(grid);
        geometry.attach_component(component);
        return component;
    }

}  // namespace volume_utils
}  // namespace Ruzino

#endif  // GEOM_USD_EXTENSION
