#include "config.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include "log.h"

Config g_cfg;

namespace {
std::atomic<bool> g_dirty{false};
uint64_t g_last_save_ms = 0;

uint64_t mono_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000ull + uint64_t(ts.tv_nsec) / 1000000ull;
}

bool kv_bool(const std::string& v, bool def) {
    if (v == "1" || v == "true" || v == "on") return true;
    if (v == "0" || v == "false" || v == "off") return false;
    return def;
}
}  // namespace

std::string own_dir() {
    char cmd[256] = {0};
    if (FILE* f = std::fopen("/proc/self/cmdline", "r")) {
        std::fread(cmd, 1, sizeof cmd - 1, f);
        std::fclose(f);
    }
    return std::string("/data/data/") + cmd + "/files/";
}

std::string own_file(const char* name) { return own_dir() + name; }

void config_load() {
    std::ifstream f(own_file(kConfigName));
    if (!f) {
        f.open(own_file(kConfigNameLegacy));   // migrate from the old, more recognisable name
        if (!f) return;
    }
    std::string line;
    int n = 0;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq);
        const std::string v = line.substr(eq + 1);
        const float fv = std::strtof(v.c_str(), nullptr);
        if (k == "esp") g_cfg.esp = kv_bool(v, g_cfg.esp);
        else if (k == "esp_allies") g_cfg.esp_allies = kv_bool(v, g_cfg.esp_allies);
        else if (k == "esp_box") g_cfg.esp_box = kv_bool(v, g_cfg.esp_box);
        else if (k == "esp_hp") g_cfg.esp_hp = kv_bool(v, g_cfg.esp_hp);
        else if (k == "esp_dist") g_cfg.esp_dist = kv_bool(v, g_cfg.esp_dist);
        else if (k == "esp_snap") g_cfg.esp_snap = kv_bool(v, g_cfg.esp_snap);
        else if (k == "esp_radar") g_cfg.esp_radar = kv_bool(v, g_cfg.esp_radar);
        else if (k == "esp_radar_allies") g_cfg.esp_radar_allies = kv_bool(v, g_cfg.esp_radar_allies);
        else if (k == "radar_range") g_cfg.radar_range = fv;
        else if (k == "aim") g_cfg.aim = kv_bool(v, g_cfg.aim);
        else if (k == "aim_fov") g_cfg.aim_fov = fv;
        else if (k == "aim_smooth") g_cfg.aim_smooth = fv;
        else if (k == "aim_vis") g_cfg.aim_vis = kv_bool(v, g_cfg.aim_vis);
        else if (k == "aim_head") g_cfg.aim_head = kv_bool(v, g_cfg.aim_head);
        else if (k == "aim_max_dist") g_cfg.aim_max_dist = fv;
        else if (k == "aim_fov_draw") g_cfg.aim_fov_draw = kv_bool(v, g_cfg.aim_fov_draw);
        else if (k == "buy") g_cfg.buy = kv_bool(v, g_cfg.buy);
        else if (k == "buy_mask") g_cfg.buy_mask = uint32_t(std::strtoul(v.c_str(), nullptr, 16));
        else if (k == "buy_interval_ms") g_cfg.buy_interval_ms = int(fv);
        else if (k == "tg_enabled") g_cfg.tg_enabled = kv_bool(v, g_cfg.tg_enabled);
        else if (k == "tg_kills") g_cfg.tg_kills = kv_bool(v, g_cfg.tg_kills);
        else if (k == "tg_match") g_cfg.tg_match = kv_bool(v, g_cfg.tg_match);
        else if (k == "bot") g_cfg.bot = kv_bool(v, g_cfg.bot);
        else if (k == "bot_move") g_cfg.bot_move = kv_bool(v, g_cfg.bot_move);
        else if (k == "bot_fire") g_cfg.bot_fire = kv_bool(v, g_cfg.bot_fire);
        else if (k == "bot_tap") g_cfg.bot_tap = kv_bool(v, g_cfg.bot_tap);
        else if (k == "bot_hunt") g_cfg.bot_hunt = kv_bool(v, g_cfg.bot_hunt);
        else if (k == "bot_strafe") g_cfg.bot_strafe = kv_bool(v, g_cfg.bot_strafe);
        else if (k == "bot_retreat") g_cfg.bot_retreat = kv_bool(v, g_cfg.bot_retreat);
        else if (k == "bot_engage_range") g_cfg.bot_engage_range = fv;
        else if (k == "bot_fire_angle") g_cfg.bot_fire_angle = fv;
        else if (k == "bot_retreat_hp") g_cfg.bot_retreat_hp = fv;
        else if (k == "bot_repath_ms") g_cfg.bot_repath_ms = int(fv);
        else if (k == "bot_stuck_ms") g_cfg.bot_stuck_ms = int(fv);
        else if (k == "bot_burst_ms") g_cfg.bot_burst_ms = int(fv);
        else if (k == "bot_burst_pause_ms") g_cfg.bot_burst_pause_ms = int(fv);
        else if (k == "bot_spawn_hold_ms") g_cfg.bot_spawn_hold_ms = int(fv);
        else if (k == "bot_scan") g_cfg.bot_scan = kv_bool(v, g_cfg.bot_scan);
        else if (k == "bot_scan_rays") g_cfg.bot_scan_rays = int(fv);
        else if (k == "bot_scan_every") g_cfg.bot_scan_every = int(fv);
        else if (k == "bot_scan_range") g_cfg.bot_scan_range = fv;
        else if (k == "bot_cell") g_cfg.bot_cell = fv;
        else if (k == "bot_grid_radius") g_cfg.bot_grid_radius = int(fv);
        else if (k == "joy_set") g_cfg.joy_set = kv_bool(v, g_cfg.joy_set);
        else if (k == "joy_cx") g_cfg.joy_cx = fv;
        else if (k == "joy_cy") g_cfg.joy_cy = fv;
        else if (k == "joy_r") g_cfg.joy_r = fv;
        else if (k == "fire_set") g_cfg.fire_set = kv_bool(v, g_cfg.fire_set);
        else if (k == "fire_x") g_cfg.fire_x = fv;
        else if (k == "fire_y") g_cfg.fire_y = fv;
        else if (k == "fire_tap_ms") g_cfg.fire_tap_ms = int(fv);
        else if (k == "fire_tap_period_ms") g_cfg.fire_tap_period_ms = int(fv);
        else if (k == "econ_chain") g_cfg.econ_chain = v;
        else continue;
        ++n;
    }
    // sanity
    if (g_cfg.radar_range < 15) g_cfg.radar_range = 15;
    if (g_cfg.radar_range > 250) g_cfg.radar_range = 250;
    if (g_cfg.aim_fov < 20) g_cfg.aim_fov = 20;
    if (g_cfg.aim_fov > 800) g_cfg.aim_fov = 800;
    if (g_cfg.aim_smooth < 1) g_cfg.aim_smooth = 1;
    if (g_cfg.aim_smooth > 20) g_cfg.aim_smooth = 20;
    if (g_cfg.aim_max_dist < 20) g_cfg.aim_max_dist = 20;
    if (g_cfg.aim_max_dist > 600) g_cfg.aim_max_dist = 600;
    if (g_cfg.buy_interval_ms < 500) g_cfg.buy_interval_ms = 500;
    if (g_cfg.buy_interval_ms > 10000) g_cfg.buy_interval_ms = 10000;
    if (g_cfg.bot_engage_range < 5) g_cfg.bot_engage_range = 5;
    if (g_cfg.bot_engage_range > 200) g_cfg.bot_engage_range = 200;
    if (g_cfg.bot_fire_angle < 0.5f) g_cfg.bot_fire_angle = 0.5f;
    if (g_cfg.bot_fire_angle > 45) g_cfg.bot_fire_angle = 45;
    if (g_cfg.bot_retreat_hp < 1) g_cfg.bot_retreat_hp = 1;
    if (g_cfg.bot_retreat_hp > 100) g_cfg.bot_retreat_hp = 100;
    if (g_cfg.bot_repath_ms < 200) g_cfg.bot_repath_ms = 200;
    if (g_cfg.bot_repath_ms > 5000) g_cfg.bot_repath_ms = 5000;
    if (g_cfg.bot_stuck_ms < 300) g_cfg.bot_stuck_ms = 300;
    if (g_cfg.bot_stuck_ms > 5000) g_cfg.bot_stuck_ms = 5000;
    if (g_cfg.bot_burst_ms > 5000) g_cfg.bot_burst_ms = 5000;
    if (g_cfg.bot_burst_pause_ms > 3000) g_cfg.bot_burst_pause_ms = 3000;
    if (g_cfg.bot_spawn_hold_ms > 15000) g_cfg.bot_spawn_hold_ms = 15000;
    if (g_cfg.bot_scan_rays < 1) g_cfg.bot_scan_rays = 1;
    if (g_cfg.bot_scan_rays > 16) g_cfg.bot_scan_rays = 16;
    if (g_cfg.bot_scan_every < 1) g_cfg.bot_scan_every = 1;
    if (g_cfg.bot_scan_every > 30) g_cfg.bot_scan_every = 30;
    if (g_cfg.bot_scan_range < 6) g_cfg.bot_scan_range = 6;
    if (g_cfg.bot_scan_range > 60) g_cfg.bot_scan_range = 60;
    if (!(g_cfg.bot_cell > 0.25f) || g_cfg.bot_cell > 4.0f) g_cfg.bot_cell = 1.0f;
    if (g_cfg.bot_grid_radius < 12) g_cfg.bot_grid_radius = 12;
    if (g_cfg.bot_grid_radius > 96) g_cfg.bot_grid_radius = 96;
    if (g_cfg.fire_tap_ms < 20) g_cfg.fire_tap_ms = 20;
    if (g_cfg.fire_tap_ms > 600) g_cfg.fire_tap_ms = 600;
    if (g_cfg.fire_tap_period_ms < g_cfg.fire_tap_ms) g_cfg.fire_tap_period_ms = g_cfg.fire_tap_ms + 30;
    if (g_cfg.joy_set && g_cfg.joy_r < 20.0f) g_cfg.joy_set = false;   // a 0-radius stick cannot be dragged
    if (g_cfg.joy_cx < 0 || g_cfg.joy_cy < 0) g_cfg.joy_set = false;
    LOGI("config loaded: %d keys", n);
}

