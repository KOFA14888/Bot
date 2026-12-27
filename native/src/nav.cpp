#include "nav.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace nav {
namespace {

constexpr float kSqrt2 = 1.41421356f;
constexpr float kBlockedSampleStep = 0.35f;   // fraction of a cell when walking a segment
constexpr float kUnknownStepPenalty = 0.9f;   // prefer routes over ground the probes actually confirmed

inline int idx_of(int cx, int cz, int side) { return cz * side + cx; }

}  // namespace

// ---------------------------------------------------------------------------
// Grid
// ---------------------------------------------------------------------------
void Grid::reset(float center_x, float center_z, int radius_cells, float cell, uint32_t now_ms, uint32_t blocked_decay_ms) {
    if (radius_cells < 4) radius_cells = 4;
    if (radius_cells > 128) radius_cells = 128;
    if (!(cell > 0.1f)) cell = 1.0f;
    radius_ = radius_cells;
    side_ = radius_cells * 2 + 1;
    cell_ = cell;
    cx0_ = center_x;
    cz0_ = center_z;
    cells_.assign(size_t(side_) * size_t(side_), uint8_t(Unknown));
    stamp_.assign(size_t(side_) * size_t(side_), 0u);
    now_ = now_ms;
    decay_ = blocked_decay_ms;
}

bool Grid::world_to_cell(float x, float z, int& cx, int& cz) const {
    if (side_ <= 0) return false;
    const float half = float(radius_) * cell_;
    cx = int(std::floor((x - (cx0_ - half)) / cell_));
    cz = int(std::floor((z - (cz0_ - half)) / cell_));
    return cx >= 0 && cz >= 0 && cx < side_ && cz < side_;
}

void Grid::cell_to_world(int cx, int cz, float& x, float& z) const {
    const float half = float(radius_) * cell_;
    x = cx0_ - half + (float(cx) + 0.5f) * cell_;
    z = cz0_ - half + (float(cz) + 0.5f) * cell_;
}

Grid::State Grid::at(int cx, int cz) const {
    if (cx < 0 || cz < 0 || cx >= side_ || cz >= side_) return Unknown;
    const State s = raw_at(cx, cz);
    if (s == Blocked && decay_ != 0 && now_ >= stamp_[size_t(cz) * size_t(side_) + size_t(cx)]) {
        const uint32_t age = now_ - stamp_[size_t(cz) * size_t(side_) + size_t(cx)];
        if (age >= decay_) return Unknown;
    }
    return s;
}

void Grid::set(int cx, int cz, State s) {
    if (cx < 0 || cz < 0 || cx >= side_ || cz >= side_) return;
    const size_t i = size_t(cz) * size_t(side_) + size_t(cx);
    cells_[i] = uint8_t(s);
    stamp_[i] = now_;
}

void Grid::mark_probe(float ox, float oz, float dx, float dz, float hit_distance, float max_distance) {
    if (!valid()) return;
    const float len = std::sqrt(dx * dx + dz * dz);
    if (!(len > 1e-4f)) return;
    const float ux = dx / len, uz = dz / len;

    const float travel = (hit_distance > 0.0f) ? std::min(hit_distance, max_distance) : max_distance;
    const float hit = (hit_distance > 0.0f) ? std::min(hit_distance, max_distance) : -1.0f;

    // Walk the beam: cells before the hit are confirmed open. The last confirmed sample stops just short of the
    // hit so the wall cell itself never gets painted as free.
    const float step = std::max(cell_ * kBlockedSampleStep, 0.05f);
    const float free_limit = (hit > 0.0f) ? std::max(hit - cell_ * 0.75f, 0.0f) : travel;
    for (float t = 0.0f; t <= free_limit + 1e-3f; t += step) {
        mark_free_point(ox + ux * t, oz + uz * t);
    }

    if (hit > 0.0f) {
        // Stamp the wall cell and, on a glancing hit, the cell slightly behind it too: a single-cell wall hit at a
        // shallow angle otherwise leaves a diagonal gap the planner happily cuts through.
        mark_blocked_point(ox + ux * hit, oz + uz * hit);
        mark_blocked_point(ox + ux * (hit + cell_ * 0.6f), oz + uz * (hit + cell_ * 0.6f));
    }
}

void Grid::mark_blocked_point(float x, float z) {
    int cx = 0, cz = 0;
    if (!world_to_cell(x, z, cx, cz)) return;
    set(cx, cz, Blocked);
}

void Grid::mark_free_point(float x, float z) {
    int cx = 0, cz = 0;
    if (!world_to_cell(x, z, cx, cz)) return;
    if (raw_at(cx, cz) == Blocked) {
        // Only a fresh probe may clear a wall; at() already ignores expired stamps.
        if (decay_ != 0 && now_ - stamp_[size_t(cz) * size_t(side_) + size_t(cx)] < decay_) return;
    }
    set(cx, cz, Free);
}

