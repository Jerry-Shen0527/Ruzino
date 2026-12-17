//
// Hd_RUZINO_Volume implementation (the pimpl shell).
//
// Owns the shared rendering machinery (AABB/BLAS build, pool-handle allocation,
// TLAS instance writing) and delegates the type-specific behaviour to a
// VolumeImpl strategy. See volume.h for the architecture.
//
// Extracted from the old Hd_RUZINO_WetbrushVolume: the wetbrush-specific logic
// moved to volume_impl/grid_volume_impl.cpp, the cloud logic to
// volume_impl/cloud_volume_impl.cpp, and the duplicated AABB/BLAS block to
// volume_impl/volume_impl.cpp::buildSingleAabbBlas. What remains here is the
// type-agnostic orchestration.
#include "volume.h"

#include <spdlog/spdlog.h>

#include "../hydra2Ingest.h"
#include "../instancer.h"
#include "../renderParam.h"
#include "material/material.h"
#include "nvrhi/utils.h"
#include "pxr/imaging/hd/instancer.h"
#include "volume_impl/volume_impl.h"

RUZINO_NAMESPACE_OPEN_SCOPE
using namespace pxr;

Hd_RUZINO_Volume::Hd_RUZINO_Volume(const SdfPath& id) : HdVolume(id)
{
    auto device = RHI::get_device();
    copy_commandlist = device->createCommandList();
}

// Defined here (not = default in the header) so ~unique_ptr<VolumeImpl> sees a
// complete VolumeImpl type.
Hd_RUZINO_Volume::~Hd_RUZINO_Volume() = default;

HdDirtyBits Hd_RUZINO_Volume::GetInitialDirtyBitsMask() const
{
    int mask = HdChangeTracker::Clean | HdChangeTracker::InitRepr |
               HdChangeTracker::DirtyTransform |
               HdChangeTracker::DirtyVisibility |
               HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyInstancer |
               HdChangeTracker::DirtyMaterialId;
    return (HdDirtyBits)mask;
}

HdDirtyBits Hd_RUZINO_Volume::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void Hd_RUZINO_Volume::_InitRepr(
    const TfToken& reprToken,
    HdDirtyBits* dirtyBits)
{
}