void config_save() {
    const std::string path = own_file(kConfigName);
    const Config& c = g_cfg;
    std::ofstream f(path, std::ios::trunc);
    if (!f) {
        LOGW("config save failed: %s", path.c_str());
        return;
    }
    f << "esp=" << int(c.esp) << "\n"
      << "esp_allies=" << int(c.esp_allies) << "\n"
      << "esp_box=" << int(c.esp_box) << "\n"
      << "esp_hp=" << int(c.esp_hp) << "\n"
      << "esp_dist=" << int(c.esp_dist) << "\n"
      << "esp_snap=" << int(c.esp_snap) << "\n"
      << "esp_radar=" << int(c.esp_radar) << "\n"
      << "esp_radar_allies=" << int(c.esp_radar_allies) << "\n"
      << "radar_range=" << c.radar_range << "\n"
      << "aim=" << int(c.aim) << "\n"
      << "aim_fov=" << c.aim_fov << "\n"
      << "aim_smooth=" << c.aim_smooth << "\n"
      << "aim_vis=" << int(c.aim_vis) << "\n"
      << "aim_head=" << int(c.aim_head) << "\n"
      << "aim_max_dist=" << c.aim_max_dist << "\n"
      << "aim_fov_draw=" << int(c.aim_fov_draw) << "\n"
      << "buy=" << int(c.buy) << "\n"
      << "buy_mask=" << std::hex << c.buy_mask << std::dec << "\n"
      << "buy_interval_ms=" << c.buy_interval_ms << "\n"
      << "tg_enabled=" << int(c.tg_enabled) << "\n"
      << "tg_kills=" << int(c.tg_kills) << "\n"
      << "tg_match=" << int(c.tg_match) << "\n"
      << "bot=" << int(c.bot) << "\n"
      << "bot_move=" << int(c.bot_move) << "\n"
      << "bot_fire=" << int(c.bot_fire) << "\n"
      << "bot_tap=" << int(c.bot_tap) << "\n"
      << "bot_hunt=" << int(c.bot_hunt) << "\n"
      << "bot_strafe=" << int(c.bot_strafe) << "\n"
      << "bot_retreat=" << int(c.bot_retreat) << "\n"
      << "bot_engage_range=" << c.bot_engage_range << "\n"
      << "bot_fire_angle=" << c.bot_fire_angle << "\n"
      << "bot_retreat_hp=" << c.bot_retreat_hp << "\n"
      << "bot_repath_ms=" << c.bot_repath_ms << "\n"
      << "bot_stuck_ms=" << c.bot_stuck_ms << "\n"
      << "bot_burst_ms=" << c.bot_burst_ms << "\n"
      << "bot_burst_pause_ms=" << c.bot_burst_pause_ms << "\n"
      << "bot_spawn_hold_ms=" << c.bot_spawn_hold_ms << "\n"
      << "bot_scan=" << int(c.bot_scan) << "\n"
      << "bot_scan_rays=" << c.bot_scan_rays << "\n"
      << "bot_scan_every=" << c.bot_scan_every << "\n"
      << "bot_scan_range=" << c.bot_scan_range << "\n"
      << "bot_cell=" << c.bot_cell << "\n"
      << "bot_grid_radius=" << c.bot_grid_radius << "\n"
      << "joy_set=" << int(c.joy_set) << "\n"
      << "joy_cx=" << c.joy_cx << "\n"
      << "joy_cy=" << c.joy_cy << "\n"
      << "joy_r=" << c.joy_r << "\n"
      << "fire_set=" << int(c.fire_set) << "\n"
      << "fire_x=" << c.fire_x << "\n"
      << "fire_y=" << c.fire_y << "\n"
      << "fire_tap_ms=" << c.fire_tap_ms << "\n"
      << "fire_tap_period_ms=" << c.fire_tap_period_ms << "\n"
      << "econ_chain=" << c.econ_chain << "\n";
    LOGI("config saved: %s", path.c_str());
}

void config_mark_dirty() { g_dirty.store(true, std::memory_order_relaxed); }

void config_tick() {
    if (!g_dirty.exchange(false, std::memory_order_relaxed)) return;
    const uint64_t now = mono_ms();
    if (now - g_last_save_ms < 800) {
        g_dirty.store(true, std::memory_order_relaxed);
        return;
    }
    g_last_save_ms = now;
    config_save();
}
