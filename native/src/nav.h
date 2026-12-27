// Navigation core: world-space occupancy grid + A* + path follower.
//
// Nothing here touches the game, IL2CPP or Android: the grid is filled by the caller from Physics.Raycast
// probes (game.cpp), and the follower output is turned into camera/movement intent by bot.cpp. That keeps the
// whole planner testable on a PC without a device.
//
// Coordinate convention (same as the rest of the mod): Unity left-handed, +Y up, yaw = atan2(dx, dz).
// The grid lives in the XZ plane; height is handled by scanning probes at several heights above the walk plane.
#pragma once
#include <cstdint>
#include <vector>

#include "structs.h"

namespace nav {

// Occupancy grid in world XZ, cell size in metres, origin re-centred by the caller around the local player.
class Grid {
public:
    enum State : uint8_t { Unknown = 0, Free = 1, Blocked = 2 };

    // radius_cells: the grid covers (2*radius+1)^2 cells around (center_x, center_z).
    // blocked_decay_ms: a Blocked cell that has not been re-confirmed by a ray for that long is forgotten
    // (moving players/props stop polluting the map); 0 = never forget.
    void reset(float center_x, float center_z, int radius_cells, float cell, uint32_t now_ms, uint32_t blocked_decay_ms = 0);

    bool valid() const { return side_ > 0; }
    int side() const { return side_; }
    int radius() const { return radius_; }
    float cell() const { return cell_; }
    float center_x() const { return cx0_; }
    float center_z() const { return cz0_; }

    // Grid <-> world. Cells are indexed [0..side-1] with cell centres half a cell off the corner.
    bool world_to_cell(float x, float z, int& cx, int& cz) const;
    void cell_to_world(int cx, int cz, float& x, float& z) const;

    // State of a cell; Blocked cells whose stamp expired read back as Unknown.
    State at(int cx, int cz) const;
    void set(int cx, int cz, State s);

    void set_now(uint32_t now_ms) { now_ = now_ms; }
    uint32_t now() const { return now_; }

    // Fills one probe result: everything between the probe origin and the hit is walkable, the hit cell is a wall.
    // hit == false means "nothing within max_distance": the whole segment is marked free.
    void mark_probe(float ox, float oz, float dx, float dz, float hit_distance, float max_distance);

    // Directly stamp one world point as blocked / free (used by the stuck detector to poison cells the bot keeps
    // walking into).
    void mark_blocked_point(float x, float z);
    void mark_free_point(float x, float z);
    // Forgets every stamp within radius metres (used when the stuck detector has poisoned cells that turned out
    // to be walkable after all).
    void clear_around(float x, float z, float radius);

    // Sampling helpers used by the planner and by the fire-position check.
    bool is_blocked(float x, float z) const;
    bool is_free(float x, float z) const;
    bool segment_clear(float x0, float z0, float x1, float z1) const;

    size_t blocked_count() const;
    size_t free_count() const;

private:
    State raw_at(int cx, int cz) const { return static_cast<State>(cells_[size_t(cz) * size_t(side_) + size_t(cx)]); }
    void raw_set(int cx, int cz, State s) { cells_[size_t(cz) * size_t(side_) + size_t(cx)] = uint8_t(s); }

    int side_ = 0;
    int radius_ = 0;
    float cell_ = 1.0f;
    float cx0_ = 0, cz0_ = 0;              // world position of the grid centre
    std::vector<uint8_t> cells_;
    std::vector<uint32_t> stamp_;          // per-cell stamp for Blocked state
    uint32_t now_ = 0;
    uint32_t decay_ = 0;
};

struct Path {
    std::vector<Vec3> pts;   // world points at the walk-plane height of the start position
    bool ok = false;
    void clear() { pts.clear(); ok = false; }
};

struct PlanLimits {
    int max_expansions = 12000;
    bool allow_diagonal = true;
    bool forbid_corner_cutting = true;
};

// A* over the grid. Unknown cells are passable with a penalty (the bot must be able to walk through ground it
// has not scanned yet); Blocked cells are walls. When the goal lands inside a wall the nearest passable cell
// within a few metres is used instead. Returns ok=false when no route exists inside max_expansions.
Path plan(const Grid& g, Vec3 from, Vec3 to, const PlanLimits& lim = {});

// Drops waypoints that can be skipped: greedy line-of-sight shortcutting over the grid.
void simplify(const Grid& g, Path& p);

class Follower {
public:
    void reset();
    void set_path(Path p);
    bool has_path() const { return !path_.pts.empty(); }
    const Path& path() const { return path_; }

    // Advances along the path from (px, pz). Returns true when the last waypoint is reached (within reach_radius).
    // Otherwise fills target (lookahead point on the path), heading_rad (atan2(dx,dz) toward it) and dist_left
    // (straight-line distance to the final waypoint).
    bool step(float px, float pz, float lookahead, float reach_radius, Vec3& target, float& heading_rad, float& dist_left);

private:
    Path path_;
    size_t idx_ = 0;
};

// Angle helper shared by the planner, the brain and the glue code.
inline float wrap_pi(float a) {
    const float two_pi = 6.28318530717958647692f;
    a = std::fmod(a + 3.14159265358979323846f, two_pi);
    if (a < 0) a += two_pi;
    return a - 3.14159265358979323846f;
}
inline float angle_diff(float a, float b) { return wrap_pi(a - b); }
inline float deg2rad(float d) { return d * 0.017453292519943295f; }

}  // namespace nav