void Hd_RUZINO_Volume::create_gpu_resources(Hd_RUZINO_RenderParam* render_param)
{
    auto device = RHI::get_device();
    if (!copy_commandlist)
        copy_commandlist = device->createCommandList();

    // A BLAS bakes the bounds at build time. Only rebuild on a resize,
    // independently of descriptor updates (e.g. animated cloud coverage).
    const GfVec3f bmin = impl_->boundsMin();
    const GfVec3f bmax = impl_->boundsMax();
    if (!BLAS || bmin != blas_min || bmax != blas_max) {
        buildSingleAabbBlas(
            device,
            bmin,
            bmax,
            aabbBuffer,
            BLAS,
            command_list,
            copy_commandlist,
            impl_->debugName());
        blas_min = bmin;
        blas_max = bmax;
    }

    // --- Shared: VolumeDesc pool entry. The shell fills boundsMin/boundsMax
    // (common to all volume types); the impl fills the type-specific fields.
    if (!volume_desc_buffer)
        volume_desc_buffer =
            render_param->InstanceCollection->volume_pool.allocate(1);

    VolumeDesc vd{};
    vd.boundsMin = float3(bmin[0], bmin[1], bmin[2]);
    vd.boundsMax = float3(bmax[0], bmax[1], bmax[2]);
    impl_->fillVolumeDesc(vd);
    volume_desc_buffer->write_data(&vd);
    auto& scene = *render_param->InstanceCollection;
    if (impl_->kind() != VolumeKind::GridVolume) {
        std::lock_guard lock(scene.cloud_mutex);
        if (IsVisible()) {
            scene.cloud_layers[GetId().GetString()] = {
                static_cast<uint32_t>(volume_desc_buffer->index()),
                vd,
                impl_->precipitation(),
                impl_->fog_optics()
            };
        }
        else {
            scene.cloud_layers.erase(GetId().GetString());
        }
    }
    if (impl_->kind() == VolumeKind::GridVolume) {
        // Runtime truth of the volume mapping (alignment hunt): what the
        // ray-march will actually use this frame.
        spdlog::info(
            "[wb-vol-desc] bounds=[{:.4f},{:.4f}]x[{:.4f},{:.4f}]x[{:.4f},"
            "{:.4f}] gridMin=({:.4f},{:.4f},{:.4f}) "
            "cell=({:.6f},{:.6f},{:.6f}) res=({},{},{})",
            vd.boundsMin.x,
            vd.boundsMax.x,
            vd.boundsMin.y,
            vd.boundsMax.y,
            vd.boundsMin.z,
            vd.boundsMax.z,
            vd.gridMin.x,
            vd.gridMin.y,
            vd.gridMin.z,
            vd.cellSize.x,
            vd.cellSize.y,
            vd.cellSize.z,
            vd.gridResX,
            vd.gridResY,
            vd.gridResZ);
        // GPU-side forensic: read the pool row BACK and dump its first raw
        // words. If the readback disagrees with `vd` above, the write path /
        // pool slotting is corrupt; if it agrees but slang's StructuredBuffer
        // layout differs from the C++ packing, the raw word dump shows which
        // bytes the shader would misread (C++ float3 is a 12-byte unaligned
        // struct, slang may align float3 to 16 in structured buffers).
        VolumeDesc back{};
        volume_desc_buffer->read_data(&back);
        spdlog::info(
            "[wb-vol-desc-gpu] sizeof(C++)={} slot_index={} readback: "
            "bindless={} res=({},{},{}) cell=({:.6f},{:.6f},{:.6f}) "
            "gridMin=({:.4f},{:.4f},"
            "{:.4f}) boundsMin=({:.4f},{:.4f},{:.4f}) boundsMax=({:.4f},{:.4f},"
            "{:.4f}) kind={}",
            sizeof(VolumeDesc),
            volume_desc_buffer->index(),
            back.bindlessIndex,
            back.gridResX,
            back.gridResY,
            back.gridResZ,
            back.cellSize.x,
            back.cellSize.y,
            back.cellSize.z,
            back.gridMin.x,
            back.gridMin.y,
            back.gridMin.z,
            back.boundsMin.x,
            back.boundsMin.y,
            back.boundsMin.z,
            back.boundsMax.x,
            back.boundsMax.y,
            back.boundsMax.z,
            back.volumeKind);
        uint32_t raw[10] = {};
        {
            // read_data has no length parameter (always reads the whole
            // slot), so read into a slot-sized scratch and keep the head.
            std::vector<uint32_t> slot_bytes(sizeof(VolumeDesc) / 4 + 1);
            volume_desc_buffer->read_data(slot_bytes.data());
            std::copy(slot_bytes.begin(), slot_bytes.begin() + 10, raw);
        }
        spdlog::info(
            "[wb-vol-desc-gpu] raw words[0..9]={:x} {:x} {:x} {:x} {:x} {:x} "
            "{:x} {:x} {:x} {:x}",
            raw[0],
            raw[1],
            raw[2],
            raw[3],
            raw[4],
            raw[5],
            raw[6],
            raw[7],
            raw[8],
            raw[9]);
    }

    _valid = true;
}

