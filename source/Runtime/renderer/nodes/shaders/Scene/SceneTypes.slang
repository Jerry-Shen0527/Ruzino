/***************************************************************************
 # Copyright (c) 2015-24, NVIDIA CORPORATION. All rights reserved.
 #
 # Redistribution and use in source and binary forms, with or without
 # modification, are permitted provided that the following conditions
 # are met:
 #  * Redistributions of source code must retain the above copyright
 #    notice, this list of conditions and the following disclaimer.
 #  * Redistributions in binary form must reproduce the above copyright
 #    notice, this list of conditions and the following disclaimer in the
 #    documentation and/or other materials provided with the distribution.
 #  * Neither the name of NVIDIA CORPORATION nor the names of its
 #    contributors may be used to endorse or promote products derived
 #    from this software without specific prior written permission.
 #
 # THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS "AS IS" AND ANY
 # EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 # IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 # PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 # CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 # EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 # PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
 # PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY
 # OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 # (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 # OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 **************************************************************************/
#pragma once
#include "utils/HostDeviceShared.slangh"
#include "SceneDefines.slangh"

#ifdef HOST_CODE
#include "utils/Math/PackedFormats.h"
#include "VertexInfo.slang"
#else
import utils.Math.PackedFormats;
import utils.SlangUtils;
import utils.Attributes;
__exported import Scene.VertexInfo;
#endif

RUZINO_NAMESPACE_OPEN_SCOPE

/** Geometry instance ID.
    This uniquely identifies a geometry instance in the scene.
    All instances are sequentially indexed, with mesh instances first.
    This may change in the future, but a lot of existing code relies on it.
*/
struct GeometryInstanceID {
    uint index;  ///< Global instance index. This is computed as InstanceID() +
                 ///< GeometryIndex().

#ifndef HOST_CODE
    /** Construct a geometry instance ID.
        \param[in] instanceID The DXR InstanceID() system value.
        \param[in] geometryIndex The DXR GeometryIndex() system value.
    */
    __init(uint instanceID, uint geometryIndex)
    {
        index = instanceID + geometryIndex;
    }
#endif
};

/** Geometry types in the scene.
 */
enum class GeometryType : uint32_t {
    None = GEOMETRY_TYPE_NONE,
    TriangleMesh = GEOMETRY_TYPE_TRIANGLE_MESH,
    DisplacedTriangleMesh = GEOMETRY_TYPE_DISPLACED_TRIANGLE_MESH,
    Curve = GEOMETRY_TYPE_CURVE,
    Light = GEOMETRY_TYPE_LIGHT,
    SDFGrid = GEOMETRY_TYPE_SDF_GRID,
    Custom = GEOMETRY_TYPE_CUSTOM,

    Count
};

/** Flags indicating what geometry types exist in the scene.
 */
enum class GeometryTypeFlags : uint32_t {
    TriangleMesh = (1u << GEOMETRY_TYPE_TRIANGLE_MESH),
    DisplacedTriangleMesh = (1u << GEOMETRY_TYPE_DISPLACED_TRIANGLE_MESH),
    Curve = (1u << GEOMETRY_TYPE_CURVE),
    Light = (1u << GEOMETRY_TYPE_LIGHT),
    SDFGrid = (1u << GEOMETRY_TYPE_SDF_GRID),
    Custom = (1u << GEOMETRY_TYPE_CUSTOM),
};

#ifdef HOST_CODE
FALCOR_ENUM_CLASS_OPERATORS(GeometryTypeFlags);
#endif

enum class GeometryInstanceFlags : uint32_t {
    None = 0x0,

    // Mesh flags.
    Use16BitIndices =
        0x1,          ///< Indices are in 16-bit format. The default is 32-bit.
    IsDynamic = 0x2,  ///< Mesh is dynamic, either through skinning or vertex
                      ///< animations.
    TransformFlipped =
        0x4,  ///< Instance transform flips the coordinate system handedness.
              ///< TODO: Deprecate this flag if we need an extra bit.
    IsObjectFrontFaceCW =
        0x8,  ///< Front-facing side has clockwise winding in object space. Note
              ///< that the winding in world space may be flipped due to the
              ///< instance transform.
    IsWorldFrontFaceCW =
        0x10,  ///< Front-facing side has clockwise winding in world space. This
               ///< is the combination of the mesh winding and instance
               ///< transform handedness.
};

