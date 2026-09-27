// legolize: convert a mesh into a buildable LEGO brick layout.
//
// Faithful reproduction of Testuz, Schwartzburg & Pauly, "Automatic
// Generation of Constructable Brick Sculptures" (Eurographics Short
// Papers, 2013): every step is pure geometry / graph algorithms, no
// physics, no learning.
//
//   1. Voxelize the input mesh into a grid of 1x1 bricks (vertical
//      ray-parity per column; XZ spacing s, Y spacing 1.2*s so a brick
//      footprint 8mm x 8mm x 9.6mm tall reconstructs the shape).
//   2. Pre-hollow: drop voxels farther than "Shell Thickness" (26-conn
//      Chebyshev distance) from the surface. Paper default 2.
//   3. Randomized greedy merge: bricks merge into the largest legal
//      brick, preferring the merge that creates the most connections
//      (distinct bricks overlapped on adjacent layers), until maximal.
//   4. Graph repair: bricks = vertices, connections = edges. Weak
//      points are (a) >1 connected component, (b) weak articulation
//      points — one brick sole link between two subgraphs of >=2
//      bricks. Repair splits the trouble interface into 1x1 bricks and
//      re-merges with a random cost, iterating until the weakness
//      counts stop decreasing.
//   5. Post-hollow: remove interior bricks whose removal adds no
//      component and no weak point (~20% fewer bricks).
//
// Output is one merged box mesh (24 verts / brick, no studs yet) whose
// per-vertex scalar quantities carry the layout data downstream nodes
// or tests need: brick_id, brick_type (0..10 into the legal set),
// layer, component_id, weak_joint. "Color By" bakes one of those into
// displayColor for immediate visual inspection (0 = brick type,
// 1 = connected component, 2 = weakness: red = weak articulation
// point, orange = disconnected from the main component).

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

#include "GCore/Components/InstancerComponent.h"
#include "GCore/Components/MeshComponent.h"
#include "GCore/GOP.h"
#include "geom_node_base.h"
#include "spdlog/spdlog.h"

NODE_DEF_OPEN_SCOPE

namespace {

// ---------------------------------------------------------------------------
// Voxel grid
// ---------------------------------------------------------------------------

struct VoxelGrid {
    int nx = 0, ny = 0, nz = 0;
    float sx = 1.0f, sy = 1.0f, sz = 1.0f;  // world size of one cell
    glm::vec3 origin{ 0.0f };               // min corner of cell (0,0,0)
    std::vector<uint8_t> occ;               // (y * nz + z) * nx + x