void Hd_RUZINO_Volume::updateTLAS(
    Hd_RUZINO_RenderParam* render_param,
    HdSceneDelegate* sceneDelegate,
    HdDirtyBits* dirtyBits)
{
    _UpdateInstancer(sceneDelegate, dirtyBits);
    const SdfPath& id = GetId();
    HdInstancer::_SyncInstancerAndParents(
        sceneDelegate->GetRenderIndex(), GetInstancerId());

    auto material_id = GetMaterialId();
    Hd_RUZINO_Material* material = nullptr;
    auto it = render_param->material_map->find(material_id);
    if (it != render_param->material_map->end() && it->second)
        material = it->second;

    // One slab instance (no instancer path for the canvas layer).
    auto& rt_instance_pool = render_param->InstanceCollection->rt_instance_pool;
    if (!rt_instanceBuffer || rt_instanceBuffer->count() != 1)
        rt_instanceBuffer = rt_instance_pool.allocate(1);
    if (!instanceBuffer || instanceBuffer->count() != 1)
        instanceBuffer =
            render_param->InstanceCollection->instance_pool.allocate(1);

    if (material)
        material->ensure_material_data_handle(render_param);

    GeometryInstanceData instance_data;
    instance_data.geometryID = volume_desc_buffer->index();
    instance_data.materialID = material ? material->GetMaterialLocation() : -1;
    memcpy(&instance_data.transform, transform.data(), sizeof(pxr::GfMatrix4f));
    // Stamp the type bits so the shader can recognise the volume instance
    // (flags top 3 bits encode GeometryType::Custom).
    instance_data.flags = static_cast<uint32_t>(GeometryType::Custom)
                          << GeometryInstanceData::kTypeOffset;
    instanceBuffer->write_data(&instance_data);

    nvrhi::rt::InstanceDesc rt_instance;
    rt_instance.blasDeviceAddress = BLAS->getDeviceAddress();
    // Bit 2 isolates clouds from surface and shadow queries. The fast
    // integrator traces this mask separately. Joint media use the slot list.
    const uint32_t mask = impl_->kind() == VolumeKind::GridVolume ? 1u : 4u;
    rt_instance.instanceMask = IsVisible() ? mask : 0;
    // Hit-group slot is the ONLY type-dependent field; read it from the impl.
    // (wetbrush=4 → VolumeClosestHit/VolumeShadowHit; cloud=6 → Cloud*.)
    rt_instance.instanceContributionToHitGroupIndex = impl_->hitGroupIndex();
    rt_instance.flags = nvrhi::rt::InstanceFlags::None;

    GfMatrix4f mat_transposed = transform.GetTranspose();
    memcpy(
        rt_instance.transform,
        mat_transposed.data(),
        sizeof(nvrhi::rt::AffineTransform));
    rt_instance.instanceID = instanceBuffer->index();

    rt_instanceBuffer->write_data(&rt_instance);

    // Alignment-hunt probe: which VolumeDesc row does this instance route to,
    // and what transform does the TLAS apply (a scale here would shrink the
    // BVH box — crop-only for our world-space slab march, but log it anyway).
    const uint32_t hit_group = rt_instance.instanceContributionToHitGroupIndex;
    spdlog::info(
        "[wb-vol-tlas] vol_desc_row={} transform_diag=({:.4f},{:.4f},{:.4f}) "
        "hit_group={}",
        instance_data.geometryID,
        transform[0][0],
        transform[1][1],
        transform[2][2],
        hit_group);

    render_param->InstanceCollection->set_require_rebuild_tlas();
}