enum class InterpolationType : uint32_t {
    Vertex = 0,       ///< Vertex interpolation.
    FaceVarying = 1,  ///< Face-varying interpolation.
};

struct GeometryInstanceData {
    static const uint kTypeBits = 3;
    static const uint kTypeOffset = 32 - kTypeBits;

    uint flags;  ///< Upper kTypeBits bits are reserved for storing the type.
    uint materialID;
    uint geometryID;
    uint padding;
    float4x4 transform;  ///< Instance transform.

#ifdef HOST_CODE
    GeometryInstanceData() = default;

    GeometryInstanceData(GeometryType type)
        : flags((uint32_t)type << kTypeOffset)
    {
    }
#endif

    GeometryType getType() CONST_FUNCTION
    {
        return GeometryType(flags >> kTypeOffset);
    }

    bool isDynamic() CONST_FUNCTION
    {
        return (flags & (uint)GeometryInstanceFlags::IsDynamic) != 0;
    }

    bool isWorldFrontFaceCW() CONST_FUNCTION
    {
        return (flags & (uint)GeometryInstanceFlags::IsWorldFrontFaceCW) != 0;
    }
};

/** Volume descriptor for a raymarchable 3D voxel grid, and for procedural
  path-traced clouds.

  Carries everything the volume intersection / closest-hit shaders need to
  sample a per-voxel (density, r, g, b) field -- one Float4 entry per voxel
  of a gridResX x gridResY x gridResZ grid, laid out (z*gridResY + y)*gridResX
  + x -- plus the grid's world-space origin (gridMin) and per-axis voxel size
  (cellSize). The canonical producer is a simulation node packing its fields
  through SharedGPUBufferRegistry (see RHI/grid_field_desc.hpp); any node that
  emits the same layout renders through the same hit group.

  The paint shading (first-cross + penetration blend, Wetbrush paper §6)
  raymarches the grid's world AABB, sampling the density every quarter of the
  smallest cellSize axis.

  When volumeKind == Cloud, bindlessIndex/gridRes/cellSize/gridMin are unused:
  the cloud's density is procedural (fbm + Worley noise sampled in the
  cloud_intersection.slang helpers), and only boundsMin/boundsMax + the cloud*
  fields below drive rendering.
*/
// Discriminator for which hit-group family a volume routes to.
//   GridVolume  = generic voxel (density,rgb) grid, paint shading (hit groups
//                 4/5, first-cross + penetration blend, absorbing surface).
//   Cloud       = procedural path-traced cloud (hit groups 6/7, Beer-Lambert +
//                 Henyey-Greenstein + light-march NEE, transmits through).
enum class VolumeKind : uint32_t {
    GridVolume   = 0,  ///< historically "Wetbrush" — a paint density+color grid
    Cloud        = 1,
    CloudUnbiased = 2,  ///< delta/ratio-tracking cloud (hit-group slots 8/9)
};

struct VolumeDesc {
    uint bindlessIndex;  ///< Index into t_BindlessBuffers for the Float4
                         ///< (density, r, g, b) per-voxel array.
    uint gridResX;       ///< Grid resolution in X.
    uint gridResY;       ///< Grid resolution in Y.
    uint gridResZ;       ///< Grid resolution in Z.
    float3 cellSize;     ///< World-space size of one voxel, per axis.
    float3 gridMin;      ///< World-space min corner of the grid (voxel 0,0,0).
    float3 boundsMin;    ///< World-space grid AABB min (for intersection).
    float3 boundsMax;    ///< World-space grid AABB max.
    uint volumeKind;     ///< VolumeKind (0=GridVolume, 1=Cloud).