    inline bool inside(int x, int y, int z) const
    {
        return x >= 0 && x < nx && y >= 0 && y < ny && z >= 0 && z < nz;
    }
    inline bool occupied(int x, int y, int z) const
    {
        return occ[(size_t(y) * nz + z) * nx + x] != 0;
    }
    inline void set(int x, int y, int z, bool v)
    {
        occ[(size_t(y) * nz + z) * nx + x] = v ? 1 : 0;
    }
};

// Vertical ray-parity voxelization. Every (x,z) column casts one +Y ray
// through the mesh; sorted hit pairs span the inside. Near-duplicate
// hits (shared edges) are deduplicated; an unpaired trailing hit from a
// non-watertight mesh is dropped with a warning.
VoxelGrid voxelize_mesh(
    const std::vector<glm::vec3>& vertices,
    const std::vector<int>& faceVertexCounts,
    const std::vector<int>& faceVertexIndices,
    int resolution,
    int shell_thickness)
{
    glm::vec3 bmin(FLT_MAX), bmax(-FLT_MAX);
    for (const auto& v : vertices) {
        bmin = glm::min(bmin, v);
        bmax = glm::max(bmax, v);
    }
    const glm::vec3 extent = bmax - bmin;

    VoxelGrid g;
    // Brick stud footprint is square; brick height is 1.2x the stud
    // pitch (8mm x 8mm x 9.6mm), so Y cells are taller.
    g.sx = g.sz = std::max(extent.x, extent.z) / static_cast<float>(resolution);
    g.sy = 1.2f * g.sx;
    g.nx = std::max(1, int(std::ceil(extent.x / g.sx - 1e-6f)));
    g.nz = std::max(1, int(std::ceil(extent.z / g.sz - 1e-6f)));
    g.ny = std::max(1, int(std::ceil(extent.y / g.sy - 1e-6f)));
    g.origin = bmin;
    g.occ.assign(size_t(g.nx) * g.ny * g.nz, 0);

    // Triangle list with XZ bbox, bucketed by column for speed.
    struct Tri {
        glm::vec3 v0, e1, e2;
        int x0, x1, z0, z1;
    };
    std::vector<Tri> tris;
    tris.reserve(faceVertexIndices.size() / 3);
    {
        size_t idx = 0;
        for (int cnt : faceVertexCounts) {
            if (cnt < 3 || idx + cnt > faceVertexIndices.size()) {
                idx += cnt;
                continue;
            }
            // Triangulate the face as a fan (works for convex polys).
            const size_t base = idx;
            for (int k = 1; k + 1 < cnt; ++k) {
                const glm::vec3& a = vertices[faceVertexIndices[base]];
                const glm::vec3& b = vertices[faceVertexIndices[base + k]];
                const glm::vec3& c = vertices[faceVertexIndices[base + k + 1]];
                glm::vec3 tmin = glm::min(a, glm::min(b, c));
                glm::vec3 tmax = glm::max(a, glm::max(b, c));
                Tri t;
                t.v0 = a;
                t.e1 = b - a;
                t.e2 = c - a;
                t.x0 =
                    std::max(0, int(std::floor((tmin.x - g.origin.x) / g.sx)));
                t.x1 = std::min(
                    g.nx - 1, int(std::floor((tmax.x - g.origin.x) / g.sx)));
                t.z0 =
                    std::max(0, int(std::floor((tmin.z - g.origin.z) / g.sz)));
                t.z1 = std::min(
                    g.nz - 1, int(std::floor((tmax.z - g.origin.z) / g.sz)));
                if (t.x0 <= t.x1 && t.z0 <= t.z1)
                    tris.push_back(t);
            }
            idx += cnt;
        }
    }

    const float y_eps = extent.y * 1e-5f + 1e-6f;
    int odd_columns = 0;
    std::vector<float> hits;
    for (int iz = 0; iz < g.nz; ++iz) {
        for (int ix = 0; ix < g.nx; ++ix) {
            hits.clear();
            const float cx = g.origin.x + (ix + 0.5f) * g.sx;
            const float cz = g.origin.z + (iz + 0.5f) * g.sz;
            for (const Tri& t : tris) {
                if (ix < t.x0 || ix > t.x1 || iz < t.z0 || iz > t.z1)
                    continue;
                // Moller-Trumbore for ray (cx, -, cz), dir (0,1,0):
                // solve v0 + u*e1 + v*e2 = (cx, t, cz), i.e. the 2x2
                // system on XZ:  e1.x*u + e2.x*v = bx ; e1.z*u + e2.z*v = bz
                const float det = t.e1.x * t.e2.z - t.e1.z * t.e2.x;
                if (std::fabs(det) < 1e-12f)
                    continue;
                const float bx = cx - t.v0.x;
                const float bz = cz - t.v0.z;
                const float u = (bx * t.e2.z - t.e2.x * bz) / det;
                const float v = (t.e1.x * bz - bx * t.e1.z) / det;
                if (u < -1e-6f || v < -1e-6f || u + v > 1.0f + 1e-6f)
                    continue;
                const float hy = t.v0.y + u * t.e1.y + v * t.e2.y;
                hits.push_back(hy);
            }
            if (hits.empty())
                continue;
            std::sort(hits.begin(), hits.end());
            // Deduplicate near-equal hits (shared triangle edges).
            std::vector<float> uniq;
            for (float h : hits) {
                if (uniq.empty() || h - uniq.back() > y_eps)
                    uniq.push_back(h);
            }
            if (uniq.size() % 2 != 0) {
                ++odd_columns;
                uniq.pop_back();
            }
            for (size_t i = 0; i + 1 < uniq.size(); i += 2) {
                // Cells whose center lies strictly between the hit pair.
                int j0 = int(std::ceil((uniq[i] - g.origin.y) / g.sy - 0.5f));
                int j1 =
                    int(std::floor((uniq[i + 1] - g.origin.y) / g.sy - 0.5f));
                j0 = std::max(j0, 0);
                j1 = std::min(j1, g.ny - 1);
                for (int j = j0; j <= j1; ++j)
                    g.set(ix, j, iz, true);
            }
        }
    }
    if (odd_columns > 0) {
        spdlog::warn(
            "[legolize] {} columns had an odd ray-hit count (non-watertight "
            "input?); the unpaired hit was dropped",
            odd_columns);
    }

    // Pre-hollow: 26-conn Chebyshev BFS distance from empty space;
    // keep voxels within shell_thickness of the surface.
    if (shell_thickness > 0) {
        std::vector<int16_t> dist(g.occ.size(), -1);
        std::vector<int32_t> frontier, next;
        auto idx = [&](int x, int y, int z) {
            return (size_t(y) * g.nz + z) * g.nx + x;
        };
        for (int y = 0; y < g.ny; ++y)
            for (int z = 0; z < g.nz; ++z)
                for (int x = 0; x < g.nx; ++x)
                    if (!g.occupied(x, y, z)) {
                        dist[idx(x, y, z)] = 0;
                        frontier.push_back(int32_t(idx(x, y, z)));
                    }
        for (int d = 0; d < shell_thickness && !frontier.empty(); ++d) {
            next.clear();
            for (int32_t ci : frontier) {
                const int x = int(ci % g.nx);
                const int z = int((ci / g.nx) % g.nz);
                const int y = int(ci / (size_t(g.nx) * g.nz));
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dz = -1; dz <= 1; ++dz)
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (!dx && !dy && !dz)
                                continue;
                            const int nx2 = x + dx, ny2 = y + dy, nz2 = z + dz;
                            if (!g.inside(nx2, ny2, nz2))
                                continue;
                            const size_t ni = idx(nx2, ny2, nz2);
                            if (dist[ni] < 0) {
                                dist[ni] = int16_t(d + 1);
                                next.push_back(int32_t(ni));
                            }
                        }
            }
            std::swap(frontier, next);
        }
        for (size_t i = 0; i < g.occ.size(); ++i)
            if (g.occ[i] && dist[i] > shell_thickness)
                g.occ[i] = 0;
    }
    return g;
}

// ---------------------------------------------------------------------------
// Brick layout
// ---------------------------------------------------------------------------

// Canonical legal brick footprints (w <= d); (w,d) and (d,w) are the
// same type. All bricks are one layer tall.
const std::pair<int, int> kLegalBricks[] = {
    { 1, 1 }, { 1, 2 }, { 1, 3 }, { 1, 4 }, { 1, 6 }, { 1, 8 },
    { 2, 2 }, { 2, 3 }, { 2, 4 }, { 2, 6 }, { 2, 8 },
};
constexpr int kNumBrickTypes = 11;

int legal_type(int w, int d)
{
    if (w > d)
        std::swap(w, d);
    for (int i = 0; i < kNumBrickTypes; ++i)
        if (kLegalBricks[i].first == w && kLegalBricks[i].second == d)
            return i;
    return -1;
}

struct Brick {
    int x = 0, z = 0;  // min corner cell
    int w = 1, d = 1;  // footprint in cells
    int layer = 0;
    bool alive = true;
};

