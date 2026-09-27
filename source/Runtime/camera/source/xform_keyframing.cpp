#include "camera/xform_keyframing.h"

#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usdGeom/xformable.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <vector>

RUZINO_NAMESPACE_OPEN_SCOPE

namespace camera::xform {

namespace {

    // Decompose a local transform into translate / orient (quaternion) /
    // scale. Editor transforms are rigid or rigid+scale without shear, so
    // stripping the scale off the basis rows leaves a clean rotation.
    void DecomposeMatrix(
        const pxr::GfMatrix4d& local,
        pxr::GfVec3d* translate,
        pxr::GfQuatf* orient,
        pxr::GfVec3d* scale)
    {
        *translate = local.ExtractTranslation();

        double sx =
            pxr::GfVec3d(local[0][0], local[0][1], local[0][2]).GetLength();
        double sy =
            pxr::GfVec3d(local[1][0], local[1][1], local[1][2]).GetLength();
        double sz =
            pxr::GfVec3d(local[2][0], local[2][1], local[2][2]).GetLength();
        *scale = pxr::GfVec3d(sx, sy, sz);

        pxr::GfMatrix4d rotation = local;
        for (int i = 0; i < 3; ++i) {
            double s = (*scale)[i];
            if (s < 1e-9)
                continue;
            for (int j = 0; j < 3; ++j)
                rotation[i][j] = local[i][j] / s;
        }
        *orient = pxr::GfQuatf(rotation.ExtractRotationQuat());
    }

    // Author the decomposed values, converting to the precision each op
    // actually carries (Add*Op builds double3/quatf/float3, but an imported
    // canonical stack may be float3/quatd/...). USD rejects a mismatched
    // value type with a coding error and a failed Set, so the result must
    // propagate — otherwise callers report success on a prim that was never
    // written.
    bool AuthorOnOps(
        const DecomposedOps& ops,
        const pxr::GfMatrix4d& local,
        pxr::UsdTimeCode time)
    {
        pxr::GfVec3d translate;
        pxr::GfQuatf orient;
        pxr::GfVec3d scale;
        DecomposeMatrix(local, &translate, &orient, &scale);

        auto set_vec3 = [time](
                            const pxr::UsdGeomXformOp& op,
                            const pxr::GfVec3d& v) {
            if (op.GetAttr().GetTypeName() == pxr::SdfValueTypeNames->Double3)
                return op.Set(v, time);
            if (op.GetAttr().GetTypeName() == pxr::SdfValueTypeNames->Float3)
                return op.Set(pxr::GfVec3f(v), time);
            return false;
        };
        auto set_orient = [time](
                              const pxr::UsdGeomXformOp& op,
                              const pxr::GfQuatf& q) {
            const auto& tn = op.GetAttr().GetTypeName();
            if (tn == pxr::SdfValueTypeNames->Quatf)
                return op.Set(q, time);
            if (tn == pxr::SdfValueTypeNames->Quatd)
                return op.Set(
                    pxr::GfQuatd(q.GetReal(), pxr::GfVec3d(q.GetImaginary())),
                    time);
            return false;
        };

        bool ok = true;
        ok = set_vec3(ops.translate, translate) && ok;
        ok = set_orient(ops.orient, orient) && ok;
        ok = set_vec3(ops.scale, scale) && ok;
        return ok;
    }

    // Remove every opinion (samples + default) of `attr` from the local
    // layer stack so a migrated-away matrix op stops composing and stops
    // showing up as an animated channel in the dope sheet.
    void StripAuthoredOpinions(
        const pxr::UsdStageRefPtr& usd,
        const pxr::UsdAttribute& attr)
    {
        for (auto& layer : usd->GetLayerStack()) {
            auto spec = layer->GetAttributeAtPath(attr.GetPath());
            if (!spec)
                continue;
            auto times = spec->ListTimeSamples();
            for (double t : times)
                spec->EraseTimeSample(t);
            if (spec->HasDefaultValue())
                spec->ClearDefaultValue();
        }
    }

