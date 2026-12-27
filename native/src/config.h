#pragma once
#include <cstdint>
#include <string>

struct Config {
    // ---- ESP ----
    bool esp = true;
    bool esp_allies = false;
    bool esp_box = true;
    bool esp_hp = true;
    bool esp_dist = true;
    bool esp_snap = false;
    bool esp_radar = true;
    bool esp_radar_allies = false;
    float radar_range = 60.0f;

    // ---- Aimbot ----
    bool aim = false;
    float aim_fov = 200.0f;        // radius in px at 1080p screen height
    float aim_smooth = 5.0f;       // 1 = instant
    bool aim_vis = false;          // Physics.Raycast visibility check
    bool aim_head = true;          // true: upper head/neck area, false: chest
    float aim_max_dist = 250.0f;
    bool aim_fov_draw = true;

    // ---- Auto-buy ----
    bool buy = false;
    uint32_t buy_mask = 0;
    int buy_interval_ms = 2500;

    // ---- Bot ----
    bool bot = false;              // master switch: navigation + trigger
    bool bot_move = true;
    bool bot_fire = true;
    bool bot_tap = false;          // semi-auto weapons: release the trigger between shots
    bool bot_hunt = true;          // walk toward the last seen enemy
    bool bot_strafe = false;       // sidestep while shooting
    bool bot_retreat = false;      // fall back when HP is low
    float bot_engage_range = 45.0f;
    float bot_fire_angle = 5.0f;   // degrees of camera error allowed before pulling the trigger
    float bot_retreat_hp = 25.0f;
    int bot_repath_ms = 800;
    int bot_stuck_ms = 900;
    int bot_burst_ms = 900;
    int bot_burst_pause_ms = 250;
    int bot_spawn_hold_ms = 0;  // freeze after respawn so the auto-buy can finish

    // ---- Map scan (Physics.Raycast probes feeding the occupancy grid) ----
    bool bot_scan = true;
    int bot_scan_rays = 2;         // probe directions per tick (each costs ~7 raycasts)
    int bot_scan_every = 2;        // ticks between scan bursts
    float bot_scan_range = 22.0f;
    float bot_cell = 1.0f;         // grid cell size, metres
    int bot_grid_radius = 40;      // grid cells from the centre (80 m across)

    // ---- HUD calibration (measured on the device, never hardcoded) ----
    bool joy_set = false;
    float joy_cx = 0, joy_cy = 0, joy_r = 0;
    bool fire_set = false;
    float fire_x = 0, fire_y = 0;
    int fire_tap_ms = 90;
    int fire_tap_period_ms = 140;

    // ---- Telegram ----
    bool tg_enabled = true;
    bool tg_kills = true;
    bool tg_match = true;          // per-match summary (frags / deaths / silver)
    std::string econ_chain;        // silver pointer chain; empty = unknown offset, see econ.h
};

extern Config g_cfg;

std::string own_dir();
std::string own_file(const char* name);
// Neutral names on purpose: "standoff.cfg" / "standoff_tg.txt" were a trivial name-based fingerprint in the app's
// private directory. The old names are still read so existing installs keep their settings.
constexpr const char* kConfigName = "gpm.dat";
constexpr const char* kConfigNameLegacy = "standoff.cfg";
inline std::string config_file_path() { return own_file(kConfigName); }
void config_load();
void config_save();
void config_mark_dirty();
void config_tick();   // call from render thread: saves when dirty (throttled)