    // --- Cloud parameters (used only when volumeKind == Cloud) ---
    // Density shaping: noise is sampled in a NORMALIZED space [0,1]^3 over the
    // AABB, then fbm/Worley frequencies are in that space. layerMin/layerMax
    // are the cloud-layer height fraction within [0,1] (0=AABB bottom, 1=top).
    float coverage;        ///< [0,1] coverage threshold on the base shape (LOWER = more cloud, soft smoothstep shoulder).
    float densityScale;    ///< Physical extinction coefficient sigma_t in 1/m (sigma_t = densityScale*density; ~0.05/m for cumulus).
    float phaseG;          ///< Henyey-Greenstein anisotropy (~0.6-0.8 for water clouds).
    float layerTop;        ///< Height fraction (in AABB [0,1]) of cloud top.
    float layerBottom;     ///< Height fraction of cloud base.
    float detailErosion;   ///< [0,1] how much the Worley detail erodes the base shape.
    float weatherTime;     ///< Seconds sampled from the authored weather clock.
    float evolutionRate;   ///< Vertical turnover in noise cells per second.
    float3 noiseFreq;      ///< Per-axis fbm frequency (.x=horizontal X, .y=vertical, .z=horizontal Z). Allows anisotropic clouds over thin/wide slabs.
    float3 worleyFreq;     ///< Per-axis Worley erosion frequency.
    float2 windXZ;         ///< Horizontal wind in metres per second.
};

enum class MeshFlags : uint32_t {
    None = 0x0,
    Use16BitIndices =
        0x1,          ///< Indices are in 16-bit format. The default is 32-bit.
    IsSkinned = 0x2,  ///< Mesh is skinned and has corresponding vertex data.
    IsFrontFaceCW = 0x4,  ///< Front-facing side has clockwise winding in object
                          ///< space. Note that the winding in world space may
                          ///< be flipped due to the instance transform.
    IsDisplaced = 0x8,    ///< Mesh has displacement map.
    IsAnimated = 0x10,    ///< Mesh is affected by vertex-animations.
    HasPerPointColor =
        0x20,  ///< Point cloud: a per-point RGB block lives at texCrdOffset;
               ///< hit groups shade with it directly (debug visualization).
    IsCapsuleSegments =
        0x40,  ///< Point cloud: each prim is a capsule segment — endpoint A at
               ///< vbOffset, endpoint B at normalOffset, radius at ibOffset
               ///< (debug bristles).
    NeedleCards = 0x80,
    SweptSegments = 0x100,
    TerrainClusters = 0x200,
};

/** Mesh data stored in 32B.
 */
struct MeshDesc {
    uint bindlessIndex;  ///< Index into the bindless vertex buffer.
    uint vbOffset;       ///< Offset into global vertex buffer.
    uint
        ibOffset;  ///< Offset into global index buffer, or zero if non-indexed.
    uint texCrdOffset;  ///< Offset into texture coordinate buffer, or zero if
                        ///< no texture coordinates.

    uint normalOffset;  ///< Offset into normal buffer, or zero if no normals.
    uint tangentOffset;  ///< Offset into tangent buffer, or zero if no tangents.
    uint skinningVbOffset;  ///< Offset into skinning data buffer, or zero if no
                            ///< skinning data.
    uint prevVbOffset;  ///< Offset into previous vertex data buffer, or zero if
                        ///< neither skinned or animated.
    // uint materialID;        ///< Material ID.
    uint flags; ///< See MeshFlags.
    uint subsetMatIdOffset;

    InterpolationType texCrdInterpolation;
    InterpolationType normalInterpolation;
    InterpolationType tangentInterpolation;

    uint rtData; ///< LSS byte offset or terrain tile count per row.

    bool use16BitIndices() CONST_FUNCTION
    {
        return (flags & (uint)MeshFlags::Use16BitIndices) != 0;
    }

    bool isSkinned() CONST_FUNCTION
    {
        return (flags & (uint)MeshFlags::IsSkinned) != 0;
    }

