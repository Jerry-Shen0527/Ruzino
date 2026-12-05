#pragma once

#include <string>

#include "api.h"
#include "pxr/base/gf/vec3f.h"
#include "pxr/usd/sdf/layer.h"
#include "pxr/usd/sdf/path.h"
#include "pxr/usd/usd/stage.h"
#include "pxr/usd/usd/timeCode.h"

RUZINO_NAMESPACE_OPEN_SCOPE

// Event emitted on Stage::events() whenever a HosekWilkieSky prim's
// sun-driving attributes change. Payload: pxr::SdfPath of the sky prim.
inline constexpr const char* HOSEK_SKY_SUN_EDITED = "hosek_sky_sun_edited";

// One-way sun linkage for the HosekWilkieSky rig: recompute the world-space
// sun direction from the sky prim's inputs:sunDirection (dome-local, +Y up)
// and its world transform, then point the first DistantLight CHILD of the
// sky prim so its local +Z axis points toward the sun and its emitted
// light travels along local -Z.
//
// `time` selects the evaluation time of inputs:sunDirection: Default keeps
// the historical static-rig behavior; passing the render time makes a
// KEYED sunDirection drive the child light through its animation (the
// value read falls back to the default for unkeyed attributes, so static
// rigs are unaffected either way).
//
// The child light's transform is authored as a single xformOp:transform
// matrix into `layer` (nullptr = the stage's session layer, i.e. the usual
// modifier-layer semantics persisted by the _modifiers.usda sidecar;
// scene-generation scripts pass the root layer instead). Nothing else on
// the light is touched. A rig without a DistantLight child is valid and
// returns true.
//
// Returns false with *err set when the stage/sky prim is missing or not a
// HosekWilkieSky.
STAGE_API bool sync_sun_light(
    const pxr::UsdStageRefPtr& stage,
    const pxr::SdfPath& sky_path,
    std::string* err = nullptr,
    const pxr::SdfLayerHandle& layer = nullptr,
    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default());

// World-space TOWARD-sun direction of a HosekWilkieSky prim (its dome-local
// inputs:sunDirection mapped through the prim's world transform, evaluated
// at `time`; unkeyed attributes read their default). Returns false when the
// prim is missing, of the wrong type, or the attribute is authored as a
// zero vector.
STAGE_API bool world_sun_direction(
    const pxr::UsdStageRefPtr& stage,
    const pxr::SdfPath& sky_path,
    pxr::GfVec3f& out_dir,
    std::string* err = nullptr,
    pxr::UsdTimeCode time = pxr::UsdTimeCode::Default());

RUZINO_NAMESPACE_CLOSE_SCOPE
