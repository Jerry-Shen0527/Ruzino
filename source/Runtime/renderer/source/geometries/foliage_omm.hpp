#pragma once
#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace Ruzino::foliage {
#include "foliage_mask.slangh"

constexpr unsigned level = RZ_SPRAY_LEVEL;
constexpr unsigned grid = 1u << level;
constexpr unsigned variants = 4;
constexpr unsigned bytesPerMask = grid * grid / 8;

struct Coord {
    int x, y;
};
inline Coord midpoint(Coord a, Coord b)
{
    return { (a.x + b.x) / 2, (a.y + b.y) / 2 };
}

// Walk the DXR barycentric space-filling curve. The middle child flips
// vertically and the last child reverses the horizontal direction.
inline const auto& masks()
{
    static const auto data = []() {
        std::array<uint32_t, variants * bytesPerMask / 4> bits{};
        unsigned id = 0;
        auto visit = [&](auto&& self, Coord a, Coord b, Coord c, unsigned depth)
            -> void {
            if (!depth) {
                for (int k = 0; k < variants; ++k)
                    if (rzNeedleCoverage(a.x + b.x + c.x, a.y + b.y + c.y, k))
                        bits[k * bytesPerMask / 4 + id / 32] |= 1u << (id % 32);
                ++id;
                return;
            }
            auto ab = midpoint(a, b), bc = midpoint(b, c), ac = midpoint(a, c);
            self(self, a, ab, ac, depth - 1);
            self(self, ac, bc, ab, depth - 1);
            self(self, ab, b, bc, depth - 1);
            self(self, bc, ac, c, depth - 1);
        };
        visit(visit, { 0, 0 }, { grid, 0 }, { 0, grid }, level);
        return bits;
    }();
    return data;
}

// An array is shared by every triangle and every instance of a prototype.
// Keep upload buffers and usage records alive with the owning BLAS.
struct Maps {
    nvrhi::BufferHandle data, descriptions, indices;
    nvrhi::rt::OpacityMicromapHandle array;
    nvrhi::rt::OpacityMicromapUsageCount usage{};
    bool attach(
        nvrhi::IDevice* device,
        nvrhi::ICommandList* cmd,
        nvrhi::rt::GeometryTriangles& triangles,
        unsigned count)
    {
        using namespace nvrhi;
        const char* toggle = std::getenv("RZ_FOLIAGE_OMM");
        if (!count || (toggle && *toggle == '0') ||
            !device->queryFeatureSupport(Feature::RayTracingOpacityMicromap))
            return false;
        constexpr auto format = rt::OpacityMicromapFormat::OC1_2_State;
        struct Entry {
            uint32_t offset;
            uint16_t depth, format;
        };
        static_assert(sizeof(Entry) == 8);
        Entry entries[variants];
        for (unsigned k = 0; k < variants; ++k)
            entries[k] = { k * bytesPerMask, level, uint16_t(format) };
        auto buffer = [&](size_t length, const char* name) {
            return device->createBuffer(
                BufferDesc()
                    .setDebugName(name)
                    .setByteSize(length)
                    .setIsAccelStructBuildInput(true)
                    .setInitialState(ResourceStates::CopyDest)
                    .setKeepInitialState(true));
        };
        if (!array) {
            data = buffer(sizeof(masks()), "Needle masks");
            descriptions = buffer(sizeof(entries), "Needle OMM descriptors");
            if (!data || !descriptions)
                return false;
            rt::OpacityMicromapDesc desc{};
            desc.setDebugName("TreeGen sprays")
                .setCounts({ { variants, level, format } })
                .setFlags(rt::OpacityMicromapBuildFlags::FastTrace)
                .setInputBuffer(data)
                .setPerOmmDescs(descriptions);
            array = device->createOpacityMicromap(desc);
            if (!array)
                return false;
            cmd->writeBuffer(data, masks().data(), sizeof(masks()));
            cmd->writeBuffer(descriptions, entries, sizeof(entries));
            cmd->buildOpacityMicromap(array, desc);
        }
        std::vector<uint32_t> ids(count);
        for (unsigned k = 0; k < count; ++k)
            ids[k] = k % variants;
        indices = buffer(ids.size() * 4, "Needle OMM indices");
        if (!indices)
            return false;
        cmd->writeBuffer(indices, ids.data(), ids.size() * 4);
        usage = { count, level, format };
        triangles.setOpacityMicromap(array)
            .setOmmIndexBuffer(indices)
            .setOmmIndexFormat(Format::R32_UINT)
            .setNumOmmUsageCounts(1)
            .setPOmmUsageCounts(&usage);
        return true;
    }
};
}  // namespace Ruzino::foliage
