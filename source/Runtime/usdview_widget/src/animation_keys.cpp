#include "widgets/animation/animation_keys.h"

#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/nullPtr.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/propertySpec.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xformable.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>

#include "stage/stage.hpp"

RUZINO_NAMESPACE_OPEN_SCOPE

namespace animation_keys {

double GetTimeCodesPerSecond(Stage* stage)
{
    if (!stage || !stage->get_usd_stage())
        return 24.0;
    double tps = stage->get_usd_stage()->GetTimeCodesPerSecond();
    return tps > 0.0 ? tps : 24.0;
}

double SnapToFrame(Stage* stage, double time)
{
    double tps = GetTimeCodesPerSecond(stage);
    return std::round(time * tps) / tps;
}

std::pair<double, double> GetFrameRange(Stage* stage)
{
    double tps = GetTimeCodesPerSecond(stage);
    auto usd = stage ? stage->get_usd_stage() : nullptr;
    if (usd && usd->HasAuthoredTimeCodeRange()) {
        double start = usd->GetStartTimeCode();
        double end = usd->GetEndTimeCode();
        if (end > start)
            return { start * tps, end * tps };
    }
    // Historical viewport default: 0..10 seconds of playback.
    return { 0.0, 10.0 * tps };
}

void SetFrameRange(Stage* stage, double start_frame, double end_frame)
{
    if (!stage || !stage->get_usd_stage())
        return;
    double tps = GetTimeCodesPerSecond(stage);
    if (end_frame <= start_frame)
        end_frame = start_frame + 1.0;
    stage->get_usd_stage()->SetStartTimeCode(start_frame / tps);
    stage->get_usd_stage()->SetEndTimeCode(end_frame / tps);
}

// The decomposed-stack authoring internals — DecomposeMatrix, AuthorOnOps,
// StripAuthoredOpinions, IsCanonicalDecomposed, and the four public pure-USD
// helpers — live in camera/source/xform_keyframing.cpp now, shared with the
// camera lock system; the animation_keys header re-exports them inline.
// Write helpers below bump Stage::animation_revision so the dope sheet (and
// any other editor) can rebuild without window-event plumbing.

bool InsertTransformKey(
    Stage* stage,
    const pxr::SdfPath& prim_path,
    pxr::UsdTimeCode time)
{
    if (!stage || !stage->get_usd_stage())
        return false;

    auto prim = stage->get_usd_stage()->GetPrimAtPath(prim_path);
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
        return false;

    pxr::UsdGeomXformable xformable(prim);

    // Key the pose currently displayed at `time` (properly interpolated
    // between neighbors when already animated — an explicit key pins it),
    // authored on the decomposed channels so playback interpolates via
    // slerp instead of matrix element-lerp.
    pxr::GfMatrix4d local(1.0);
    GetLocalTransform(xformable, &local, time);
    if (AuthorLocalTransform(xformable, local, time)) {
        stage->notify_animation_keys_changed();
        return true;
    }
    return false;
}

bool DeleteTransformKeyAt(
    Stage* stage,
    const pxr::SdfPath& prim_path,
    pxr::UsdTimeCode time)
{
    if (!stage || !stage->get_usd_stage())
        return false;
    auto prim = stage->get_usd_stage()->GetPrimAtPath(prim_path);
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
        return false;

    pxr::UsdGeomXformable xformable(prim);
    bool resets = false;
    bool any = false;
    for (auto& op : xformable.GetOrderedXformOps(&resets))
        any = DeleteKeyAt(stage, op.GetAttr(), time) || any;
    if (any)
        stage->notify_animation_keys_changed();
    return any;
}

namespace {