    bool isAnimated() CONST_FUNCTION
    {
        return (flags & (uint)MeshFlags::IsAnimated) != 0;
    }

    bool isDynamic() CONST_FUNCTION
    {
        return isSkinned() || isAnimated();
    }

    bool isFrontFaceCW() CONST_FUNCTION
    {
        return (flags & (uint)MeshFlags::IsFrontFaceCW) != 0;
    }

    bool isDisplaced() CONST_FUNCTION
    {
        return (flags & (uint)MeshFlags::IsDisplaced) != 0;
    }
};

struct StaticVertexData {
    float3 position;    ///< Position.
    float3 normal;      ///< Shading normal.
    float4 tangent;     ///< Shading tangent. The bitangent is computed:
                        ///< cross(normal, tangent.xyz) * tangent.w. NOTE: The
                        ///< tangent is *only* valid when tangent.w != 0.
    float2 texCrd;      ///< Texture coordinates.
    float curveRadius;  ///< Curve cross-sectional radius. Valid only for
                        ///< geometry generated from curves.

    uint subset_material_id; ///< Material ID for the subset.
};

/** Vertex data packed into 32B for aligned access.
 */
struct PackedStaticVertexData {
    float3 position;
    float3 packedNormalTangentCurveRadius;
    float2 texCrd;

#ifdef HOST_CODE
    PackedStaticVertexData() = default;
    PackedStaticVertexData(const StaticVertexData& v)
    {
        pack(v);
    }
    void pack(const StaticVertexData& v)
    {
        position = v.position;
        texCrd = v.texCrd;

        uint3 n = f32tof16(v.normal);

        float packedTangentSignCurveRadius = v.tangent.w;

        if (v.curveRadius > 0.f) {
            // This is safe because if v.curveRadius > 0 then v.tangent.w != 0
            // (curves always have valid tangents).
            FALCOR_ASSERT(v.tangent.w != 0.f);
            packedTangentSignCurveRadius *= v.curveRadius;
        }
        uint t_w = f32tof16(packedTangentSignCurveRadius);

        packedNormalTangentCurveRadius.x = asfloat((n.y << 16) | n.x);
        packedNormalTangentCurveRadius.y = asfloat((t_w << 16) | n.z);
        packedNormalTangentCurveRadius.z =
            asfloat(encodeNormal2x16(v.tangent.xyz()));
    }

#else  // !HOST_CODE
    [mutating]
    void pack(const StaticVertexData v)
    {
        position = v.position;
        texCrd = v.texCrd;

        uint3 n = f32tof16(v.normal);

        float packedTangentSignCurveRadius = v.tangent.w;
        // This is safe because if v.curveRadius > 0 then v.tangent.w != 0
        // (curves always have valid tangents).
        if (v.curveRadius > 0.f)
            packedTangentSignCurveRadius *= v.curveRadius;
        uint t_w = f32tof16(packedTangentSignCurveRadius);

        packedNormalTangentCurveRadius.x = asfloat((n.y << 16) | n.x);
        packedNormalTangentCurveRadius.y = asfloat((t_w << 16) | n.z);
        packedNormalTangentCurveRadius.z =
            asfloat(encodeNormal2x16(v.tangent.xyz));
    }
#endif

    StaticVertexData unpack() CONST_FUNCTION
    {
        StaticVertexData v;
        v.position = position;
        v.texCrd = texCrd;

        v.normal.x =
            f16tof32(asuint(packedNormalTangentCurveRadius.x) & 0xffff);
        v.normal.y = f16tof32(asuint(packedNormalTangentCurveRadius.x) >> 16);
        v.normal.z =
            f16tof32(asuint(packedNormalTangentCurveRadius.y) & 0xffff);
        v.normal = normalize(v.normal);

        float3 tangent =
            decodeNormal2x16(asuint(packedNormalTangentCurveRadius.z));
        float packedTangentSignCurveRadius =
            f16tof32(asuint(packedNormalTangentCurveRadius.y) >> 16);
        v.tangent = float4(tangent, sign(packedTangentSignCurveRadius));

        v.curveRadius = STD_NAMESPACE abs(packedTangentSignCurveRadius);

        return v;
    }
};