    bool IsCanonicalDecomposed(const std::vector<pxr::UsdGeomXformOp>& ops)
    {
        return ops.size() == 3 &&
               ops[0].GetOpType() == pxr::UsdGeomXformOp::TypeTranslate &&
               ops[1].GetOpType() == pxr::UsdGeomXformOp::TypeOrient &&
               ops[2].GetOpType() == pxr::UsdGeomXformOp::TypeScale;
    }

}  // namespace

DecomposedOps EnsureDecomposedStack(const pxr::UsdGeomXformable& xformable)
{
    auto prim = xformable.GetPrim();
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
        return {};

    bool reset = false;
    auto ops = xformable.GetOrderedXformOps(&reset);

    auto build = [&]() {
        DecomposedOps out;
        out.translate = xformable.AddTranslateOp();
        out.orient = xformable.AddOrientOp();
        out.scale = xformable.AddScaleOp();
        xformable.SetXformOpOrder(
            { out.translate, out.orient, out.scale }, reset);
        return out;
    };

    if (ops.empty())
        return build();

    if (IsCanonicalDecomposed(ops))
        return { ops[0], ops[1], ops[2] };

    if (ops.size() == 1 &&
        ops[0].GetOpType() == pxr::UsdGeomXformOp::TypeTransform) {
        // Legacy matrix op: migrate its default and every time sample to
        // the decomposed channels, then strip its opinions. Migration must
        // run after SetXformOpOrder (inside build) removes it from the
        // order, but the attribute keeps resolving so the values survive to
        // be copied over.
        auto matrixOp = ops[0];
        auto matrixAttr = matrixOp.GetAttr();

        std::vector<double> times;
        matrixAttr.GetTimeSamples(&times);

        DecomposedOps out = build();

        pxr::GfMatrix4d local(1.0);
        if (matrixAttr.Get(&local, pxr::UsdTimeCode::Default()))
            AuthorOnOps(out, local, pxr::UsdTimeCode::Default());
        for (double t : times) {
            if (matrixOp.Get(&local, pxr::UsdTimeCode(t)))
                AuthorOnOps(out, local, pxr::UsdTimeCode(t));
        }

        StripAuthoredOpinions(prim.GetStage(), matrixAttr);
        return out;
    }

    // Anything else (hand-authored rotate stacks, pivots, inverses...) is
    // not something the editor can decompose safely.
    return {};
}

bool IsAuthorableStack(const pxr::UsdGeomXformable& xformable)
{
    auto prim = xformable.GetPrim();
    if (!prim || !prim.IsA<pxr::UsdGeomXformable>())
        return false;
    bool reset = false;
    auto ops = xformable.GetOrderedXformOps(&reset);
    return ops.empty() ||
           (ops.size() == 1 &&
            ops[0].GetOpType() == pxr::UsdGeomXformOp::TypeTransform) ||
           IsCanonicalDecomposed(ops);
}

bool AuthorLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    const pxr::GfMatrix4d& local,
    pxr::UsdTimeCode time)
{
    auto ops = EnsureDecomposedStack(xformable);
    if (!ops.valid()) {
        // Exotic stack (hand-authored rotate stacks, pivots, inverses...):
        // appending a matrix op would compose the existing stack on top of
        // the new value and double the transform. Refuse — callers surface
        // the failure (IsAuthorableStack lets UI pre-check).
        return false;
    }
    return AuthorOnOps(ops, local, time);
}

bool GetLocalTransform(
    const pxr::UsdGeomXformable& xformable,
    pxr::GfMatrix4d* out,
    pxr::UsdTimeCode time)
{
    if (!out)
        return false;
    *out = pxr::GfMatrix4d(1.0);
    bool reset = false;
    return xformable.GetLocalTransformation(out, &reset, time);
}

std::string PrettyAttributeName(const pxr::TfToken& name)
{
    std::string n = name.GetString();
    std::string prefix = "xformOp:";
    if (n.rfind(prefix, 0) == 0) {
        n = n.substr(prefix.size());
    }
    else {
        auto colon = n.rfind(':');
        if (colon != std::string::npos)
            n = n.substr(colon + 1);
    }
    if (!n.empty())
        n[0] =
            static_cast<char>(std::toupper(static_cast<unsigned char>(n[0])));
    return n;
}

}  // namespace camera::xform

RUZINO_NAMESPACE_CLOSE_SCOPE