class Layout {
   public:
    explicit Layout(const VoxelGrid& grid)
        : g_(&grid),
          owner_(size_t(grid.nx) * grid.nz * grid.ny, -1)
    {
    }

    // Seed with one 1x1 brick per occupied voxel.
    void seed_from_voxels()
    {
        bricks_.clear();
        std::fill(owner_.begin(), owner_.end(), -1);
        for (int y = 0; y < g_->ny; ++y)
            for (int z = 0; z < g_->nz; ++z)
                for (int x = 0; x < g_->nx; ++x)
                    if (g_->occupied(x, y, z)) {
                        Brick b;
                        b.x = x;
                        b.z = z;
                        b.layer = y;
                        bricks_.push_back(b);
                        cell_owner(x, y, z) = int(bricks_.size()) - 1;
                    }
    }

    int cell_owner(int x, int y, int z) const
    {
        return owner_[(size_t(y) * g_->nz + z) * g_->nx + x];
    }
    int& cell_owner(int x, int y, int z)
    {
        return owner_[(size_t(y) * g_->nz + z) * g_->nx + x];
    }

    const std::vector<Brick>& bricks() const
    {
        return bricks_;
    }

    // Distinct bricks connected to brick bi on layers layer-1/layer+1
    // (footprint overlap of at least one stud).
    std::vector<int> connections_of(int bi) const
    {
        const Brick& b = bricks_[bi];
        std::vector<int> out;
        for (int dy : { -1, 1 }) {
            const int y = b.layer + dy;
            if (y < 0 || y >= g_->ny)
                continue;
            for (int dz = 0; dz < b.d; ++dz)
                for (int dx = 0; dx < b.w; ++dx) {
                    const int o = cell_owner(b.x + dx, y, b.z + dz);
                    if (o >= 0 && o != bi)
                        out.push_back(o);
                }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }

    // All legal merges of brick a with a same-layer neighbour; returns
    // (neighbour, resulting type) pairs.
    std::vector<std::pair<int, int>> legal_merges(int a) const
    {
        std::vector<std::pair<int, int>> out;
        const Brick& ba = bricks_[a];
        std::unordered_set<int> seen;
        // Scan the 1-cell ring around a's footprint in the same layer.
        for (int dz = -1; dz <= ba.d; ++dz) {
            for (int dx = -1; dx <= ba.w; ++dx) {
                const bool ring =
                    dz == -1 || dz == ba.d || dx == -1 || dx == ba.w;
                if (!ring)
                    continue;
                const int px = ba.x + dx, pz = ba.z + dz;
                if (px < 0 || px >= g_->nx || pz < 0 || pz >= g_->nz)
                    continue;
                const int b = cell_owner(px, ba.layer, pz);
                if (b < 0 || b == a || !bricks_[b].alive)
                    continue;
                if (!seen.insert(b).second)
                    continue;
                const Brick& bb = bricks_[b];
                const int ux = std::min(ba.x, bb.x), uz = std::min(ba.z, bb.z);
                const int uw = std::max(ba.x + ba.w, bb.x + bb.w) - ux;
                const int ud = std::max(ba.z + ba.d, bb.z + bb.d) - uz;
                const int type = legal_type(uw, ud);
                if (type < 0)
                    continue;
                // Union rectangle must be covered by exactly a and b.
                bool ok = true;
                for (int cz = uz; cz < uz + ud && ok; ++cz)
                    for (int cx = ux; cx < ux + uw && ok; ++cx) {
                        const int o = cell_owner(cx, ba.layer, cz);
                        if (o != a && o != b)
                            ok = false;
                    }
                if (ok)
                    out.emplace_back(b, type);
            }
        }
        return out;
    }

    void merge(int a, int b)
    {
        Brick& ba = bricks_[a];
        const Brick& bb = bricks_[b];
        const int ux = std::min(ba.x, bb.x), uz = std::min(ba.z, bb.z);
        const int uw = std::max(ba.x + ba.w, bb.x + bb.w) - ux;
        const int ud = std::max(ba.z + ba.d, bb.z + bb.d) - uz;
        for (int dz = 0; dz < ud; ++dz)
            for (int dx = 0; dx < uw; ++dx)
                cell_owner(ux + dx, ba.layer, uz + dz) = a;
        ba.x = ux;
        ba.z = uz;
        ba.w = uw;
        ba.d = ud;
        bricks_[b].alive = false;
    }

    void split(int a)
    {
        // Snapshot first: bricks_ grows below, so hold no reference.
        const int w = bricks_[a].w, d = bricks_[a].d;
        const int x0 = bricks_[a].x, z0 = bricks_[a].z;
        const int layer = bricks_[a].layer;
        bricks_[a].w = 1;
        bricks_[a].d = 1;
        for (int dz = 0; dz < d; ++dz)
            for (int dx = 0; dx < w; ++dx) {
                if (dx == 0 && dz == 0)
                    continue;
                Brick b;
                b.x = x0 + dx;
                b.z = z0 + dz;
                b.layer = layer;
                bricks_.push_back(b);
                cell_owner(b.x, b.layer, b.z) = int(bricks_.size()) - 1;
            }
    }

    void remove(int a)
    {
        Brick& ba = bricks_[a];
        for (int dz = 0; dz < ba.d; ++dz)
            for (int dx = 0; dx < ba.w; ++dx)
                cell_owner(ba.x + dx, ba.layer, ba.z + dz) = -1;
        ba.alive = false;
    }

    // Testuz 2.1 randomized greedy merge; when random_cost is true the
    // neighbour choice is uniform random (the paper's repair-time
    // "random cost function"), otherwise the merge maximising the
    // resulting connection count wins.
    void greedy_merge(bool random_cost, std::mt19937& rng)
    {
        bool any_merge = true;
        while (any_merge) {
            any_merge = false;
            for (int a = 0; a < int(bricks_.size()); ++a) {
                if (!bricks_[a].alive)
                    continue;
                while (true) {
                    auto cands = legal_merges(a);
                    if (cands.empty())
                        break;
                    int pick = 0;
                    if (random_cost) {
                        pick = int(rng() % cands.size());
                    }
                    else {
                        int best = -1;
                        for (size_t i = 0; i < cands.size(); ++i) {
                            // Score with a temporary union: count distinct
                            // connections of the merged footprint.
                            Brick save = bricks_[a];
                            const Brick& bb = bricks_[cands[i].first];
                            const int ux = std::min(save.x, bb.x);
                            const int uz = std::min(save.z, bb.z);
                            const int uw =
                                std::max(save.x + save.w, bb.x + bb.w) - ux;
                            const int ud =
                                std::max(save.z + save.d, bb.z + bb.d) - uz;
                            int score = merged_connection_count(
                                ux, save.layer, uz, uw, ud, a, cands[i].first);
                            if (score > best) {
                                best = score;
                                pick = int(i);
                            }
                        }
                    }
                    merge(a, cands[pick].first);
                    any_merge = true;
                }
            }
        }
        compact();
    }

    void compact()
    {
        std::vector<Brick> kept;
        kept.reserve(bricks_.size());
        for (const Brick& b : bricks_)
            if (b.alive)
                kept.push_back(b);
        bricks_.swap(kept);
        // Owner grid rebuild.
        std::fill(owner_.begin(), owner_.end(), -1);
        for (size_t i = 0; i < bricks_.size(); ++i) {
            const Brick& b = bricks_[i];
            for (int dz = 0; dz < b.d; ++dz)
                for (int dx = 0; dx < b.w; ++dx)
                    cell_owner(b.x + dx, b.layer, b.z + dz) = int(i);
        }
    }

   private:
    int merged_connection_count(
        int ux,
        int layer,
        int uz,
        int uw,
        int ud,
        int a,
        int b) const
    {
        std::vector<int> out;
        for (int dy : { -1, 1 }) {
            const int y = layer + dy;
            if (y < 0 || y >= g_->ny)
                continue;
            for (int dz = 0; dz < ud; ++dz)
                for (int dx = 0; dx < uw; ++dx) {
                    const int o = cell_owner(ux + dx, y, uz + dz);
                    if (o >= 0 && o != a && o != b)
                        out.push_back(o);
                }
        }
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return int(out.size());
    }

    const VoxelGrid* g_;
    std::vector<Brick> bricks_;
    std::vector<int> owner_;  // per cell, index into bricks_ or -1
};

// ---------------------------------------------------------------------------
// Connectivity graph analysis
// ---------------------------------------------------------------------------

struct Graph {
    std::vector<std::vector<int>> adj;
    std::vector<int> component;
    std::vector<uint8_t> weak_articulation;
    int num_components = 0;
    int num_weak = 0;
};

Graph analyze(const Layout& layout)
{
    const auto& bricks = layout.bricks();
    const int n = int(bricks.size());
    Graph gr;
    gr.adj.assign(n, {});
    gr.component.assign(n, -1);
    gr.weak_articulation.assign(n, 0);

    // Edges from cell co-location on adjacent layers.
    std::vector<std::pair<int, int>> edges;
    for (int a = 0; a < n; ++a) {
        for (int nb : layout.connections_of(a)) {
            if (nb > a)
                edges.emplace_back(a, nb);
        }
    }
    // adjacency (deduplicated: connections_of already returns distinct)
    std::vector<std::vector<int>> adj(n);
    for (const auto& e : edges) {
        adj[e.first].push_back(e.second);
        adj[e.second].push_back(e.first);
    }
    gr.adj = std::move(adj);

    // Connected components (iterative BFS).
    for (int s = 0; s < n; ++s) {
        if (gr.component[s] >= 0)
            continue;
        const int comp = gr.num_components++;
        std::vector<int> stack{ s };
        gr.component[s] = comp;
        while (!stack.empty()) {
            const int v = stack.back();
            stack.pop_back();
            for (int u : gr.adj[v])
                if (gr.component[u] < 0) {
                    gr.component[u] = comp;
                    stack.push_back(u);
                }
        }
    }

    // Articulation points (iterative Tarjan).
    std::vector<int> disc(n, -1), low(n, 0), parent(n, -1);
    std::vector<uint8_t> is_art(n, 0);
    int timer = 0;
    for (int root = 0; root < n; ++root) {
        if (disc[root] >= 0)
            continue;
        // Stack of (vertex, next child index); classic iterative DFS.
        std::vector<std::pair<int, size_t>> stk;
        int root_children = 0;
        disc[root] = low[root] = timer++;
        stk.emplace_back(root, 0);
        while (!stk.empty()) {
            const int v = stk.back().first;
            size_t& ci = stk.back().second;
            if (ci < gr.adj[v].size()) {
                const int u = gr.adj[v][ci++];
                if (disc[u] < 0) {
                    if (v == root)
                        ++root_children;
                    parent[u] = v;
                    disc[u] = low[u] = timer++;
                    stk.emplace_back(u, 0);
                }
                else if (u != parent[v]) {
                    low[v] = std::min(low[v], disc[u]);
                }
            }
            else {
                if (v != root && parent[v] >= 0) {
                    low[parent[v]] = std::min(low[parent[v]], low[v]);
                    if (parent[v] != root && low[v] >= disc[parent[v]]) {
                        is_art[parent[v]] = 1;
                    }
                }
                stk.pop_back();
            }
        }
        // Root is an articulation point iff it has >=2 DFS children.
        if (root_children >= 2)
            is_art[root] = 1;
    }

    // Weak articulation point (Testuz): removal splits the graph into
    // >=2 subgraphs each containing more than one brick.
    for (int v = 0; v < n; ++v) {
        if (!is_art[v])
            continue;
        // Count components of size >=2 after removing v.
        int big = 0;
        std::vector<uint8_t> vis(n, 0);
        vis[v] = 1;
        for (int s = 0; s < n; ++s) {
            if (vis[s])
                continue;
            int size = 0;
            bool big_comp = false;
            std::vector<int> stack{ s };
            vis[s] = 1;
            while (!stack.empty()) {
                const int u = stack.back();
                stack.pop_back();
                ++size;
                for (int w : gr.adj[u])
                    if (!vis[w]) {
                        vis[w] = 1;
                        stack.push_back(w);
                    }
                if (size >= 2)
                    big_comp = true;
            }
            if (big_comp)
                ++big;
            if (big >= 2)
                break;
        }
        if (big >= 2) {
            gr.weak_articulation[v] = 1;
            ++gr.num_weak;
        }
    }
    return gr;
}

// ---------------------------------------------------------------------------
// Output mesh building
// ---------------------------------------------------------------------------

const glm::vec3 kPalette[kNumBrickTypes] = {
    glm::vec3(0.90f, 0.20f, 0.20f), glm::vec3(0.95f, 0.55f, 0.15f),
    glm::vec3(0.95f, 0.85f, 0.25f), glm::vec3(0.55f, 0.80f, 0.25f),
    glm::vec3(0.20f, 0.70f, 0.35f), glm::vec3(0.20f, 0.75f, 0.70f),
    glm::vec3(0.25f, 0.65f, 0.90f), glm::vec3(0.30f, 0.40f, 0.85f),
    glm::vec3(0.55f, 0.30f, 0.80f), glm::vec3(0.85f, 0.35f, 0.70f),
    glm::vec3(0.55f, 0.35f, 0.25f),
};

// Axis-aligned box as 6 outward-wound quads (24 verts / 12 tris).
struct BoxMeshArrays {
    std::vector<glm::vec3> verts;
    std::vector<glm::vec3> normals;
    std::vector<glm::vec3> colors;
    std::vector<int> fvc;
    std::vector<int> fvi;
};

void append_box(
    const glm::vec3& lo,
    const glm::vec3& hi,
    const glm::vec3& color,
    BoxMeshArrays& out,
    float shrink = 0.0f)
{
    // Inset every side by `shrink` so adjacent bricks show a seam (clamped
    // so a degenerate box still emits the quads).
    const glm::vec3 clo =
        glm::min(lo + glm::vec3(shrink), glm::max(lo, hi) - glm::vec3(1e-4f));
    const glm::vec3 chi =
        glm::max(hi - glm::vec3(shrink), glm::min(lo, hi) + glm::vec3(1e-4f));
    static const float kFaceNormals[6][3] = {
        { 0, 0, -1 }, { 0, 0, 1 },  { -1, 0, 0 },
        { 1, 0, 0 },  { 0, -1, 0 }, { 0, 1, 0 },
    };
    // Outward-wound quads over corners 0..7 (0-3 bottom, 4-7 top).
    static const int kFaceQuads[6][4] = {
        { 0, 4, 5, 1 }, { 3, 2, 6, 7 }, { 0, 3, 7, 4 },
        { 1, 5, 6, 2 }, { 0, 1, 2, 3 }, { 4, 7, 6, 5 },
    };
    const glm::vec3 corners[8] = {
        glm::vec3(clo.x, clo.y, clo.z), glm::vec3(chi.x, clo.y, clo.z),
        glm::vec3(chi.x, clo.y, chi.z), glm::vec3(clo.x, clo.y, chi.z),
        glm::vec3(clo.x, chi.y, clo.z), glm::vec3(chi.x, chi.y, clo.z),
        glm::vec3(chi.x, chi.y, chi.z), glm::vec3(clo.x, chi.y, chi.z),
    };
    for (int f = 0; f < 6; ++f) {
        const int base = int(out.verts.size());
        for (int k = 0; k < 4; ++k) {
            out.verts.push_back(corners[kFaceQuads[f][k]]);
            out.normals.push_back(
                glm::vec3(
                    kFaceNormals[f][0],
                    kFaceNormals[f][1],
                    kFaceNormals[f][2]));
            out.colors.push_back(color);
        }
        out.fvc.push_back(4);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 1);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base + 3);
    }
}