void Hd_RUZINO_Volume::Sync(
    HdSceneDelegate* sceneDelegate,
    HdRenderParam* renderParam,
    HdDirtyBits* dirtyBits,
    const TfToken& reprToken)
{
    HD_TRACE_FUNCTION();
    HF_MALLOC_TAG_FUNCTION();

    const SdfPath& id = GetId();
    Hd_RUZINO_RenderParam* render_param =
        static_cast<Hd_RUZINO_RenderParam*>(renderParam);

    bool update_gpu_resources = false;
    bool descriptor_only = false;
    if (*dirtyBits & HdChangeTracker::DirtyVisibility) {
        bool visible;
        if (!Ruzino_Hydra2::ReadVisible(sceneDelegate, id, &visible))
            visible = sceneDelegate->GetVisible(id);
        _sharedData.visible = visible;
        // Republish or withdraw the preview layer even on a visibility-only
        // edit. Its existing BLAS and descriptor slot stay allocated.
        update_gpu_resources = impl_ && impl_->kind() != VolumeKind::GridVolume;
    }

    if (*dirtyBits & HdChangeTracker::DirtyTransform) {
        GfMatrix4d xform;
        if (Ruzino_Hydra2::ReadTransform(sceneDelegate, id, &xform)) {
            transform = GfMatrix4f(xform);
        }
        else {
            transform = GfMatrix4f(sceneDelegate->GetTransform(id));
        }
    }

    // Pull the type-specific primvars. First resolve/select the impl from the
    // `volumeType` primvar (cloud vs wetbrush), then let it parse its own
    // primvars. This replaces the old `if (is_cloud) { ... } else { ... }`
    // split — the shell no longer knows which type it is.
    if (*dirtyBits &
        (HdChangeTracker::DirtyPrimvar | HdChangeTracker::InitRepr)) {
        // Select or keep the impl based on volumeType. On a type switch the old
        // impl is released; cached primvars/registry versions survive when the
        // type is unchanged.
        const auto previous_kind =
            impl_ ? impl_->kind() : VolumeKind::GridVolume;
        VolumeImpl::resolve(sceneDelegate, id, impl_);
        if (previous_kind != VolumeKind::GridVolume &&
            impl_->kind() == VolumeKind::GridVolume) {
            auto& scene = *render_param->InstanceCollection;
            std::lock_guard lock(scene.cloud_mutex);
            scene.cloud_layers.erase(id.GetString());
        }
        update_gpu_resources =
            impl_->parsePrimvars(sceneDelegate, id, dirtyBits);
        // A cloud parameter edit leaves the instance, hit group and bounds
        // intact. Avoid writing the RT instance pool, which forces a TLAS
        // rebuild even if we skip set_require_rebuild_tlas().
        constexpr auto instance_changes =
            HdChangeTracker::InitRepr | HdChangeTracker::DirtyTransform |
            HdChangeTracker::DirtyInstancer | HdChangeTracker::DirtyMaterialId |
            HdChangeTracker::DirtyVisibility;
        descriptor_only = _valid && previous_kind != VolumeKind::GridVolume &&
                          impl_->kind() == previous_kind &&
                          !(*dirtyBits & instance_changes) &&
                          impl_->boundsMin() == blas_min &&
                          impl_->boundsMax() == blas_max;
    }

    if (*dirtyBits & HdChangeTracker::DirtyMaterialId) {
        SdfPath newMaterialId;
        if (Ruzino_Hydra2::ReadMaterialId(sceneDelegate, id, &newMaterialId)) {
            // served from the data-source path
        }
        else {
            newMaterialId = sceneDelegate->GetMaterialId(id);
        }
        if (GetMaterialId() != newMaterialId) {
            SetMaterialId(newMaterialId);
        }
    }

    // Build/refresh GPU resources when an impl asked for it. The impl builds
    // its own density/texture resource first (it may report the resources are
    // invalid — e.g. wetbrush with no registry buffer and no paint primvar — in
    // which case we skip the TLAS registration for this frame).
    if (update_gpu_resources && impl_) {
        bool density_ok = impl_->buildDensityResource(render_param);
        if (density_ok)
            create_gpu_resources(render_param);
        else
            _valid = false;
    }

    if (_valid && BLAS && !descriptor_only) {
        updateTLAS(render_param, sceneDelegate, dirtyBits);
    }
    render_param->InstanceCollection->mark_geometry_dirty();

    *dirtyBits = HdChangeTracker::Clean;
}

void Hd_RUZINO_Volume::Finalize(HdRenderParam* renderParam)
{
    Hd_RUZINO_RenderParam* render_param =
        static_cast<Hd_RUZINO_RenderParam*>(renderParam);

    {
        auto& scene = *render_param->InstanceCollection;
        std::lock_guard lock(scene.cloud_mutex);
        if (scene.cloud_layers.erase(GetId().GetString()))
            scene.mark_geometry_dirty();
    }
    if (instanceBuffer)
        instanceBuffer.reset();
    if (rt_instanceBuffer)
        rt_instanceBuffer.reset();
    if (volume_desc_buffer)
        volume_desc_buffer.reset();

    spdlog::info("Finalized Volume {}", GetId().GetText());
}

RUZINO_NAMESPACE_CLOSE_SCOPE
