#include "bot.h"

#include <cmath>

namespace bot {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kHalfPi = 1.57079632679489661923f;

inline float dist2d(float ax, float az, float bx, float bz) {
    const float dx = ax - bx, dz = az - bz;
    return std::sqrt(dx * dx + dz * dz);
}

}  // namespace

const char* mode_name(Mode m) {
    switch (m) {
        case Mode::Off: return "выкл";
        case Mode::Buy: return "закупка";
        case Mode::Roam: return "патруль";
        case Mode::Engage: return "бой";
        case Mode::Retreat: return "отход";
    }
    return "?";
}

void Brain::reset(uint64_t now_ms) {
    follow_.reset();
    mode_ = Mode::Off;
    stuck_ = 0;
    last_plan_ms_ = 0;
    have_goal_ = false;
    spawn_ms_ = now_ms;
    fire_start_ms_ = 0;
    fire_pause_until_ms_ = 0;
    fire_latch_ = false;
    was_alive_ = false;
    prev_pos_ms_ = 0;
    dist_left_ = 0.0f;
}

void Brain::invalidate_path() {
    follow_.reset();
    last_plan_ms_ = 0;
}

uint32_t Brain::rng(uint32_t& state) const {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

Intent Brain::make_off() const {
    Intent in;
    in.mode = Mode::Off;
    return in;
}

bool Brain::pick_waypoint(const Sensors& s, nav::Grid& grid, Vec3& out, uint64_t now_ms) {
    (void)now_ms;
    if (!grid.valid()) return false;
    const float rmin = std::max(p_.waypoint_min, 4.0f);
    const float rmax = std::max(p_.waypoint_max, rmin + 2.0f);

    // Hunting: walk to a few metres short of where an enemy was last seen.
    Vec3 hunt{};
    bool use_hunt = false;
    if (p_.hunt && s.last_enemy_known) {
        const float dx = s.pos.x - s.last_enemy_pos.x;
        const float dz = s.pos.z - s.last_enemy_pos.z;
        const float d = std::sqrt(dx * dx + dz * dz);
        if (d > 4.0f) {
            const float k = std::max(d - 7.0f, 0.0f) / d;
            hunt = {s.last_enemy_pos.x + dx * k, s.pos.y, s.last_enemy_pos.z + dz * k};
            use_hunt = true;
        }
    }

    float best = 1e30f;
    bool have = false;
    for (int i = 0; i < 24; ++i) {
        const float ang = float(rng(seed_) % 6283u) * 0.001f;
        const float rad = rmin + (rmax - rmin) * (float(rng(seed_) % 1000u) * 0.001f);
        const float wx = s.pos.x + std::sin(ang) * rad;
        const float wz = s.pos.z + std::cos(ang) * rad;

        int cx = 0, cz = 0;
        if (!grid.world_to_cell(wx, wz, cx, cz)) continue;
        if (grid.at(cx, cz) == nav::Grid::Blocked) continue;
        if (!grid.segment_clear(s.pos.x, s.pos.z, wx, wz)) continue;

        float score = rad * 0.05f;
        if (grid.at(cx, cz) != nav::Grid::Free) score += 6.0f;   // prefer ground the probes confirmed
        if (use_hunt) score += dist2d(wx, wz, hunt.x, hunt.z) * 0.6f;
        if (have && score >= best) continue;
        best = score;
        out = {wx, s.pos.y, wz};
        have = true;
    }
    return have;
}

Intent Brain::update(const Sensors& s, nav::Grid& grid, uint64_t now_ms) {
    Intent in = make_off();

    if (!s.have_local || !s.alive) {
        was_alive_ = false;
        fire_latch_ = false;
        follow_.reset();
        mode_ = Mode::Off;
        prev_pos_ms_ = 0;
        return in;
    }

    if (!was_alive_) {
        was_alive_ = true;
        spawn_ms_ = now_ms;
        follow_.reset();
        stuck_ = 0;
        last_plan_ms_ = 0;
        have_goal_ = false;
        fire_latch_ = false;
        fire_pause_until_ms_ = 0;
        prev_pos_ms_ = 0;
    }

    // ---- spawn / buy window -------------------------------------------------
    if (p_.spawn_hold_ms && now_ms < spawn_ms_ + p_.spawn_hold_ms) {
        mode_ = Mode::Buy;
        in.mode = Mode::Buy;
        if (s.enemy_visible) {
            in.want_face = true;
            in.face_point = s.enemy_aim;
        }
        return in;
    }

    const bool contact = s.enemy_visible && s.enemy_hp > 0.5f && s.enemy_dist <= p_.engage_range;
    const bool retreat = contact && p_.retreat_enabled && s.max_hp > 1.0f && s.hp > 0.0f && s.hp <= p_.retreat_hp;

    // ---- trigger control ----------------------------------------------------
    bool fire = false;
    if ((contact || retreat) && p_.fire_enabled && s.aim_error_deg <= p_.fire_angle_deg) fire = true;
    if (fire) {
        if (!fire_latch_) {
            fire_latch_ = true;
            fire_start_ms_ = now_ms;
        }
        if (p_.burst_ms == 0) {
            fire = now_ms >= fire_pause_until_ms_;
        } else if (now_ms < fire_pause_until_ms_) {
            fire = false;
        } else if (now_ms >= fire_start_ms_ + p_.burst_ms) {
            fire_pause_until_ms_ = now_ms + p_.burst_pause_ms;
            fire_start_ms_ = fire_pause_until_ms_;
            fire = false;
        }
    } else {
        fire_latch_ = false;
    }

    // ---- retreat ------------------------------------------------------------
    if (retreat) {
        mode_ = Mode::Retreat;
        in.mode = Mode::Retreat;
        in.want_face = true;
        in.face_point = s.enemy_aim;
        in.want_fire = fire;
        in.tap_fire = p_.weapon_tap;

        if (p_.move_enabled && (now_ms >= last_plan_ms_ + p_.repath_ms || !follow_.has_path())) {
            last_plan_ms_ = now_ms;
            const float away = std::atan2(s.pos.x - s.enemy_feet.x, s.pos.z - s.enemy_feet.z);
            for (int i = 0; i < 8; ++i) {
                const float step = kHalfPi * 0.5f * float(i);          // 0, 45, -45, 90, ... degrees
                const float ang = away + ((i & 1) ? step : -step);
                const Vec3 goal = {s.pos.x + std::sin(ang) * 8.0f, s.pos.y, s.pos.z + std::cos(ang) * 8.0f};
                nav::Path p = nav::plan(grid, s.pos, goal);
                if (p.ok && !p.pts.empty()) {
                    follow_.set_path(std::move(p));
                    break;
                }
            }
        }
        if (follow_.has_path()) {
            Vec3 target{};
            float heading = 0.0f, left = 0.0f;
            if (!follow_.step(s.pos.x, s.pos.z, p_.lookahead, p_.arrive_radius, target, heading, left)) {
                in.want_move = true;
                in.move_heading = heading;
                in.move_power = 1.0f;
                dist_left_ = left;
            }
        }
        return in;
    }

    // ---- engage -------------------------------------------------------------
    if (contact) {
        mode_ = Mode::Engage;
        in.mode = Mode::Engage;
        in.want_face = true;
        in.face_point = s.enemy_aim;
        in.want_fire = fire;
        in.tap_fire = p_.weapon_tap;

        if (p_.move_while_firing && p_.move_enabled) {
            // Sidestep relative to the camera so the shots stay on target; flip when the ground is blocked.
            float heading = s.camera_yaw + (((now_ms / 900ull) & 1ull) ? kHalfPi : -kHalfPi);
            const float px = s.pos.x + std::sin(heading) * 1.4f;
            const float pz = s.pos.z + std::cos(heading) * 1.4f;
            if (grid.is_blocked(px, pz)) heading += kPi;
            in.want_move = true;
            in.move_heading = heading;
            in.move_power = 0.7f;
        }
        return in;
    }

    // ---- roam / hunt --------------------------------------------------------
    mode_ = Mode::Roam;
    in.mode = Mode::Roam;
    if (!p_.move_enabled) return in;

    // A waypoint is chosen once and then kept: re-rolling the destination on every repath made the bot jitter in
    // place because each new random heading cancelled the previous one. Repathing only re-routes to the same goal.
    const bool enemy_moved = s.last_enemy_known && dist2d(s.last_enemy_pos.x, s.last_enemy_pos.z, planned_enemy_.x, planned_enemy_.z) > 4.0f;
    if (have_goal_ && enemy_moved && !follow_.has_path()) have_goal_ = false;
    if (!have_goal_) {
        if (pick_waypoint(s, grid, goal_, now_ms)) {
            have_goal_ = true;
            planned_enemy_ = s.last_enemy_known ? s.last_enemy_pos : Vec3{};
            follow_.reset();
            last_plan_ms_ = 0;
        } else {
            last_plan_ms_ = now_ms;
        }
    }
    if (have_goal_ && (!follow_.has_path() || now_ms >= last_plan_ms_ + p_.repath_ms)) {
        last_plan_ms_ = now_ms;
        nav::Path p = nav::plan(grid, s.pos, goal_);
        if (p.ok && !p.pts.empty()) {
            follow_.set_path(std::move(p));
        } else {
            have_goal_ = false;   // route impossible; next tick picks a different destination
        }
    }

    if (follow_.has_path()) {
        Vec3 target{};
        float heading = 0.0f, left = 0.0f;
        const bool reached = follow_.step(s.pos.x, s.pos.z, p_.lookahead, p_.arrive_radius, target, heading, left);
        dist_left_ = left;
        if (reached) {
            last_plan_ms_ = 0;
            have_goal_ = false;
        } else {
            in.want_move = true;
            in.move_heading = heading;
            in.move_power = 1.0f;
            in.want_face = true;
            in.face_point = {s.pos.x + std::sin(heading) * 6.0f, s.pos.y + p_.eye_height, s.pos.z + std::cos(heading) * 6.0f};
        }
    }

    // ---- stuck detection ----------------------------------------------------
    if (prev_pos_ms_ == 0) {
        prev_x_ = s.pos.x;
        prev_z_ = s.pos.z;
        prev_pos_ms_ = now_ms;
    } else if (now_ms - prev_pos_ms_ >= p_.stuck_ms) {
        const float moved = dist2d(s.pos.x, s.pos.z, prev_x_, prev_z_);
        if (in.want_move && moved < 0.35f) {
            ++stuck_;
            // The cell we are pushing into is clearly not walkable: poison it for this map generation so the next
            // route bends around it, and drop the route so a new one is planned immediately.
            grid.mark_blocked_point(s.pos.x + std::sin(in.move_heading) * 1.2f, s.pos.z + std::cos(in.move_heading) * 1.2f);
            follow_.reset();
            last_plan_ms_ = 0;
            have_goal_ = false;
            if (stuck_ >= p_.stuck_tries) {
                // Repeated failures: the poisoning may be wrong (a slope, a step-up), so forget the neighbourhood
                // and let the probes repaint it.
                grid.clear_around(s.pos.x, s.pos.z, 2.0f);
                stuck_ = 0;
            }
        } else if (moved > 1.2f) {
            stuck_ = 0;
        }
        prev_x_ = s.pos.x;
        prev_z_ = s.pos.z;
        prev_pos_ms_ = now_ms;
    }

    return in;
}

}  // namespace bot