// Cylindrical stud on a brick's top face: N-gon side wall (outward quads)
// + a triangle-fan cap expressed as degenerate-corner quads. The mesh is
// emitted as PURE QUAD SOUP — every face owns 4 fresh vertices (positions
// may repeat), because the raster consumers walk instance-prototype
// topology sequentially from face_vertex_counts and ignore the shared-
// vertex indexing: ring/cap faces that reuse vertices rendered as stray
// pyramids (2026-09-26). Y-up, centered on (cx, cz), base at base_y.
void append_stud(
    float cx,
    float cz,
    float base_y,
    float radius,
    float height,
    const glm::vec3& color,
    BoxMeshArrays& out)
{
    constexpr int kSides = 10;
    const float top_y = base_y + height;

    // Side wall: one quad per segment, 4 fresh vertices each.
    for (int k = 0; k < kSides; ++k) {
        const float phi = float(k) * glm::two_pi<float>() / float(kSides);
        const float phi_n = float(k + 1) * glm::two_pi<float>() / float(kSides);
        const float dx = radius * std::cos(phi);
        const float dz = radius * std::sin(phi);
        const float dxn = radius * std::cos(phi_n);
        const float dzn = radius * std::sin(phi_n);
        const int base = int(out.verts.size());
        const glm::vec3 n(dx / radius, 0.0f, dz / radius);
        const glm::vec3 nn(dxn / radius, 0.0f, dzn / radius);
        // Outward winding: cross(e01, e03) points along +radial.
        out.verts.emplace_back(cx + dx, base_y, cz + dz);
        out.verts.emplace_back(cx + dx, top_y, cz + dz);
        out.verts.emplace_back(cx + dxn, top_y, cz + dzn);
        out.verts.emplace_back(cx + dxn, base_y, cz + dzn);
        out.normals.push_back(n);
        out.normals.push_back(n);
        out.normals.push_back(nn);
        out.normals.push_back(nn);
        for (int c = 0; c < 4; ++c)
            out.colors.push_back(color);
        out.fvc.push_back(4);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 1);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base + 3);
    }

    // Cap: fan around the top-center vertex, wound for a +Y normal. Each
    // fan triangle is a degenerate-corner quad (corner 0 repeated as
    // corner 1) so it stays a 4-vertex face in the quad soup.
    for (int k = 0; k < kSides; ++k) {
        const float phi = float(k) * glm::two_pi<float>() / float(kSides);
        const float phi_n = float(k + 1) * glm::two_pi<float>() / float(kSides);
        const int base = int(out.verts.size());
        const glm::vec3 up(0.0f, 1.0f, 0.0f);
        out.verts.emplace_back(cx, top_y, cz);
        out.verts.emplace_back(cx, top_y, cz);
        out.verts.emplace_back(
            cx + radius * std::cos(phi_n),
            top_y,
            cz + radius * std::sin(phi_n));
        out.verts.emplace_back(
            cx + radius * std::cos(phi), top_y, cz + radius * std::sin(phi));
        for (int c = 0; c < 4; ++c) {
            out.normals.push_back(up);
            out.colors.push_back(color);
        }
        out.fvc.push_back(4);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 1);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base);
        out.fvi.push_back(base + 2);
        out.fvi.push_back(base + 3);
    }
}