struct PrevVertexData {
    float3 position;
};

struct SkinningVertexData {
    uint4 boneID;
    float4 boneWeight;
    uint staticIndex;  ///< The index in the static vertex buffer.
    uint bindMatrixID;
    uint skeletonMatrixID;
};

struct CurveDesc {
    uint vbOffset;     ///< Offset into global curve vertex buffer.
    uint ibOffset;     ///< Offset into global curve index buffer.
    uint vertexCount;  ///< Vertex count.
    uint indexCount;   ///< Index count.
    uint degree;       ///< Polynomial degree of curve; linear (1) by default.
    uint materialID;   ///< Material ID.

    uint getSegmentCount() CONST_FUNCTION
    {
        return indexCount;
    }
};

struct StaticCurveVertexData {
    float3 position;  ///< Position.
    float radius;     ///< Radius of the sphere at curve ends.
    float2 texCrd;    ///< Texture coordinates.
};

struct DynamicCurveVertexData {
    float3 position;  ///< Position.
};

/** Custom primitive data.
    The custom primitives are currently mapped 1:1 to the list of custom
   primitive AABBs.
*/
struct CustomPrimitiveDesc {
    uint userID;  ///< User-defined ID that is specified during scene creation.
                  ///< This can be used to identify different sub-types of
                  ///< custom primitives.
    uint aabbOffset;  ///< Offset into list of procedural primitive AABBs.
};

#ifndef HOST_CODE

#ifndef SCENE_INDEX_BUFFER_COUNT
// #error "Define SCENE_INDEX_BUFFER_COUNT, SCENE_INDEX_BUFFER_INDEX_BITS"
#define SCENE_INDEX_BUFFER_COUNT      1  // here for the benefit of the IntelliSense
#define SCENE_INDEX_BUFFER_INDEX_BITS 1
#endif  // SCENE_INDEX_BUFFER_COUNT

/**
 * GPU representation for SplitBuffer<uint32_T>.
 * Unlike the SplitVertexBuffer, this wraps a ByteAddressBuffer access rather
 * than StructuredBuffer, but since we do not have templates, Load<uint16_t3>
 * has to be explicitly instantiated.
 *
 * Functions as an adaptor when we need larger-than-4GB buffers.
 * In such case, the top bits of the index are used to select which buffers
 * is the item in, while the lower bits address the item inside the buffer.
 * Host is only used for static_asserts.
 */
struct SplitIndexBuffer {
    typedef uint ElementType;
    static constexpr uint kBufferIndexBits =
        SCENE_INDEX_BUFFER_INDEX_BITS;  // log2(sizeof(ElementType))
    static constexpr uint kBufferIndexOffset = 32 - kBufferIndexBits;
    static constexpr uint kElementIndexMask = (1u << kBufferIndexOffset) - 1;
    static constexpr uint kBufferCount = SCENE_INDEX_BUFFER_COUNT;

#if SCENE_INDEX_BUFFER_COUNT > 0
#if SCENE_INDEX_BUFFER_COUNT > 1
    /// TODO: Once the [root] signature issue has been solved, this should be
    /// the only version
    ByteAddressBuffer data[kBufferCount];
#else
    [root]
    ByteAddressBuffer data[kBufferCount];
#endif

    /// baseOffset - offset to the start of the mesh
    /// byteIndex - bytes to read from offset
    /// Returns bytes starting baseOffset*4 + byteIndex, handling the uint
    /// overflow for large buffers. expected usage is LoadUint16_t3(baseOffset,
    /// baseOffset*4 + index)
    uint16_t3 Load16b(uint baseOffset, uint triangleIndex)
    {
        if (kBufferCount == 1)
            return data[0].Load<uint16_t3>(baseOffset * 4 + triangleIndex * 6);
        uint bufferIndex = baseOffset >> kBufferIndexOffset;
        uint byteOffset = (baseOffset & kElementIndexMask) * 4;
        return data[bufferIndex].Load<uint16_t3>(
            byteOffset + triangleIndex * 6);
    }

