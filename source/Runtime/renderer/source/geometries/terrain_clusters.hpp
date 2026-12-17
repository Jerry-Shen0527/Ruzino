#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "nvrhi/nvrhi.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/base/gf/vec3i.h"
#include "pxr/base/vt/array.h"

namespace Ruzino::rt_geometry {
inline bool enabled(const char* key, bool defaultValue = true)
{
    const char* value = std::getenv(key);
    return value && *value ? *value != '0' : defaultValue;
}

// A terrain tile is a 9x9 vertex patch. CLAS uses local byte indices.
// All tiles share the same index buffer. GeometryIndex is the tile number,
// PrimitiveIndex is the row-major local triangle. See BindlessVertexBuffer.
struct TerrainClusters {
    nvrhi::BufferHandle clusters, bottom, addresses, bottomAddress;
    uint32_t tiles = 0, tilesPerRow = 0;

    bool build(
        nvrhi::IDevice* device,
        nvrhi::ICommandList* cmd,
        const pxr::VtVec3fArray& positions,
        const pxr::VtVec3iArray& faces,
        nvrhi::ITimerQuery* timer)
    {
        using namespace nvrhi;
        using namespace nvrhi::rt::cluster;
        RayTracingClustersFeatureInfo info{};
        if (!enabled("RZ_TERRAIN_CLAS") ||
            device->getGraphicsAPI() != GraphicsAPI::D3D12 ||
            !device->queryFeatureSupport(
                Feature::RayTracingClusters, &info, sizeof(info)) ||
            info.api != ClusterApi::Nv)
            return false;

        if (positions.empty() || positions.size() > 20000000 || faces.empty() ||
            faces.size() > 34000000)
            return false;
        uint32_t res = uint32_t(std::sqrt(double(positions.size())));
        auto regular = [&]() {
            if (res < 9 || (res - 1) % 8 ||
                size_t(res) * res != positions.size() ||
                faces.size() != 2ull * (res - 1) * (res - 1))
                return false;
            for (uint32_t y = 0; y < res - 1; ++y)
                for (uint32_t x = 0; x < res - 1; ++x) {
                    int i = y * res + x;
                    int j = i + res;
                    uint32_t t = 2 * (y * (res - 1) + x);
                    if (faces[t] != pxr::GfVec3i(i, j, i + 1) ||
                        faces[t + 1] != pxr::GfVec3i(i + 1, j, j + 1))
                        return false;
                }
            return true;
        };
        const uint32_t width = regular() ? (res - 1) / 8 : 0;
        // Adaptive terrain is emitted in tile order. Keep each consecutive
        // run of 80 triangles intact, including fans on stitched edges.
        // Even a fully disconnected run fits in byte indices (240 vertices).
        constexpr uint32_t run = 80;
        const uint32_t count =
            width ? width * width : uint32_t((faces.size() + run - 1) / run);
        const uint32_t maxVertices = width ? 81 : 3 * run;
        OperationDesc clas{}, blas{};
        auto& a = clas.params;
        a.type = OperationType::ClasBuild;
        a.mode = OperationMode::ImplicitDestinations;
        a.flags = OperationFlags::FastTrace;
        a.maxArgCount = count;
        a.clas.maxGeometryIndex = count - 1;
        a.clas.maxUniqueGeometryCount = 1;
        a.clas.maxTriangleCount = width ? 128 : run;
        a.clas.maxVertexCount = maxVertices;
        a.clas.maxTotalTriangleCount = uint32_t(faces.size());
        a.clas.maxTotalVertexCount = maxVertices * count;
        a.clas.indexFormat = OperationIndexFormat::IndexFormat8bit;
        auto& b = blas.params;
        b.type = OperationType::BlasBuild;
        b.mode = OperationMode::ImplicitDestinations;
        b.flags = OperationFlags::FastTrace;
        b.maxArgCount = 1;
        b.blas.maxClasPerBlasCount = count;
        b.blas.maxTotalClasCount = count;
        auto ca = device->getClusterOperationSizeInfo(a);
        auto ba = device->getClusterOperationSizeInfo(b);
        if (!ca.resultMaxSizeInBytes || !ba.resultMaxSizeInBytes ||
            !ca.scratchSizeInBytes || !ba.scratchSizeInBytes ||
            ca.scratchSizeInBytes + ba.scratchSizeInBytes > (1ull << 30))
            return false;

        auto make = [&](const char* name,
                        uint64_t bytes,
                        uint32_t stride,
                        bool uav = false,
                        bool storage = false) {
            return device->createBuffer(
                BufferDesc{}
                    .setDebugName(name)
                    .setByteSize(bytes)
                    .setStructStride(stride)
                    .setCanHaveUAVs(uav)
                    .setIsAccelStructStorage(storage)
                    .setKeepInitialState(true)
                    .setInitialState(
                        storage ? ResourceStates::AccelStructRead
                                : ResourceStates::ShaderResource));
        };
        using Args = nv::IndirectTriangleClasArgs;
        clusters = make("Terrain CLAS", ca.resultMaxSizeInBytes, 0, true, true);
        bottom = make("Terrain BLAS", ba.resultMaxSizeInBytes, 0, true, true);
        addresses = make("Terrain CLAS addresses", 8ull * count, 8, true);
        bottomAddress = make("Terrain BLAS address", 8, 8, true);
        auto inputs =
            make("Terrain CLAS arguments", sizeof(Args) * count, sizeof(Args));
        auto output = make(
            "Terrain BLAS arguments",
            sizeof(IndirectArgs),
            sizeof(IndirectArgs));
        std::vector<pxr::GfVec3f> packed;
        packed.reserve(81ull * count);
        std::vector<uint8_t> idx;
        std::vector<Args> args(count);
        if (width) {
            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 8; ++x) {
                    int i = y * 9 + x;
                    for (int v : { i, i + 9, i + 1, i + 1, i + 9, i + 10 })
                        idx.push_back(uint8_t(v));
                }
        }
        // The stamp lets us remap shared vertices in O(triangles) without
        // clearing an entire lookup table between clusters.
        std::vector<uint32_t> remap(width ? 0 : positions.size(), ~0u);
        for (uint32_t id = 0; id < count; ++id) {
            auto& arg = args[id];
            arg.clusterId = id;
            arg.baseGeometryIndexAndFlags.geometryIndex = id;
            arg.indexFormat = uint32_t(a.clas.indexFormat);
            arg.indexBufferStride = 1;
            arg.vertexBufferStride = 12;
            const size_t start = packed.size();
            arg.vertexBuffer = start * 12;
            if (width) {
                arg.triangleCount = 128;
                uint32_t base = 8 * ((id / width) * res + id % width);
                for (unsigned row = 0; row <= 8; ++row) {
                    const auto* p = positions.data() + base + row * res;
                    packed.insert(packed.end(), p, p + 9);
                }
            }
            else {
                uint32_t first = id * run;
                arg.triangleCount =
                    std::min(run, uint32_t(faces.size()) - first);
                arg.indexBuffer = idx.size();
                for (uint32_t j = 0; j < arg.triangleCount; ++j)
                    for (int c = 0; c < 3; ++c) {
                        const uint32_t v = faces[first + j][c];
                        if (v >= positions.size())
                            return false;
                        if ((remap[v] >> 8) != id) {
                            remap[v] =
                                (id << 8) | uint32_t(packed.size() - start);
                            packed.push_back(positions[v]);
                        }
                        idx.push_back(uint8_t(remap[v]));
                    }
            }
            arg.vertexCount = uint32_t(packed.size() - start);
        }
        while (idx.size() % 4)
            idx.push_back(0);
        auto vertices = make("Terrain tile vertices", packed.size() * 12, 12);
        auto indices = make("Terrain local indices", idx.size(), 0);
        if (!clusters || !bottom || !addresses || !bottomAddress || !inputs ||
            !output || !vertices || !indices)
            return false;
        for (auto& arg : args) {
            arg.indexBuffer += indices->getGpuVirtualAddress();
            arg.vertexBuffer += vertices->getGpuVirtualAddress();
        }
        IndirectArgs merge{ count, 8, addresses->getGpuVirtualAddress() };
        cmd->writeBuffer(indices, idx.data(), idx.size());
        cmd->writeBuffer(vertices, packed.data(), packed.size() * 12);
        cmd->writeBuffer(inputs, args.data(), args.size() * sizeof(Args));
        cmd->writeBuffer(output, &merge, sizeof(merge));
        for (auto* buffer :
             { indices.Get(), vertices.Get(), inputs.Get(), output.Get() })
            cmd->setBufferState(buffer, ResourceStates::ShaderResource);
        cmd->commitBarriers();
        clas.scratchSizeInBytes = ca.scratchSizeInBytes;
        clas.inIndirectArgsBuffer = inputs;
        clas.inOutAddressesBuffer = addresses;
        clas.outAccelerationStructuresBuffer = clusters;
        blas.scratchSizeInBytes = ba.scratchSizeInBytes;
        blas.inIndirectArgsBuffer = output;
        blas.inOutAddressesBuffer = bottomAddress;
        blas.outAccelerationStructuresBuffer = bottom;
        if (timer)
            cmd->beginTimerQuery(timer);
        cmd->executeMultiIndirectClusterOperation(clas);
        cmd->setBufferState(addresses, ResourceStates::ShaderResource);
        cmd->setBufferState(clusters, ResourceStates::AccelStructRead);
        cmd->commitBarriers();
        // A single implicitly placed BLAS starts at the aligned buffer base.
        cmd->executeMultiIndirectClusterOperation(blas);
        cmd->setBufferState(bottom, ResourceStates::AccelStructRead);
        cmd->commitBarriers();
        if (timer)
            cmd->endTimerQuery(timer);
        tiles = count;
        tilesPerRow = width;
        return true;
    }
};
}  // namespace Ruzino::rt_geometry
