// The up-axis protocol, in one place.
//
// WHO IS UP: the stage's upAxis metadata is the single source of truth
// (the "environment" decides per scene — Ruzino.exe authors Z on every new
// stage, imported scenes may carry either). The renderer's shaders use a
// canonical +Y-up convention (sky domes, HosekSkyEval, the fog composite,
// the offline demo scripts are all written that way). This header owns the
// rotation that reconciles the two.
//
// The dome-light contract: a DomeLight's LOCAL frame is the Y-up frame of
// its documented convention (inputs:sunDirection is authored there; the
// sky callables evaluate there). Because the prim transform handed to the
// renderer is authored in STAGE space, a dome at identity in a Z-up stage
// would evaluate the sky in a Z-up frame and the zenith would land on a
// horizontal axis ("up on its side"). Sync therefore right-multiplies the
// prim transform by this rotation so the frame the shader sees is always
// Y-up, whatever the stage declares.
//
// Row-vector convention throughout (v' = v * M, same as TransformDir and
// the shaders' mul(float4(dir, 0), transMat)): for upAxis == Z the matrix
// maps +Z -> +Y, i.e. directions expressed in stage space come out in the
// Y-up dome-local frame.
//
// The stage-side twin of this function lives in
// source/Runtime/stage/source/hosek_sky.cpp (world_sun_direction needs the
// inverse rotation and the stage module cannot include renderer headers —
// no shared library exists between them). Keep the two in sync; the
// rig-shadow + zenith-orientation tests in
// source/Runtime/renderer/tests/test_hosek_sky_rig_render.py fail if they
// drift apart.
#pragma once

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/token.h>

namespace ruzino {

/// Rotation mapping stage-space directions into the canonical Y-up
/// dome-local frame for the given stage up-axis token. Identity for "Y"
/// (and for anything unrecognized — USD's own fallback is Y-up).
inline pxr::GfMatrix4d stage_to_yup_rotation(const pxr::TfToken& up_axis)
{
    if (up_axis == pxr::TfToken("Z")) {
        // Row-vector +Z -> +Y (verified by test_sky_zenith_follows_stage_up_axis).
        return pxr::GfMatrix4d(1.0).SetRotate(
            pxr::GfRotation(pxr::GfVec3d::XAxis(), -90.0));
    }
    return pxr::GfMatrix4d(1.0);
}

}  // namespace ruzino
