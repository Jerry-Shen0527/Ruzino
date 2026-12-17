
import Scene.SceneTypes;
import Scene.Scene;

[[vk::binding(0, 1)]]
ByteAddressBuffer t_BindlessBuffers[] : register(t0, space1);

StructuredBuffer<GeometryInstanceData> instanceDescBuffer;
StructuredBuffer<MeshDesc> meshDescBuffer;
StructuredBuffer<VolumeDesc> volumeDescBuffer;

// Load vertex without barrier - barrier should be called once before loading multiple vertices
StaticVertexData load_vertex(MeshDesc mesh_data, uint vertex_id, ByteAddressBuffer vertex_buffer)
{
    var vb_offset = mesh_data.vbOffset;
    var normal_offset = mesh_data.normalOffset;

    var id = vertex_id;
    if (mesh_data.ibOffset > 0) {
        vertex_id = vertex_buffer.Load(mesh_data.ibOffset + vertex_id * 4);
    }

    float3 pos = asfloat(vertex_buffer.Load3(3 * vertex_id * 4 + vb_offset));

    float3 normal;

    if (mesh_data.normalInterpolation == InterpolationType::FaceVarying) {
        normal = asfloat(vertex_buffer.Load3(3 * id * 4 + normal_offset));
    }
    else {
        normal =
            asfloat(vertex_buffer.Load3(3 * vertex_id * 4 + normal_offset));
    }

    if (normal_offset == 0)
        normal = float3(0, 1, 0);

    float4 tangent = float4(1, 0, 0, 1);
    if (mesh_data.tangentOffset != 0) {
        if (mesh_data.tangentInterpolation == InterpolationType::FaceVarying) {
            tangent = asfloat(
                vertex_buffer.Load4(4 * id * 4 + mesh_data.tangentOffset));
        }
        else {
            tangent = asfloat(vertex_buffer.Load4(
                4 * vertex_id * 4 + mesh_data.tangentOffset));
        }
    }
    else {
        // Generate a tangent perpendicular to the normal
        float3 normalized_normal = normalize(normal);
        float3 tangent_dir;

        // Choose a reference vector that is not parallel to the normal
        if (abs(normalized_normal.z) < 0.999) {
            // Normal is not primarily along Z-axis, use Z as reference
            tangent_dir = cross(normalized_normal, float3(0, 0, 1));
        }
        else {
            // Normal is primarily along Z-axis, use Y as reference
            tangent_dir = cross(normalized_normal, float3(0, 1, 0));
        }

        tangent = float4(normalize(tangent_dir), 1.0);
    }

    float2 texCrd;

    if (mesh_data.texCrdInterpolation == InterpolationType::FaceVarying) {
        texCrd =
            asfloat(vertex_buffer.Load2(2 * id * 4 + mesh_data.texCrdOffset));
    }
    else
        texCrd = asfloat(
            vertex_buffer.Load2(2 * vertex_id * 4 + mesh_data.texCrdOffset));

    uint subset_material_id = -1;
    if (mesh_data.subsetMatIdOffset != 0) {
        subset_material_id =
            vertex_buffer.Load(mesh_data.subsetMatIdOffset + id * 4);
    }

    StaticVertexData data =
        StaticVertexData(pos, normal, tangent, texCrd, 0, subset_material_id);
    return data;
}

// The SBT multiplier is zero for mesh rays. The geometry index is free
// to identify the 8x8 tile, independently of its instance and material.
uint sourceTriangle(MeshDesc mesh, uint localID)
{
    if ((mesh.flags & uint(MeshFlags::TerrainClusters)) == 0)
        return localID;
    uint tile = GeometryIndex();
    uint width = mesh.rtData;
    if (width == 0)
        return tile * 80 + localID; // adaptive mesh, contiguous triangle runs
    uint row = (tile / width) * 8 + localID / 16;
    return row * width * 16 + (tile % width) * 16 + localID % 16;
}

// Recover the envelope normal of the swept sphere, including the two
// spherical endcaps. Projecting onto the axis alone fails for tapered limbs.
VertexInfo sweptVertex(MeshDesc mesh, ByteAddressBuffer vb, uint segment)
{
    uint addr = mesh.rtData + segment * 32;
    float4 a = asfloat(vb.Load4(addr));
    float4 b = asfloat(vb.Load4(addr + 16));
    float3 p = ObjectRayOrigin() + ObjectRayDirection() * RayTCurrent();
    float3 d = b.xyz - a.xyz;
    float dr = b.w - a.w;
    float t = saturate((dot(p - a.xyz, d) + a.w * dr) /
                       max(1e-20, dot(d, d) - dr * dr));
    float3 n = p - (a.xyz + t * d);
    float3 normal = normalize(mul(n, (float3x3)WorldToObject3x4()));
    float3 tangent = mul((float3x3)ObjectToWorld3x4(), d);
    tangent -= dot(normal, tangent) * normal;
    if (dot(tangent, tangent) < 1e-16)
        tangent = cross(normal, abs(normal.y) < .95 ? float3(0,1,0) : float3(1,0,0));
    VertexInfo result = (VertexInfo)0;
    result.posW = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
    result.normalW = normal;
    result.faceNormalW = normal;
    result.tangentW = float4(normalize(tangent), 1);
    result.texC = float2(t, .5);
    result.curveRadius = lerp(a.w, b.w, t);
    result.subsetMaterialID = uint(-1);
    return result;
}