    // The layer of the stage's local stack (session, root, sublayers) that owns
    // an authored sample at exactly `time` for `attr`.
    pxr::SdfAttributeSpecHandle
    FindOwningSpec(Stage* stage, const pxr::UsdAttribute& attr, double time)
    {
        for (auto& layer : stage->get_usd_stage()->GetLayerStack()) {
            auto spec = layer->GetAttributeAtPath(attr.GetPath());
            if (spec && spec->QueryTimeSample(time))
                return spec;
        }
        return {};
    }

    // Sample time nearest to `time`, within half a frame.
    bool NearestSampleTime(
        Stage* stage,
        const pxr::UsdAttribute& attr,
        double time,
        double* nearest)
    {
        std::vector<double> times;
        if (!attr.GetTimeSamples(&times) || times.empty())
            return false;
        double tolerance = 0.5 / GetTimeCodesPerSecond(stage);
        bool found = false;
        double best = 0.0;
        double best_dist = tolerance;
        for (double t : times) {
            double dist = std::fabs(t - time);
            if (dist <= best_dist) {
                best_dist = dist;
                best = t;
                found = true;
            }
        }
        if (!found)
            return false;
        *nearest = best;
        return true;
    }

}  // namespace

bool DeleteKeyAt(
    Stage* stage,
    const pxr::UsdAttribute& attr,
    pxr::UsdTimeCode time)
{
    if (!stage || !attr)
        return false;

    double nearest = 0.0;
    if (!NearestSampleTime(stage, attr, time.GetValue(), &nearest))
        return false;

    auto spec = FindOwningSpec(stage, attr, nearest);
    if (!spec)
        return false;
    spec->EraseTimeSample(nearest);
    stage->notify_animation_keys_changed();
    return true;
}

bool MoveKey(
    Stage* stage,
    const pxr::UsdAttribute& attr,
    double old_time,
    double new_time)
{
    if (!stage || !attr)
        return false;

    double nearest = 0.0;
    if (!NearestSampleTime(stage, attr, old_time, &nearest))
        return false;

    pxr::VtValue value;
    if (!attr.Get(&value, pxr::UsdTimeCode(nearest)))
        return false;

    auto spec = FindOwningSpec(stage, attr, nearest);
    if (!spec)
        return false;
    new_time = SnapToFrame(stage, new_time);
    spec->SetTimeSample(new_time, value);
    if (new_time != nearest)
        spec->EraseTimeSample(nearest);
    stage->notify_animation_keys_changed();
    return true;
}

std::vector<KeyedPrim> GetKeyedPrims(Stage* stage)
{
    std::vector<KeyedPrim> out;
    if (!stage || !stage->get_usd_stage())
        return out;

    for (auto prim : stage->get_usd_stage()->TraverseAll()) {
        KeyedPrim keyed;
        keyed.path = prim.GetPath();
        keyed.name = prim.GetName();

        std::set<double> summary;
        for (auto& attr : prim.GetAttributes()) {
            if (attr.GetNumTimeSamples() == 0)
                continue;
            KeyedAttribute channel;
            channel.attribute = attr;
            channel.display_name = PrettyAttributeName(attr.GetName());
            attr.GetTimeSamples(&channel.times);
            summary.insert(channel.times.begin(), channel.times.end());
            keyed.attributes.push_back(std::move(channel));
        }

        if (!keyed.attributes.empty()) {
            keyed.summary_times.assign(summary.begin(), summary.end());
            out.push_back(std::move(keyed));
        }
    }
    return out;
}

bool PrimHasTransformKeys(Stage* stage, const pxr::SdfPath& path)
{
    if (!stage || !stage->get_usd_stage())
        return false;
    auto prim = stage->get_usd_stage()->GetPrimAtPath(path);
    if (!prim)
        return false;
    pxr::UsdGeomXformable xformable(prim);
    bool resets = false;
    for (auto& op : xformable.GetOrderedXformOps(&resets)) {
        if (op.GetAttr().GetNumTimeSamples() > 0)
            return true;
    }
    return false;
}

}  // namespace animation_keys

RUZINO_NAMESPACE_CLOSE_SCOPE