    uint3 Load32b(uint baseOffset, uint triangleIndex)
    {
        if (kBufferCount == 1)
            return data[0].Load3(baseOffset * 4 + triangleIndex * 12);
        uint bufferIndex = baseOffset >> kBufferIndexOffset;
        uint byteOffset = (baseOffset & kElementIndexMask) * 4;
        return data[bufferIndex].Load3(byteOffset + triangleIndex * 12);
    }
#endif  // SCENE_INDEX_BUFFER_COUNT > 0
};

#ifndef SCENE_VERTEX_BUFFER_COUNT
// #error "Define SCENE_VERTEX_BUFFER_COUNT, SCENE_VERTEX_BUFFER_INDEX_BITS"
#define SCENE_VERTEX_BUFFER_COUNT      1  // here for the benefit of the IntelliSense
#define SCENE_VERTEX_BUFFER_INDEX_BITS 1
#endif  // SCENE_VERTEX_BUFFER_COUNT

/**
 * GPU representation for SplitBuffer<PackedStaticVertexData>.
 * All comments apply to RWSplitVertexBuffer below as well.
 *
 * Functions as an adaptor when we need larger-than-4GB buffers.
 * In such case, the top bits of the index are used to select which buffers
 * is the item in, while the lower bits address the item inside the buffer.
 * Host is only used for static_asserts.
 */
struct SplitVertexBuffer {
    typedef PackedStaticVertexData ElementType;
    static constexpr uint kBufferIndexBits = SCENE_VERTEX_BUFFER_INDEX_BITS;
    static constexpr uint kBufferIndexOffset = 32 - kBufferIndexBits;
    static constexpr uint kElementIndexMask = (1u << kBufferIndexOffset) - 1;
    static constexpr uint kBufferCount = SCENE_VERTEX_BUFFER_COUNT;

#if SCENE_VERTEX_BUFFER_COUNT > 1
    /// TODO: Once the [root] signature issue has been solved, this should be
    /// the only version
    StructuredBuffer<ElementType> data[ArrayMax<1, kBufferCount>.value];
#else
    [root]
    StructuredBuffer<ElementType> data[1];
#endif

    __subscript(uint index)->ElementType
    {
        get {
            if (kBufferCount == 1)
                return data[0][index];
            uint bufferIndex = index >> kBufferIndexOffset;
            uint elementIndex = index & kElementIndexMask;
            return data[bufferIndex][elementIndex];
        }
    }
};

struct RWSplitVertexBuffer {
    typedef PackedStaticVertexData ElementType;
    static constexpr uint kBufferIndexBits = SCENE_VERTEX_BUFFER_INDEX_BITS;
    static constexpr uint kBufferIndexOffset = 32 - kBufferIndexBits;
    static constexpr uint kElementIndexMask = (1u << kBufferIndexOffset) - 1;
    static constexpr uint kBufferCount = SCENE_VERTEX_BUFFER_COUNT;

#if SCENE_VERTEX_BUFFER_COUNT > 1
    /// TODO: Once the [root] signature issue has been solved, this should be
    /// the only version
    RWStructuredBuffer<ElementType> data[ArrayMax<1, kBufferCount>.value];
#else
    [root]
    RWStructuredBuffer<ElementType> data[1];
#endif

    __subscript(uint index)->ElementType
    {
        get {
            if (kBufferCount == 1)
                return data[0][index];
            uint bufferIndex = index >> kBufferIndexOffset;
            uint elementIndex = index & kElementIndexMask;
            return data[bufferIndex][elementIndex];
        }

        set {
            if (kBufferCount == 1) {
                data[0][index] = newValue;
            }
            else {
                uint bufferIndex = index >> kBufferIndexOffset;
                uint elementIndex = index & kElementIndexMask;
                data[bufferIndex][elementIndex] = newValue;
            }
        }
    }
};

#endif  /// HOST_CODE

RUZINO_NAMESPACE_CLOSE_SCOPE