// Stud layout constants (fractions of the unit stud pitch): LEGO's 4.8 mm
// stud on an 8 mm pitch gives radius 0.3; height 1.8 mm gives 0.22.
constexpr float kStudRadius = 0.3f;
constexpr float kStudHeight = 0.22f;

// Add w x d studs on the top face of a brick spanning x/z in
// [lo.x, hi.x] x [lo.z, hi.z] (already shrunk by the seam gap).
void append_stud_grid(
    int w,
    int d,
    const glm::vec3& lo,
    const glm::vec3& hi,
    float base_y,
    float pitch_x,
    float pitch_z,
    const glm::vec3& color,
    BoxMeshArrays& out)
{
    const float radius = kStudRadius * std::min(pitch_x, pitch_z);
    const float height = kStudHeight * std::min(pitch_x, pitch_z);
    for (int i = 0; i < w; ++i) {
        for (int j = 0; j < d; ++j) {
            const float cx = lo.x + (float(i) + 0.5f) * pitch_x;
            const float cz = lo.z + (float(j) + 0.5f) * pitch_z;
            if (cx - radius < lo.x || cx + radius > hi.x ||
                cz - radius < lo.z || cz + radius > hi.z) {
                continue;  // seam gap ate the stud's footprint
            }
            append_stud(cx, cz, base_y, radius, height, color, out);
        }
    }
}

}  // namespace