VertexInfo get_interpolated_vertex(
    uint instance_id,
    uint primitive_id,
    float2 baricentric2)
{
    GeometryInstanceData instance = instanceDescBuffer[instance_id];
    MeshDesc mesh = meshDescBuffer[instance.geometryID];

    // Single barrier before accessing non-uniform buffer resource
    DeviceMemoryBarrier();

    ByteAddressBuffer vertex_buffer =
        t_BindlessBuffers[NonUniformResourceIndex(mesh.bindlessIndex)];

    if ((mesh.flags & uint(MeshFlags::SweptSegments)) != 0)
        return sweptVertex(mesh, vertex_buffer, primitive_id);
    primitive_id = sourceTriangle(mesh, primitive_id);
    uint i0 = primitive_id * 3;
    uint i1 = primitive_id * 3 + 1;
    uint i2 = primitive_id * 3 + 2;

    StaticVertexData v[3];

    // Load all 3 vertices with shared buffer reference
    v[0] = load_vertex(mesh, i0, vertex_buffer);
    v[1] = load_vertex(mesh, i1, vertex_buffer);
    v[2] = load_vertex(mesh, i2, vertex_buffer);

    float4x4 worldMat = transpose(instance.transform);
    float3x3 worldInvTransposeMat = transpose(inverse(float3x3(worldMat)));

    float3 baricentric = float3(
        1.0 - baricentric2.x - baricentric2.y, baricentric2.x, baricentric2.y);
    var data = computeVertexData(
        v, worldMat, worldInvTransposeMat, false, baricentric);
    data.posW = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();

    data.subsetMaterialID = v[0].subset_material_id;
    return data;
}

// Simple version - load vertex without barrier
StaticVertexData load_vertex_simple(MeshDesc mesh_data, uint vertex_id, ByteAddressBuffer vertex_buffer)
{
    var id = vertex_id;
    if (mesh_data.ibOffset > 0) {
        vertex_id = vertex_buffer.Load(mesh_data.ibOffset + vertex_id * 4);
    }

    // float3 pos = asfloat(vertex_buffer.Load3(3 * vertex_id * 4 + vb_offset));
    float3 pos = float3(1, 1, 1);  // simple version set position to zero

    float3 normal = float3(0, 1, 0);

    float4 tangent = float4(1, 0, 0, 1);

    float2 texCrd;

    if (mesh_data.texCrdInterpolation == InterpolationType::FaceVarying) {
        texCrd =
            asfloat(vertex_buffer.Load2(2 * id * 4 + mesh_data.texCrdOffset));
    }
    else
        texCrd = asfloat(
            vertex_buffer.Load2(2 * vertex_id * 4 + mesh_data.texCrdOffset));

    StaticVertexData data =
        StaticVertexData(pos, normal, tangent, texCrd, 0, uint(-1));
    return data;
}

VertexInfo get_interpolated_vertex_simple(
    GeometryInstanceData instance,
    MeshDesc mesh,
    ByteAddressBuffer vertex_buffer,
    uint primitive_id,
    float2 baricentric2,
    uint subset_material_id)
{
    if ((mesh.flags & uint(MeshFlags::SweptSegments)) != 0)
        return sweptVertex(mesh, vertex_buffer, primitive_id);
    uint i0 = primitive_id * 3;
    uint i1 = primitive_id * 3 + 1;
    uint i2 = primitive_id * 3 + 2;

    StaticVertexData v[3];

    // Load all 3 vertices with shared buffer reference
    v[0] = load_vertex_simple(mesh, i0, vertex_buffer);
    v[1] = load_vertex_simple(mesh, i1, vertex_buffer);
    v[2] = load_vertex_simple(mesh, i2, vertex_buffer);

    float4x4 worldMat = transpose(instance.transform);
    float3x3 worldInvTransposeMat = transpose(inverse(float3x3(worldMat)));

    float3 baricentric = float3(
        1.0 - baricentric2.x - baricentric2.y, baricentric2.x, baricentric2.y);
    var data = computeVertexData(
        v, worldMat, worldInvTransposeMat, false, baricentric);

    data.posW = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();

    data.subsetMaterialID = subset_material_id;
    return data;
}
