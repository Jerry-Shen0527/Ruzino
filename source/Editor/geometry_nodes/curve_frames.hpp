#pragma once
#include <algorithm>
#include <cmath>
#include <glm/gtx/quaternion.hpp>

#include "GCore/Components/CurveComponent.h"

namespace Ruzino::sweep {
using glm::vec3;

struct Frame {
    vec3 p, tangent, right;
    float distance;
    vec3 up() const
    {
        return glm::cross(right, tangent);
    }
    vec3 local(vec3 v) const
    {
        return p + right * v.x + up() * v.y - tangent * v.z;
    }
};

struct Path {
    std::vector<Frame> frames;
    float length = 0;
    bool closed = false;
    Frame sample(float d) const
    {
        auto it = std::upper_bound(
            frames.begin(), frames.end(), d, [](float s, const Frame& f) {
                return s < f.distance;
            });
        if (it == frames.begin())
            return frames.front();
        if (it == frames.end() && !closed)
            return frames.back();
        const auto& a = *(it - 1);
        const auto& b = it == frames.end() ? frames.front() : *it;
        float f = (d - a.distance) /
                  ((it == frames.end() ? length : b.distance) - a.distance);
        auto t = glm::mix(a.tangent, b.tangent, f);
        t = glm::length(t) > 1e-6f ? glm::normalize(t) : a.tangent;
        auto r = glm::mix(a.right, b.right, f);
        r -= t * glm::dot(r, t);
        if (glm::length(r) < 1e-6f)
            r = glm::rotation(a.tangent, t) * a.right;
        return { glm::mix(a.p, b.p, f), t, glm::normalize(r), d };
    }
};

// Rotation-minimizing transport. Keep explicitly authored transverse axes
// when present, and distribute holonomy over closed, unpinned guides.
inline bool paths(const CurveComponent& curve, std::vector<Path>& paths)
{
    const auto points = curve.get_vertices();
    auto counts = curve.get_curve_counts();
    if (counts.empty())
        counts.push_back(static_cast<int>(points.size()));
    const auto hints = curve.get_curve_normals();
    size_t start = 0;
    for (int n : counts) {
        if (n < 2 || start + n > points.size())
            return false;
        auto& path = paths.emplace_back();
        path.closed = curve.get_periodic();
        auto& a = path.frames;
        for (size_t k = start; k < start + n; ++k) {
            const auto p = points[k];
            if (!std::isfinite(glm::dot(p, p)))
                return false;
            float step = a.empty() ? 0.f : glm::distance(p, a.back().p);
            if (!a.empty() && step < 1e-6f)
                continue;
            path.length += step;
            a.push_back(
                { p,
                  {},
                  hints.size() == points.size() ? hints[k] : vec3(0),
                  path.length });
        }
        start += n;
        if (path.closed && glm::distance(a.front().p, a.back().p) < 1e-6f)
            a.pop_back();
        const size_t m = a.size();
        if (m < (path.closed ? 3 : 2))
            return false;
        path.length =
            a.back().distance +
            (path.closed ? glm::distance(a.front().p, a.back().p) : 0.f);
        bool pinned = false;
        for (size_t k = 0; k < m; ++k) {
            auto& f = a[k];
            vec3 before = f.p - a[(k + m - 1) % m].p;
            vec3 after = a[(k + 1) % m].p - f.p;
            if (!path.closed && k == 0)
                before = after;
            if (!path.closed && k == m - 1)
                after = before;
            vec3 t = glm::normalize(before) + glm::normalize(after);
            f.tangent = glm::normalize(glm::length(t) > 1e-6f ? t : after);
            vec3 right = f.right - f.tangent * glm::dot(f.tangent, f.right);
            if (glm::length(right) > 1e-5f)
                pinned = true;
            else if (k)
                right =
                    glm::rotation(a[k - 1].tangent, f.tangent) * a[k - 1].right;
            else
                right = glm::cross(
                    f.tangent,
                    std::abs(f.tangent.y) < .98f ? vec3(0, 1, 0)
                                                 : vec3(0, 0, 1));
            f.right = glm::normalize(right);
        }
        if (path.closed && !pinned) {
            auto& first = a.front();
            auto returned =
                glm::rotation(a.back().tangent, first.tangent) * a.back().right;
            float angle = std::atan2(
                glm::dot(glm::cross(returned, first.right), first.tangent),
                glm::dot(returned, first.right));
            for (auto& f : a)
                f.right = glm::angleAxis(
                              angle * f.distance / path.length, f.tangent) *
                          f.right;
        }
    }
    return start == points.size();
}
}  // namespace Ruzino::sweep
