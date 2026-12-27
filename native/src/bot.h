// Bot brain: turns a snapshot of the world plus the occupancy grid into intent (walk there, look there, shoot /
// do not shoot). Deliberately free of game/Android dependencies so it can be unit-tested on a PC.
//
// What it can and cannot know: it never reads game internals beyond what game.cpp hands it in Sensors, and it has
// no access to match objectives (bomb site / spawn logic) - those offsets are not part of the confirmed set, so the
// bot roams, hunts last seen enemies and fights. Everything about "why" is written down in HANDOFF.md.
#pragma once
#include <cstdint>

#include "nav.h"
#include "structs.h"

namespace bot {

enum class Mode { Off, Buy, Roam, Engage, Retreat };

const char* mode_name(Mode m);

struct Params {
    bool move_enabled = true;
    bool fire_enabled = true;
    bool weapon_tap = false;         // semi-auto: glue releases the trigger between shots
    bool hunt = true;                // head toward the last seen enemy
    bool move_while_firing = false;  // strafe while shooting (needs the trigger finger free)
    bool retreat_enabled = false;
    float engage_range = 45.0f;
    float fire_angle_deg = 5.0f;     // fire only when the camera is this close to the aim point
    float retreat_hp = 25.0f;
    float lookahead = 4.5f;
    float arrive_radius = 0.9f;
    float waypoint_min = 10.0f;
    float waypoint_max = 26.0f;
    float eye_height = 1.55f;
    uint32_t repath_ms = 800;
    uint32_t stuck_ms = 900;
    uint32_t burst_ms = 900;
    uint32_t burst_pause_ms = 250;
    uint32_t spawn_hold_ms = 0;      // freeze after (re)spawn so the auto-buy can run
    uint32_t hunt_memory_ms = 8000;
    uint32_t stuck_tries = 3;
};

struct Sensors {
    bool alive = false;
    bool have_local = false;
    Vec3 pos{};                      // feet position
    float hp = 0, max_hp = 0;
    float camera_yaw = 0;            // radians, yaw currently applied to the camera
    bool enemy_visible = false;
    Vec3 enemy_feet{};
    Vec3 enemy_aim{};
    float enemy_dist = 0;
    float enemy_hp = 0;
    float aim_error_deg = 999.0f;    // camera forward vs direction to enemy_aim
    bool last_enemy_known = false;
    Vec3 last_enemy_pos{};
    float dt = 0.05f;
};

struct Intent {
    Mode mode = Mode::Off;
    bool want_move = false;
    float move_heading = 0.0f;       // world heading (atan2(dx,dz)) the stick should push toward
    float move_power = 1.0f;         // 0..1
    bool want_face = false;
    Vec3 face_point{};               // world point to look at
    bool want_fire = false;
    bool tap_fire = false;
};

class Brain {
public:
    void set_params(const Params& p) { p_ = p; }
    const Params& params() const { return p_; }

    // Call when the bot is (re)enabled: clears the route and the burst state, stamps the spawn hold window.
    void reset(uint64_t now_ms);
    void invalidate_path();

    Intent update(const Sensors& s, nav::Grid& grid, uint64_t now_ms);

    Mode mode() const { return mode_; }
    uint32_t stuck_count() const { return stuck_; }
    size_t waypoints() const { return follow_.path().pts.size(); }
    float dist_to_goal() const { return dist_left_; }

private:
    Intent make_off() const;
    bool pick_waypoint(const Sensors& s, nav::Grid& grid, Vec3& out, uint64_t now_ms);
    uint32_t rng(uint32_t& state) const;

    Params p_{};
    nav::Follower follow_{};
    Mode mode_ = Mode::Off;
    uint32_t stuck_ = 0;
    uint64_t last_plan_ms_ = 0;
    uint64_t spawn_ms_ = 0;
    uint64_t fire_start_ms_ = 0;
    uint64_t fire_pause_until_ms_ = 0;
    bool was_alive_ = false;
    bool fire_latch_ = false;
    float prev_x_ = 0, prev_z_ = 0;
    uint64_t prev_pos_ms_ = 0;
    Vec3 planned_enemy_{};
    Vec3 goal_{};
    bool have_goal_ = false;
    float dist_left_ = 0.0f;
    uint32_t seed_ = 0x9E3779B9u;
};

}  // namespace bot
