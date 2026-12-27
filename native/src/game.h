#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "structs.h"

namespace game {

struct Entity {
    void* obj = nullptr;
    float x = 0, y = 0, z = 0;           // root position
    float ax = 0, ay = 0, az = 0;        // aim point (world)
    float hp = 0, max_hp = 0;
    float dist = 0;
    float yaw = 0;
    uint8_t team = 0;
    bool enemy = false;
    bool alive = false;
    bool on_screen = false;
    bool is_target = false;
    float sx = 0, sy = 0;                // box center (top-left pixel coords)
    float ax_sx = 0, ax_sy = 0;          // aim point on screen (top-left pixel coords)
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // screen box
};

struct Snapshot {
    uint64_t frame = 0;
    uint64_t tick_ms = 0;
    bool have_local = false;
    bool alive = false;
    void* local_obj = nullptr;
    float lx = 0, ly = 0, lz = 0;
    float ex = 0, ey = 0, ez = 0;   // eye / camera position
    float yaw = 0;                  // local player yaw (radians)
    float hp = 0, max_hp = 0;
    uint8_t team = 0;
    int sw = 0, sh = 0;
    float aim_radius_px = 0;
    bool aim_active = false;
    void* aim_target = nullptr;
    float aim_sx = 0, aim_sy = 0;
    bool unf_found = false;
    std::vector<Entity> ents;
};

struct Stats {
    uint64_t ticks = 0;
    uint64_t frames = 0;
    uint32_t entities = 0;
    uint32_t raycasts = 0;
    uint32_t autobuy_calls = 0;
    uint32_t aim_writes = 0;
    bool local_found = false;
    bool world_found = false;
    bool v2_ready = false;
};

struct BotState {
    bool enabled = false;
    int mode = 0;                     // bot::Mode
    const char* mode_text = "выкл";
    bool want_move = false;
    bool want_fire = false;
    bool paused = false;              // held off by a real touch or by the menu
    float dist_to_goal = 0;
    size_t waypoints = 0;
    uint32_t stuck = 0;
    size_t cells_blocked = 0;
    size_t cells_free = 0;
    uint32_t probes = 0;
    uint32_t triggers = 0;
    bool injection_ready = false;
    bool joy_ready = false;
    bool fire_ready = false;
};

struct MatchInfo {
    bool active = false;
    uint64_t start_ms = 0;
    uint64_t end_ms = 0;
    uint32_t frags = 0;      // local estimate (enemy died while we were firing)
    uint32_t deaths = 0;
};

// Stores the libunity.so base (bootstrap thread, before any hook can fire).
void init(uintptr_t libunity_base);
// Called from the hooked lnx.ndem (main thread) with the lnx instance.
void on_tick(void* lnx);
// Writes the smoothed aim quaternions into lnx.dsj if an aim decision is pending. Returns true when written.
bool apply_aim_angles(void* lnx);
// Invokes the original lnx.xxsp to apply dsj to the transforms right now.
void apply_raw_aim(void* lnx);

const BotState& bot_state();
const MatchInfo& match();
// Called from the touch hook when a real finger appears: drops the synthetic fingers and holds the bot off briefly.
void bot_pause(uint32_t ms);
// Menu action: forget the route and the scanned map, release the synthetic fingers.
void bot_reset();
// Menu action: send the current match summary to Telegram right now.
void match_report_now();
bool snapshot_copy(Snapshot& out);
const Stats& stats();
void reset();
uint64_t now_ms();

// Size of a file the game has mapped (0 when it cannot be stat'ed). Used to identify the libunity.so build.
uint64_t file_size_of(const std::string& path);
// Human readable build identity ("Standoff 2 1.2.0 ..." or "неизвестная сборка"), shown in the menu and the log.
void set_build_status(const char* text);
const std::string& build_status();

// Auto-buy items
int buy_item_count();
const char* buy_item_name(int i);
uint8_t buy_item_raw(int i);
bool unf_resolved();
const char* resolve_status();

}  // namespace game