NODE_DECLARATION_FUNCTION(legolize)
{
    b.add_input<Geometry>("Mesh");
    // Resolution: voxel count along the longest horizontal axis.
    b.add_input<int>("Resolution").min(4).max(128).default_val(32);
    b.add_input<int>("Seed").min(0).max(1000000).default_val(0);
    // Shell Thickness: pre-hollow shell in voxels (0 = solid fill).
    b.add_input<int>("Shell Thickness").min(0).max(10).default_val(2);
    b.add_input<int>("Max Repair Iterations").min(1).max(500).default_val(60);
    // Color By: 0 = brick type, 1 = component, 2 = weakness.
    b.add_input<int>("Color By").min(0).max(2).default_val(0);
    // Output Mode: 0 = merged brick mesh (with per-vertex layout
    // quantities), 1 = PointInstancer over one prototype per legal
    // brick type (prototype-colored).
    b.add_input<int>("Output Mode").min(0).max(1).default_val(0);
    // Studs: put cylindrical studs on every brick's top face.
    b.add_input<bool>("Studs").default_val(false);
    // Stud Gap: shrink each brick inward by this fraction of the stud
    // pitch per side so the seams between bricks show (0 = exact tiling).
    b.add_input<float>("Stud Gap").min(0.0f).max(0.2f).default_val(0.0f);

    b.add_output<Geometry>("Geometry");
    b.add_output<int>("Brick Count");
}