void Grid::clear_around(float x, float z, float radius) {
    if (!valid()) return;
    const float r2 = radius * radius;
    const int span = int(radius / cell_) + 1;
    int cx = 0, cz = 0;
    if (!world_to_cell(x, z, cx, cz)) return;
    for (int dz = -span; dz <= span; ++dz) {
        for (int dx = -span; dx <= span; ++dx) {
            float wx = 0, wz = 0;
            const int tx = cx + dx, tz = cz + dz;
            if (tx < 0 || tz < 0 || tx >= side_ || tz >= side_) continue;
            cell_to_world(tx, tz, wx, wz);
            if ((wx - x) * (wx - x) + (wz - z) * (wz - z) > r2) continue;
            set(tx, tz, Unknown);
        }
    }
}

bool Grid::is_blocked(float x, float z) const {
    int cx = 0, cz = 0;
    if (!world_to_cell(x, z, cx, cz)) return false;   // outside the scanned area: treat as open ground
    return at(cx, cz) == Blocked;
}

bool Grid::is_free(float x, float z) const {
    int cx = 0, cz = 0;
    if (!world_to_cell(x, z, cx, cz)) return false;
    return at(cx, cz) == Free;
}

bool Grid::segment_clear(float x0, float z0, float x1, float z1) const {
    const float dx = x1 - x0, dz = z1 - z0;
    const float len = std::sqrt(dx * dx + dz * dz);
    if (len < 1e-4f) return !is_blocked(x0, z0);
    const float step = std::max(cell_ * kBlockedSampleStep, 0.05f);
    const int n = int(len / step) + 1;
    for (int i = 0; i <= n; ++i) {
        const float t = std::min(len, float(i) * step);
        if (is_blocked(x0 + dx / len * t, z0 + dz / len * t)) return false;
    }
    return true;
}

size_t Grid::blocked_count() const {
    size_t n = 0;
    for (int cz = 0; cz < side_; ++cz)
        for (int cx = 0; cx < side_; ++cx)
            if (at(cx, cz) == Blocked) ++n;
    return n;
}

size_t Grid::free_count() const {
    size_t n = 0;
    for (int cz = 0; cz < side_; ++cz)
        for (int cx = 0; cx < side_; ++cx)
            if (at(cx, cz) == Free) ++n;
    return n;
}

// ---------------------------------------------------------------------------
// A*
// ---------------------------------------------------------------------------
Path plan(const Grid& g, Vec3 from, Vec3 to, const PlanLimits& lim) {
    Path out;
    if (!g.valid()) return out;
    const int side = g.side();

    int sx = 0, sz = 0, gx = 0, gz = 0;
    if (!g.world_to_cell(from.x, from.z, sx, sz)) return out;
    // A goal outside the grid is pulled onto the nearest edge cell instead of failing the whole plan.
    if (!g.world_to_cell(to.x, to.z, gx, gz)) {
        const float half = float(g.radius()) * g.cell();
        const float lx = std::clamp(to.x, g.center_x() - half + g.cell() * 0.5f, g.center_x() + half - g.cell() * 0.5f);
        const float lz = std::clamp(to.z, g.center_z() - half + g.cell() * 0.5f, g.center_z() + half - g.cell() * 0.5f);
        if (!g.world_to_cell(lx, lz, gx, gz)) return out;
    }

    auto passable = [&](int cx, int cz) { return g.at(cx, cz) != Grid::Blocked; };

    // Goal inside a wall (a crate the bot was told to walk into, a stale stamp): use the closest open cell.
    if (!passable(gx, gz)) {
        int best = -1, bd = 1 << 30;
        for (int r = 1; r <= 4 && best < 0; ++r) {
            for (int dz = -r; dz <= r; ++dz) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::abs(dx) != r && std::abs(dz) != r) continue;
                    const int cx = gx + dx, cz = gz + dz;
                    if (cx < 0 || cz < 0 || cx >= side || cz >= side) continue;
                    if (!passable(cx, cz)) continue;
                    const int d = dx * dx + dz * dz;
                    if (d < bd) { bd = d; best = cx + cz * side; }
                }
            }
        }
        if (best < 0) return out;
        gx = best % side;
        gz = best / side;
    }

    const size_t total = size_t(side) * size_t(side);
    std::vector<float> gscore(total, std::numeric_limits<float>::infinity());
    std::vector<int> came(total, -1);
    std::vector<uint8_t> closed(total, 0);

    auto heuristic = [&](int cx, int cz) {
        const float dx = std::fabs(float(cx - gx));
        const float dz = std::fabs(float(cz - gz));
        if (lim.allow_diagonal) {
            const float mn = std::min(dx, dz), mx = std::max(dx, dz);
            return mn * kSqrt2 + (mx - mn);
        }
        return dx + dz;
    };

    struct Node {
        float f;
        int i;
    };
    struct Worse {
        bool operator()(const Node& a, const Node& b) const { return a.f > b.f; }
    };
    std::priority_queue<Node, std::vector<Node>, Worse> open;

    const int start = idx_of(sx, sz, side);
    const int goal = idx_of(gx, gz, side);
    gscore[size_t(start)] = 0.0f;
    open.push({heuristic(sx, sz), start});

    static const int kNx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static const int kNz[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    const int dirs = lim.allow_diagonal ? 8 : 4;
    int expansions = 0;
    bool found = false;

    while (!open.empty()) {
        const Node cur = open.top();
        open.pop();
        const int ci = cur.i;
        if (closed[size_t(ci)]) continue;
        closed[size_t(ci)] = 1;
        if (ci == goal) {
            found = true;
            break;
        }
        if (++expansions > lim.max_expansions) break;

        const int cx = ci % side, cz = ci / side;
        for (int d = 0; d < dirs; ++d) {
            const int nx = cx + kNx[d], nz = cz + kNz[d];
            if (nx < 0 || nz < 0 || nx >= side || nz >= side) continue;
            if (!passable(nx, nz)) continue;
            const bool diagonal = (kNx[d] != 0 && kNz[d] != 0);
            if (diagonal && lim.forbid_corner_cutting) {
                // Both orthogonal neighbours must be open, otherwise the bot squeezes through a wall corner.
                if (!passable(cx + kNx[d], cz) || !passable(cx, cz + kNz[d])) continue;
            }
            const int ni = idx_of(nx, nz, side);
            if (closed[size_t(ni)]) continue;
            float cost = diagonal ? kSqrt2 : 1.0f;
            if (g.at(nx, nz) == Grid::Unknown) cost += kUnknownStepPenalty;
            const float tentative = gscore[size_t(ci)] + cost;
            if (tentative >= gscore[size_t(ni)]) continue;
            gscore[size_t(ni)] = tentative;
            came[size_t(ni)] = ci;
            open.push({tentative + heuristic(nx, nz), ni});
        }
    }

    if (!found) return out;

    std::vector<int> chain;
    for (int i = goal; i >= 0; i = came[size_t(i)]) {
        chain.push_back(i);
        if (chain.size() > total) break;
    }
    if (chain.empty() || chain.back() != start) return out;
    std::reverse(chain.begin(), chain.end());

    out.pts.reserve(chain.size());
    for (int i : chain) {
        float wx = 0, wz = 0;
        g.cell_to_world(i % side, i / side, wx, wz);
        out.pts.push_back({wx, from.y, wz});
    }
    out.pts.back() = {to.x, from.y, to.z};
    out.ok = true;
    simplify(g, out);
    return out;
}

