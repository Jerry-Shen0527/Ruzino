#pragma once

// Keyframe helpers shared by the Animation dope-sheet panel and the
// Inspector's key buttons. USD time samples ARE the keyframe storage. Keys
// are authored on the standard DECOMPOSED stack (xformOp:translate /
// xformOp:orient / xformOp:scale) so USD interpolates them correctly:
// translate/scale linearly, orient via quaternion slerp. Matrix-op samples
// element-lerp instead, which degenerates for rotations. Delete/move
// operate through SdfAttributeSpec because UsdAttribute in this USD version
// exposes no erase/rewrite API.
//
// The pure-USD authoring half (no Ruzino::Stage dependency) lives in
// camera/xform_keyframing.h — shared with the camera lock system — and the
// same-name helpers below delegate there.

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/xformOp.h>

#include <string>
#include <utility>
#include <vector>

#include "camera/xform_keyframing.h"
#include "widgets/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE

class Stage;

namespace animation_keys {

// One keyed attribute = one channel row in the dope sheet.
struct USDVIEW_WIDGET_API KeyedAttribute {
    pxr::UsdAttribute attribute;
    std::string display_name;   // "Transform" for xformOp:transform
    std::vector<double> times;  // authored time samples, ascending
};

// One prim = one summary row (union of all keys) + one row per attribute.
struct USDVIEW_WIDGET_API KeyedPrim {
    pxr::SdfPath path;
    std::string name;
    std::vector<KeyedAttribute> attributes;
    std::vector<double> summary_times;  // sorted union of attribute times
};

// The standard decomposed op stack (see camera/xform_keyframing.h).
using DecomposedOps = camera::xform::DecomposedOps;

// Time codes per second used for frame<->time conversion. The stage's
// authored value, or 24 when unset (SdfLayer's default).
USDVIEW_WIDGET_API double GetTimeCodesPerSecond(Stage* stage);

// Snap a time code to the nearest frame boundary.
USDVIEW_WIDGET_API double SnapToFrame(Stage* stage, double time);

// Frame range for the dope sheet ruler: the stage's authored
// startTimeCode/endTimeCode when present, otherwise 0..10s expressed in
// frames (the historical default of the viewport slider).
USDVIEW_WIDGET_API std::pair<double, double> GetFrameRange(Stage* stage);

// Author the frame range as stage metadata (startTimeCode/endTimeCode).
USDVIEW_WIDGET_API void
SetFrameRange(Stage* stage, double start_frame, double end_frame);

// Pure-USD helpers delegated to camera::xform (shared with the camera lock
// system): EnsureDecomposedStack / IsAuthorableStack / AuthorLocalTransform
// / GetLocalTransform / PrettyAttributeName are re-exported inline here so
// existing callers keep compiling unchanged.
inline DecomposedOps EnsureDecomposedStack(
    const pxr::UsdGeomXformable& xformable)
{
    return camera::xform::EnsureDecomposedStack(xformable);
}
inline bool IsAuthorableStack(const pxr::UsdGeomXformable& xformable)
{
    return camera::xform::IsAuthorableStack(xformable);
}
inline bool AuthorLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    const pxr::GfMatrix4d& local,
    pxr::UsdTimeCode time)
{
    return camera::xform::AuthorLocalTransform(xformable, local, time);
}
inline bool GetLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    pxr::GfMatrix4d* out,
    pxr::UsdTimeCode time)
{
    return camera::xform::GetLocalTransform(xformable, out, time);
}
inline std::string PrettyAttributeName(const pxr::TfToken& name)
{
    return camera::xform::PrettyAttributeName(name);
}

// Write the prim's currently displayed local transform as a time sample at
// `time` (decomposed channels, converting legacy matrix ops in the
// process). Bumps the stage's animation revision.
USDVIEW_WIDGET_API bool InsertTransformKey(
    Stage* stage,
    const pxr::SdfPath& prim_path,
    pxr::UsdTimeCode time);

// Delete the transform key(s) nearest to `time` (within half a frame) on
// every ordered xform op of the prim (decomposed stacks key three
// channels). Returns true when at least one sample was deleted.
USDVIEW_WIDGET_API bool DeleteTransformKeyAt(
    Stage* stage,
    const pxr::SdfPath& prim_path,
    pxr::UsdTimeCode time);

// Delete the authored sample nearest to `time` (within half a frame) on
// `attr`, in whichever layer of the stage's local stack owns it.
USDVIEW_WIDGET_API bool
DeleteKeyAt(Stage* stage, const pxr::UsdAttribute& attr, pxr::UsdTimeCode time);

// Move the sample at old_time to new_time (carrying its value; overwrites a
// sample already at new_time). Samples living in any layer of the local
// stack are handled.
USDVIEW_WIDGET_API bool MoveKey(
    Stage* stage,
    const pxr::UsdAttribute& attr,
    double old_time,
    double new_time);

// All prims under the pseudo-root with at least one authored time sample.
USDVIEW_WIDGET_API std::vector<KeyedPrim> GetKeyedPrims(Stage* stage);

// Does the prim's xform carry any time samples (is its transform animated)?
USDVIEW_WIDGET_API bool PrimHasTransformKeys(
    Stage* stage,
    const pxr::SdfPath& path);

}  // namespace animation_keys

RUZINO_NAMESPACE_CLOSE_SCOPE