NODE_EXECUTION_FUNCTION(legolize)
{
    auto input = params.get_input<Geometry>("Mesh");
    input.apply_transform();
    auto mesh = input.get_const_component<MeshComponent>();
    if (!mesh) {
        params.set_error("legolize: input has no mesh component");
        return false;
    }
    const auto& verts = mesh->get_vertices();
    const auto& fvc = mesh->get_face_vertex_counts();
    const auto& fvi = mesh->get_face_vertex_indices();
    if (verts.empty() || fvi.empty()) {
        params.set_error("legolize: input mesh is empty");
        return false;
    }

    const int resolution = params.get_input<int>("Resolution");
    const int seed = params.get_input<int>("Seed");
    const int shell = params.get_input<int>("Shell Thickness");
    const int max_iters = params.get_input<int>("Max Repair Iterations");
    const int color_by = params.get_input<int>("Color By");
    const int output_mode = params.get_input<int>("Output Mode");
    const bool studs = params.get_input<bool>("Studs");
    const float stud_gap = params.get_input<float>("Stud Gap");

    std::mt19937 rng{ uint32_t(seed) };

    VoxelGrid grid = voxelize_mesh(verts, fvc, fvi, resolution, shell);
    size_t voxel_count = 0;
    for (uint8_t c : grid.occ)
        voxel_count += c;
    if (voxel_count == 0) {
        params.set_error(
            "legolize: voxelization produced no voxels "
            "(resolution too low or degenerate input)");
        return false;
    }

    Layout layout(grid);
    layout.seed_from_voxels();
    layout.greedy_merge(/*random_cost=*/false, rng);

    // Repair loop (Testuz 2.2): split the trouble interface into 1x1
    // bricks and re-merge with a random cost until the weakness counts
    // stop decreasing.
    Graph graph = analyze(layout);
    {
        Layout best = layout;
        Graph best_graph = graph;
        int stalls = 0;
        for (int iter = 0; iter < max_iters; ++iter) {
            if (best_graph.num_components <= 1 && best_graph.num_weak == 0)
                break;
            layout = best;  // restart from the best layout so far
            const auto& bricks = layout.bricks();

            // Interface bricks: neighbours of weak articulation points
            // (and the points themselves) plus bricks touching a
            // different connected component.
            std::unordered_set<int> to_split;
            for (int v = 0; v < int(bricks.size()); ++v) {
                if (!bricks[v].alive)
                    continue;
                if (best_graph.weak_articulation[v]) {
                    to_split.insert(v);
                    for (int nb : best_graph.adj[v])
                        to_split.insert(nb);
                }
                for (int nb : best_graph.adj[v])
                    if (best_graph.component[nb] != best_graph.component[v]) {
                        to_split.insert(v);
                        to_split.insert(nb);
                    }
            }
            if (to_split.empty())
                break;
            for (int v : to_split)
                layout.split(v);
            layout.compact();
            layout.greedy_merge(/*random_cost=*/true, rng);

            Graph g2 = analyze(layout);
            const bool better =
                std::make_pair(g2.num_components, g2.num_weak) <
                std::make_pair(best_graph.num_components, best_graph.num_weak);
            if (better) {
                best = layout;
                best_graph = g2;
                stalls = 0;
                spdlog::info(
                    "[legolize] repair iter {}: {} comps / {} weak",
                    iter,
                    g2.num_components,
                    g2.num_weak);
            }
            else if (++stalls >= 3) {
                spdlog::info(
                    "[legolize] repair stalled at {} comps / {} weak "
                    "after {} iterations",
                    best_graph.num_components,
                    best_graph.num_weak,
                    iter);
                break;
            }
        }
        layout = best;
        graph = best_graph;
    }

    // Post-hollow: remove interior bricks whose removal introduces no
    // new component and no new weak articulation point.
    {
        const auto& bricks = layout.bricks();
        auto is_interior = [&](int bi) {
            const Brick& b = bricks[bi];
            for (int dz = 0; dz < b.d; ++dz)
                for (int dx = 0; dx < b.w; ++dx)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dzz = -1; dzz <= 1; ++dzz)
                            for (int dxx = -1; dxx <= 1; ++dxx) {
                                // Require full 26-neighborhood occupancy;
                                // boundary cells stay.
                                if (!dx && !dy && !dzz)
                                    continue;
                                const int x = b.x + dx + dxx, y = b.layer + dy,
                                          z = b.z + dz + dzz;
                                if (x < 0 || x >= grid.nx || y < 0 ||
                                    y >= grid.ny || z < 0 || z >= grid.nz)
                                    return false;
                                if (!grid.occupied(x, y, z))
                                    return false;
                            }
            return true;
        };
        for (int bi = 0; bi < int(bricks.size()); ++bi) {
            if (!bricks[bi].alive)
                continue;
            if (graph.adj[bi].empty())
                continue;  // never hollow floating
            if (!is_interior(bi))
                continue;
            Layout trial = layout;
            trial.remove(bi);
            trial.compact();
            Graph g2 = analyze(trial);
            if (g2.num_components <= graph.num_components &&
                g2.num_weak <= graph.num_weak) {
                layout = trial;
                graph = g2;
            }
        }
    }

    // Final analysis pass for output quantities.
    graph = analyze(layout);
    const auto& bricks = layout.bricks();
    const int brick_count = int(bricks.size());

    // Find the main (largest) component for the weakness color mode.
    int main_comp = 0;
    {
        std::vector<int> comp_size(graph.num_components, 0);
        for (int c : graph.component)
            if (c >= 0 && c < graph.num_components)
                ++comp_size[c];
        main_comp =
            int(std::max_element(comp_size.begin(), comp_size.end()) -
                comp_size.begin());
    }

    Geometry out_geometry;

    if (output_mode == 1) {
        // Instancer mode: one prototype per legal brick type (canonical
        // w<=d footprint, palette-colored, unit stud pitch), instances
        // at each brick center. Bricks wider than deep are the same
        // prototype yawed 90 degrees.
        std::vector<InstancerProtoMesh> protos;
        protos.reserve(kNumBrickTypes);
        for (int t = 0; t < kNumBrickTypes; ++t) {
            const float pw = float(kLegalBricks[t].first);
            const float pd = float(kLegalBricks[t].second);
            // Seam gap in prototype space (stud pitch = 1); append_box
            // insets each side by stud_gap*0.5, and the studs sit on the
            // shrunk top face.
            const glm::vec3 lo(-pw * 0.5f, 0.0f, -pd * 0.5f);
            const glm::vec3 hi(pw * 0.5f, 1.2f, pd * 0.5f);
            BoxMeshArrays box;
            append_box(lo, hi, kPalette[t], box, stud_gap * 0.5f);
            if (studs) {
                const float inset = stud_gap * 0.5f;
                append_stud_grid(
                    kLegalBricks[t].first,
                    kLegalBricks[t].second,
                    lo + glm::vec3(inset, 0.0f, inset),
                    hi - glm::vec3(inset, 0.0f, inset),
                    // append_box shrinks every axis, so the studs must sit
                    // on the SHRUNK top face or they float half a stud gap
                    // above the brick.
                    1.2f - inset,
                    1.0f,
                    1.0f,
                    kPalette[t],
                    box);
            }
            InstancerProtoMesh pm;
            pm.vertices = std::move(box.verts);
            pm.face_vertex_counts = std::move(box.fvc);
            pm.face_vertex_indices = std::move(box.fvi);
            pm.normals = std::move(box.normals);
            pm.display_color = std::move(box.colors);
            protos.push_back(std::move(pm));
        }
        const glm::quat kYaw90 =
            glm::angleAxis(glm::pi<float>() * 0.5f, glm::vec3(0, 1, 0));
        std::vector<glm::vec3> pos;
        std::vector<glm::quat> ori;
        std::vector<int> pidx;
        pos.reserve(brick_count);
        ori.reserve(brick_count);
        pidx.reserve(brick_count);
        for (int bi = 0; bi < brick_count; ++bi) {
            const Brick& b = bricks[bi];
            int btype = legal_type(b.w, b.d);
            if (btype < 0)
                btype = 0;
            pos.emplace_back(
                grid.origin.x + (float(b.x) + float(b.w) * 0.5f) * grid.sx,
                grid.origin.y + (float(b.layer) + 0.5f) * grid.sy,
                grid.origin.z + (float(b.z) + float(b.d) * 0.5f) * grid.sz);
            ori.push_back(
                b.w <= b.d ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : kYaw90);
            pidx.push_back(btype);
        }
        auto inst = std::make_shared<InstancerComponent>(&out_geometry);
        inst->reserve_instances(brick_count);
        inst->set_positions(pos);
        inst->set_orientations(ori);
        inst->set_proto_indices(pidx);
        inst->set_prototypes(protos);
        inst->set_has_rotations_enabled(true);
        out_geometry.attach_component(inst);
    }
    else {
        // Mesh mode: one merged box per brick + per-vertex layout
        // quantities.
        BoxMeshArrays box;
        box.verts.reserve(brick_count * 24);
        box.fvc.reserve(brick_count * 6);
        box.fvi.reserve(brick_count * 36);
        std::vector<float> q_brick_id, q_type, q_layer, q_comp, q_weak;
        q_brick_id.reserve(brick_count * 24);

        for (int bi = 0; bi < brick_count; ++bi) {
            const Brick& b = bricks[bi];
            int btype = legal_type(b.w, b.d);
            if (btype < 0)
                btype = 0;  // defensive; layouts stay legal
            const glm::vec3 lo(
                grid.origin.x + float(b.x) * grid.sx,
                grid.origin.y + float(b.layer) * grid.sy,
                grid.origin.z + float(b.z) * grid.sz);
            const glm::vec3 hi(
                lo.x + float(b.w) * grid.sx,
                lo.y + grid.sy,
                lo.z + float(b.d) * grid.sz);
            glm::vec3 color(0.75f, 0.75f, 0.78f);
            if (color_by == 0) {
                color = kPalette[btype];
            }
            else if (color_by == 1) {
                const int c = graph.component[bi];
                color = kPalette[size_t(c < 0 ? 0 : c) % kNumBrickTypes] * 0.9f;
            }
            else {
                if (graph.weak_articulation[bi])
                    color = glm::vec3(0.90f, 0.10f, 0.10f);
                else if (graph.component[bi] != main_comp)
                    color = glm::vec3(0.95f, 0.60f, 0.10f);
            }
            const size_t vert_base = box.verts.size();
            const float shrink_x = stud_gap * 0.5f * grid.sx;
            const float shrink_z = stud_gap * 0.5f * grid.sz;
            append_box(lo, hi, color, box, shrink_x);
            if (studs) {
                append_stud_grid(
                    b.w,
                    b.d,
                    lo + glm::vec3(shrink_x, 0.0f, shrink_z),
                    hi - glm::vec3(shrink_x, 0.0f, shrink_z),
                    // Same as the prototype path: the box top shrank by
                    // `shrink_x` (append_box insets every axis).
                    hi.y - shrink_x,
                    grid.sx,
                    grid.sz,
                    color,
                    box);
            }
            const size_t brick_verts = box.verts.size() - vert_base;
            for (size_t k = 0; k < brick_verts; ++k) {
                q_brick_id.push_back(float(bi));
                q_type.push_back(float(btype));
                q_layer.push_back(float(b.layer));
                q_comp.push_back(float(graph.component[bi]));
                q_weak.push_back(graph.weak_articulation[bi] ? 1.0f : 0.0f);
            }
        }

        auto out_mesh = std::make_shared<MeshComponent>(&out_geometry);
        out_mesh->set_vertices(box.verts);
        out_mesh->set_face_vertex_counts(box.fvc);
        out_mesh->set_face_vertex_indices(box.fvi);
        out_mesh->set_normals(box.normals);
        out_mesh->set_display_color(box.colors);
        out_mesh->add_vertex_scalar_quantity("brick_id", q_brick_id);
        out_mesh->add_vertex_scalar_quantity("brick_type", q_type);
        out_mesh->add_vertex_scalar_quantity("layer", q_layer);
        out_mesh->add_vertex_scalar_quantity("component_id", q_comp);
        out_mesh->add_vertex_scalar_quantity("weak_joint", q_weak);
        out_geometry.attach_component(out_mesh);
    }

    params.set_output("Geometry", std::move(out_geometry));
    params.set_output("Brick Count", brick_count);

    spdlog::info(
        "[legolize] {} voxels -> {} bricks, {} components, {} weak "
        "articulation points (resolution {}, seed {}, shell {})",
        voxel_count,
        brick_count,
        graph.num_components,
        graph.num_weak,
        resolution,
        seed,
        shell);

    return true;
}

NODE_DECLARATION_UI(legolize);
NODE_DEF_CLOSE_SCOPE
