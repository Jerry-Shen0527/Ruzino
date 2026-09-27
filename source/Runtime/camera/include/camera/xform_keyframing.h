#pragma once

// Pure-USD decomposed-transform authoring, shared by the camera lock system
// (Stage tick), the animation dope sheet and the Inspector key buttons. Keys
// are authored on the standard DECOMPOSED stack (xformOp:translate /
// xformOp:orient / xformOp:scale) so USD interpolates them correctly:
// translate/scale linearly, orient via quaternion slerp. Matrix-op samples
// element-lerp instead, which degenerates for rotations.
//
// This header is the low-level half of usdview_widget's animation_keys (the
// half with no Ruzino::Stage dependency); the Stage-aware helpers
// (InsertTransformKey, GetKeyedPrims, ...) live there and delegate here.

#include <pxr/base/gf/matrix4d.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usdGeom/xformOp.h>

#include <string>
#include <utility>

#include "camera/api.h"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera::xform {

// The standard decomposed op stack: translate (Vec3d) / orient (GfQuatf) /
// scale (Vec3f), authored in that order.
struct CAMERA_API DecomposedOps {
    pxr::UsdGeomXformOp translate;
    pxr::UsdGeomXformOp orient;
    pxr::UsdGeomXformOp scale;
    bool valid() const
    {
        return translate && orient && scale;
    }
};

// Bring an xformable to the standard decomposed stack. A legacy single
// xformOp:transform op (default value AND all time samples) is migrated to
// the three channels and its opinions stripped. Returns invalid ops for
// stacks the editor does not understand (anything else).
CAMERA_API DecomposedOps
EnsureDecomposedStack(const pxr::UsdGeomXformable& xformable);

// True when the stack can be authored through the decomposed helpers: no
// ops, a single matrix op, or the canonical translate/orient/scale triple.
CAMERA_API bool IsAuthorableStack(const pxr::UsdGeomXformable& xformable);

// Author a full local transform matrix at `time` (Default = static pose) on
// the decomposed stack, converting the prim first if needed. Falls back to
// appending a matrix op for unsupported stacks.
CAMERA_API bool AuthorLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    const pxr::GfMatrix4d& local,
    pxr::UsdTimeCode time);

// Composed local transform at `time` (works for any op stack).
CAMERA_API bool GetLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    pxr::GfMatrix4d* out,
    pxr::UsdTimeCode time);

// "xformOp:transform" -> "Transform", "primvars:foo" -> "Foo", else the name.
CAMERA_API std::string PrettyAttributeName(const pxr::TfToken& name);

}  // namespace camera::xform

RUZINO_NAMESPACE_CLOSE_SCOPE