void simplify(const Grid& g, Path& p) {
    if (p.pts.size() < 3) return;
    std::vector<Vec3> out;
    out.reserve(p.pts.size());
    size_t cur = 0;
    out.push_back(p.pts[0]);
    while (cur + 1 < p.pts.size()) {
        size_t best = cur + 1;
        for (size_t j = p.pts.size(); j-- > cur + 1;) {
            if (g.segment_clear(p.pts[cur].x, p.pts[cur].z, p.pts[j].x, p.pts[j].z)) {
                best = j;
                break;
            }
        }
        out.push_back(p.pts[best]);
        cur = best;
    }
    p.pts.swap(out);
}

// ---------------------------------------------------------------------------
// Follower
// ---------------------------------------------------------------------------
void Follower::reset() {
    path_.clear();
    idx_ = 0;
}

void Follower::set_path(Path p) {
    path_ = std::move(p);
    idx_ = 0;
}

bool Follower::step(float px, float pz, float lookahead, float reach_radius, Vec3& target, float& heading_rad, float& dist_left) {
    target = {px, 0, pz};
    heading_rad = 0.0f;
    dist_left = 0.0f;
    if (path_.pts.empty()) return false;

    const Vec3& last = path_.pts.back();
    dist_left = std::sqrt((last.x - px) * (last.x - px) + (last.z - pz) * (last.z - pz));
    if (dist_left <= reach_radius) {
        path_.clear();
        idx_ = 0;
        return true;
    }

    // Skip waypoints already reached.
    while (idx_ + 1 < path_.pts.size()) {
        const Vec3& w = path_.pts[idx_];
        const float dx = w.x - px, dz = w.z - pz;
        if (dx * dx + dz * dz > 0.7f * 0.7f) break;
        ++idx_;
    }

    // Look ahead along the polyline so the bot turns smoothly instead of pivoting on every waypoint.
    size_t k = idx_;
    float walked = 0.0f;
    float cxp = px, czp = pz;
    while (k + 1 < path_.pts.size()) {
        const Vec3& w = path_.pts[k];
        const float seg = std::sqrt((w.x - cxp) * (w.x - cxp) + (w.z - czp) * (w.z - czp));
        if (walked + seg >= lookahead) break;
        walked += seg;
        cxp = w.x;
        czp = w.z;
        ++k;
    }
    const Vec3& aim = path_.pts[k];
    target = {aim.x, aim.y, aim.z};
    heading_rad = std::atan2(aim.x - px, aim.z - pz);
    return false;
}

}  // namespace nav
