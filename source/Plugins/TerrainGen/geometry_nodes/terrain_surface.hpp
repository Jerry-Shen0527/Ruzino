#pragma once
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "GCore/Components/MeshComponent.h"

// Y-up, single valued surfaces. A sparse set of query locations can sample
// the rendered triangles directly without rebuilding a uniform heightfield.
namespace Ruzino::terrain {
struct Sample {
    glm::ivec3 ids;
    glm::vec3 bary;
    glm::vec3 normal;
    float y;

    float interpolate(const std::vector<float>& q) const
    {
        return glm::dot(bary, glm::vec3(q[ids.x], q[ids.y], q[ids.z]));
    }
};

inline glm::vec2 xz(glm::vec3 p)
{
    return { p.x, p.z };
}
inline float det(glm::vec2 a, glm::vec2 b)
{
    return a.x * b.y - a.y * b.x;
}

class Surface {
    const std::vector<glm::vec3>& v;
    std::vector<std::vector<glm::ivec3>> bins;
    int n;
    glm::ivec2 bin(glm::vec2 p) const
    {
        return glm::ivec2(
            glm::clamp((p - lo) / (hi - lo) * float(n), 0.f, float(n - 1)));
    }

   public:
    glm::vec2 lo, hi;
    explicit Surface(const MeshComponent& m) : v(m.get_vertices())
    {
        if (v.empty())
            throw std::invalid_argument("Empty surface");
        lo = hi = xz(v[0]);
        for (auto p : v) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) ||
                !std::isfinite(p.z))
                throw std::invalid_argument("Non-finite vertex");
            lo = glm::min(lo, xz(p));
            hi = glm::max(hi, xz(p));
        }
        if (hi.x <= lo.x || hi.y <= lo.y)
            throw std::invalid_argument("Expected a surface in XZ");
        auto faces = m.get_face_vertex_counts();
        auto idx = m.get_face_vertex_indices();
        n = std::clamp(int(std::sqrt(double(faces.size()) / 6)), 1, 512);
        bins.resize(n * n);
        size_t pos = 0, refs = 0;
        for (int count : faces) {
            if ((count != 3 && count != 4) || pos + count > idx.size())
                throw std::invalid_argument("Expected triangles or quads");
            for (int k = 1; k < count - 1; ++k) {
                glm::ivec3 t(idx[pos], idx[pos + k], idx[pos + k + 1]);
                for (int j = 0; j < 3; ++j)
                    if (unsigned(t[j]) >= v.size())
                        throw std::invalid_argument("Invalid face index");
                auto a = bin(xz(v[t.x])), b = bin(xz(v[t.y])),
                     c = bin(xz(v[t.z]));
                auto l = glm::min(a, glm::min(b, c)),
                     h = glm::max(a, glm::max(b, c));
                refs += size_t(h.x - l.x + 1) * (h.y - l.y + 1);
                if (refs > 32000000)
                    throw std::invalid_argument("Too many overlapping faces");
                for (int z = l.y; z <= h.y; ++z)
                    for (int x = l.x; x <= h.x; ++x)
                        bins[z * n + x].push_back(t);
            }
            pos += count;
        }
        if (pos != idx.size() || !refs)
            throw std::invalid_argument("Invalid surface topology");
    }

    bool sample(glm::vec2 p, Sample& result) const
    {
        if (p.x < lo.x || p.y < lo.y || p.x > hi.x || p.y > hi.y)
            return false;
        auto ij = bin(p);
        bool found = false;
        for (auto ids : bins[ij.x + n * ij.y]) {
            const auto a = v[ids.x], b = v[ids.y], c = v[ids.z];
            auto u = xz(b - a), w = xz(c - a), d = p - xz(a);
            float area = det(u, w);
            if (std::abs(area) < 1e-12f)
                continue;
            float s = det(d, w) / area, t = det(u, d) / area;
            if (s < -1e-5f || t < -1e-5f || s + t > 1.00001f)
                continue;
            float y = a.y + s * (b.y - a.y) + t * (c.y - a.y);
            if (found && result.y >= y)
                continue;
            auto normal = glm::normalize(glm::cross(b - a, c - a));
            result = {
                ids, { 1.f - s - t, s, t }, normal.y < 0 ? -normal : normal, y
            };
            found = true;
        }
        return found;
    }
};
}  // namespace Ruzino::terrain
