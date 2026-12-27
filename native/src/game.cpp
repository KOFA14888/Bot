#include "game.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <mutex>
#include <string>
#include <unordered_map>

#include "actuate.h"
#include "bot.h"
#include "config.h"
#include "diag.h"
#include "econ.h"
#include "il2cpp.h"
#include "nav.h"
#include "log.h"
#include "mem.h"
#include "offsets.h"
#include "telegram.h"

namespace game {
namespace {

uintptr_t g_base = 0;
std::mutex g_mu;
Snapshot g_snap;
Stats g_stats;

void* g_local = nullptr;
uint64_t g_next_local_scan_ms = 0;
int g_local_misses = 0;
bool g_had_local_state = false;
bool g_was_alive = false;

struct AimDecision {
    bool write = false;
    bool instant = false;   // bot steering snaps; the aimbot keeps aim_smooth
    void* target = nullptr;
    Quat full{0, 0, 0, 1};
    Quat yaw{0, 0, 0, 1};
    float sx = 0, sy = 0;
    float want_yaw_deg = 0, want_pitch_deg = 0;   // same decision in degrees, for the camera probe
};
AimDecision g_aim;

std::unordered_map<void*, float> g_prev_hp;
std::unordered_map<void*, uint64_t> g_last_seen;

// auto-buy
void* g_unf = nullptr;
uint64_t g_next_resolve_ms = 0;
uint64_t g_next_buy_ms = 0;
int g_buy_cursor = 0;
bool g_unf_tried = false;
std::string g_resolve_status = "not tried";
void* g_weapon_ids_klass = nullptr;
bool g_weapon_ids_tried = false;

// one automatic diagnostics report per process (sent once a match is actually running)
bool g_auto_report_done = false;
uint64_t g_auto_report_at = 0;

// cached types
void* g_hpcomp_type = nullptr;
bool g_hpcomp_tried = false;
void* g_lifetime_scope_type = nullptr;
bool g_lifetime_scope_tried = false;
void* g_unf_type = nullptr;
bool g_unf_type_tried = false;

struct BuyItemDef {
    const char* name;
    uint8_t weapon_raw;
};
// weapon_raw == WeaponIds static field offset in the dump (field order in WeaponIds); runtime value is read from
// the class static storage when available, otherwise this constant is used.
const BuyItemDef kBuyItems[] = {
    {"Броня", 0x2C},
    {"Броня + шлем", 0x2D},
    {"AKR", 0x14},
    {"M4A1", 0x13},
    {"AWM", 0x1A},
    {"FnFal", 0x19},
    {"MP7", 0x0E},
    {"P90", 0x0F},
    {"Deagle", 0x08},
    {"USP", 0x06},
    {"HE граната", 0x24},
    {"Дым", 0x25},
    {"Флеш", 0x26},
    {"Молотов", 0x27},
};
constexpr int kBuyCount = int(sizeof(kBuyItems) / sizeof(kBuyItems[0]));

// ---- method call helpers (AAPCS64/IL2CPP ABI, compiled with clang) ----
struct Span {
    void* ptr;
    int64_t len;
};

Vec3 call_wxad(void* cxw) { return reinterpret_cast<Vec3 (*)(void*, const void*)>(g_base + off::cur().kCxwWxad)(cxw, nullptr); }
Quat call_kwts(void* cxw) { return reinterpret_cast<Quat (*)(void*, const void*)>(g_base + off::cur().kCxwKwts)(cxw, nullptr); }
Span call_cjng(void* xvb) { return reinterpret_cast<Span (*)(void*, const void*)>(g_base + off::cur().kXvbCjng)(xvb, nullptr); }
Vec3 call_w2s(void* cam, Vec3 p) { return reinterpret_cast<Vec3 (*)(void*, Vec3, const void*)>(g_base + off::cur().kCameraWorldToScreen)(cam, p, nullptr); }
int call_pixel_w(void* cam) { return reinterpret_cast<int (*)(void*, const void*)>(g_base + off::cur().kCameraPixelWidth)(cam, nullptr); }
int call_pixel_h(void* cam) { return reinterpret_cast<int (*)(void*, const void*)>(g_base + off::cur().kCameraPixelHeight)(cam, nullptr); }
Vec3 call_tr_pos(void* tr) { return reinterpret_cast<Vec3 (*)(void*, const void*)>(g_base + off::cur().kTransformGetPosition)(tr, nullptr); }
bool call_raycast(Vec3 o, Vec3 d, float maxd, int mask) {
    return reinterpret_cast<bool (*)(Vec3, Vec3, float, int, const void*)>(g_base + off::cur().kPhysicsRaycast)(o, d, maxd, mask, nullptr);
}

uint64_t g_last_tick_ns = 0;

uint64_t mono_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

bool obj_is_safe(uint64_t obj, const char* name) {
    uint64_t k = 0;
    if (!safe_read_u64(obj, k) || !k) return false;
    const char* n = il2::klass_name_safe(reinterpret_cast<void*>(k));
    return n && std::strcmp(n, name) == 0;
}

// ---------------------------------------------------------------------------
// local player discovery: FindObjectsOfType(HpComponent) -> +0x48 yzk<cxw> -> cxw*
// ---------------------------------------------------------------------------
void* scan_local_player() {
    if (!g_hpcomp_tried) {
        g_hpcomp_tried = true;
        void* k = il2::g.klass("Axlebolt.Standoff.UI.HUD.dll", "Axlebolt.Standoff.UI.HUD.MVP.PlayerControls.Components", "HpComponent");
        if (k) g_hpcomp_type = il2::g.type_object_of(k);
        LOGI("local scan: HpComponent klass=%p typeObj=%p", k, g_hpcomp_type);
        diag::stage("hpcomp", g_hpcomp_type != nullptr, "klass=%p type=%p", k, g_hpcomp_type);
    }
    if (!g_hpcomp_type) return nullptr;
    auto find_fn = reinterpret_cast<void* (*)(void*, bool, const void*)>(g_base + off::cur().kFindObjectsOfType);
    void* arr = find_fn(g_hpcomp_type, true, nullptr);
    if (!arr) {
        diag::stage("local", false, "FindObjectsOfType(HpComponent) вернул null");
        return nullptr;
    }
    int n = 0;
    if (!safe_read(reinterpret_cast<uintptr_t>(arr) + lay::kArrayMaxLength, &n, 4)) {
        diag::stage("local", false, "массив HpComponent не читается");
        return nullptr;
    }
    if (n <= 0 || n > 128) {
        diag::stage("local", false, "HpComponent в массиве: %d", n);
        return nullptr;
    }
    int with_ref = 0, refs = 0;
    for (int i = 0; i < n; ++i) {
        uint64_t comp = 0;
        if (!safe_read_u64(reinterpret_cast<uintptr_t>(arr) + lay::kArrayElements + size_t(i) * 8, comp) || !comp) continue;
        uint64_t yzk = 0;
        if (!safe_read_u64(comp + off::hpcomp::kPlayerRef, yzk) || !yzk) continue;
        ++with_ref;
        for (uintptr_t o = 0x10; o <= 0x58; o += 8) {
            uint64_t v = 0;
            if (!safe_read_u64(yzk + o, v) || v < 0x100000) continue;
            ++refs;
            if (obj_is_safe(v, "cxw")) {
                diag::stage("local", true, "cxw=%p (HpComponent[%d], yzk+0x%x, всего %d компонентов)",
                            reinterpret_cast<void*>(v), i, unsigned(o), n);
                return reinterpret_cast<void*>(v);
            }
        }
    }
    diag::stage("local", false, "cxw не найден: компонентов %d, с yzk %d, ссылок %d", n, with_ref, refs);
    return nullptr;
}

void* find_xvb(void* world) {
    if (!world) {
        diag::stage("world", false, "cxw.world = null (off::cxw::kWorld)");
        return nullptr;
    }
    const uint64_t k0 = [&] {
        uint64_t k = 0;
        safe_read_u64(reinterpret_cast<uint64_t>(world), k);
        return k;
    }();
    const char* wn = il2::klass_name_safe(reinterpret_cast<void*>(k0));
    char wn_copy[48] = {};
    if (wn) std::snprintf(wn_copy, sizeof wn_copy, "%s", wn);
    if (wn_copy[0] && std::strcmp(wn_copy, "xvb") == 0) {
        diag::stage("world", true, "world сам xvb: %p", world);
        return world;
    }
    for (uintptr_t o = 0x10; o <= 0x80; o += 8) {
        uint64_t v = 0;
        if (!safe_read_u64(reinterpret_cast<uintptr_t>(world) + o, v) || v < 0x100000) continue;
        if (obj_is_safe(v, "xvb")) {
            diag::stage("world", true, "xvb=%p (world+0x%x, world=%p klass=%s)", reinterpret_cast<void*>(v), unsigned(o), world,
                        wn_copy[0] ? wn_copy : "?");
            return reinterpret_cast<void*>(v);
        }
    }
    diag::stage("world", false, "xvb не найден: world=%p klass=%s", world, wn_copy[0] ? wn_copy : "?");
    return nullptr;
}

// ---------------------------------------------------------------------------
// auto-buy
// ---------------------------------------------------------------------------
void* find_unf() {
    if (!g_lifetime_scope_tried) {
        g_lifetime_scope_tried = true;
        void* k = il2::g.klass("VContainer.dll", "VContainer.Unity", "LifetimeScope");
        if (k) g_lifetime_scope_type = il2::g.type_object_of(k);
        LOGI("autobuy: LifetimeScope klass=%p typeObj=%p", k, g_lifetime_scope_type);
    }
    if (!g_unf_type_tried) {
        g_unf_type_tried = true;
        void* k = il2::g.klass("Axlebolt.Standoff.WeaponShop.dll", "", "unf");
        if (k) g_unf_type = il2::g.type_object_of(k);
        LOGI("autobuy: unf klass=%p typeObj=%p", k, g_unf_type);
    }
    // Simple path first: if the shop object is an ordinary scene object, FindObjectsOfType finds it directly and the
    // whole VContainer dance is unnecessary. Only when that returns nothing do we go through LifetimeScope.
    if (g_unf_type) {
        auto find_any = reinterpret_cast<void* (*)(void*, bool, const void*)>(g_base + off::cur().kFindObjectsOfType);
        void* arr = find_any(g_unf_type, true, nullptr);
        int n = 0;
        if (arr && safe_read(reinterpret_cast<uintptr_t>(arr) + lay::kArrayMaxLength, &n, 4) && n > 0 && n <= 256) {
            for (int i = 0; i < n; ++i) {
                uint64_t obj = 0;
                if (!safe_read_u64(reinterpret_cast<uintptr_t>(arr) + lay::kArrayElements + size_t(i) * 8, obj) || !obj) continue;
                if (!obj_is_safe(obj, "unf")) continue;
                g_resolve_status = "магазин найден (сцена)";
                diag::stage("shop", true, "unf=%p (найден в сцене, объектов %d)", reinterpret_cast<void*>(obj), n);
                LOGI("autobuy: unf found in scene %p (objects=%d)", reinterpret_cast<void*>(obj), n);
                return reinterpret_cast<void*>(obj);
            }
            diag::line("shop: FindObjectsOfType(unf) дал %d объект(ов), но класса unf среди них нет", n);
        }
    }
    if (!g_lifetime_scope_type || !g_unf_type) {
        g_resolve_status = "типы не найдены (VContainer/unf)";
        diag::stage("shop", false, "%s (scopeType=%p unfType=%p)", g_resolve_status.c_str(), g_lifetime_scope_type, g_unf_type);
        return nullptr;
    }
    auto find_fn = reinterpret_cast<void* (*)(void*, bool, const void*)>(g_base + off::cur().kFindObjectsOfType);
    void* arr = find_fn(g_lifetime_scope_type, false, nullptr);
    if (!arr) {
        g_resolve_status = "LifetimeScope не найден в сцене";
        diag::stage("shop", false, "%s", g_resolve_status.c_str());
        return nullptr;
    }
    int n = 0;
    if (!safe_read(reinterpret_cast<uintptr_t>(arr) + lay::kArrayMaxLength, &n, 4) || n < 0 || n > 256) {
        g_resolve_status = "нет LifetimeScope";
        diag::stage("shop", false, "%s", g_resolve_status.c_str());
        return nullptr;
    }
    auto try_resolve = reinterpret_cast<bool (*)(void*, void*, void**, const void*)>(g_base + off::cur().kContainerTryResolve);
    int containers = 0;
    for (int i = 0; i < n; ++i) {
        uint64_t scope = 0;
        if (!safe_read_u64(reinterpret_cast<uintptr_t>(arr) + lay::kArrayElements + size_t(i) * 8, scope) || !scope) continue;
        uint64_t container = 0;
        if (!safe_read_u64(scope + off::scope::kContainer, container) || container < 0x100000) continue;
        if (!obj_is_safe(container, "Container")) continue;
        ++containers;
        void* out = nullptr;
        const bool ok = try_resolve(reinterpret_cast<void*>(container), g_unf_type, &out, nullptr);
        if (ok && out && obj_is_safe(reinterpret_cast<uint64_t>(out), "unf")) {
            g_resolve_status = "магазин найден";
            LOGI("autobuy: unf resolved %p (scopes=%d containers=%d)", out, n, containers);
            diag::stage("shop", true, "unf=%p (scopes=%d containers=%d)", out, n, containers);
            return out;
        }
        if (ok && out) {
            const char* on = il2::klass_name_safe(reinterpret_cast<void*>(out));
            char on_copy[48] = {};
            if (on) std::snprintf(on_copy, sizeof on_copy, "%s", on);
            diag::line("shop: TryResolve вернул %p класса «%s» вместо unf", out, on_copy[0] ? on_copy : "?");
        }
    }
    char buf[96];
    std::snprintf(buf, sizeof buf, "unf не найден (scopes=%d, containers=%d)", n, containers);
    g_resolve_status = buf;
    LOGW("autobuy: %s", g_resolve_status.c_str());
    diag::stage("shop", false, "%s", g_resolve_status.c_str());
    return nullptr;
}

void try_autobuy(uint64_t now, bool alive) {
    if (!g_cfg.buy || !alive) {
        diag::stage("buy", !g_cfg.buy, "%s", g_cfg.buy ? "игрок мёртв" : "авто-закупка выключена");
        return;
    }
    {
        const uint32_t mask = g_cfg.buy_mask;
        int selected = 0;
        for (int i = 0; i < kBuyCount; ++i) if (mask & (1u << i)) ++selected;
        diag::stage("buy", selected > 0 && g_unf != nullptr, "выбрано %d предметов, магазин %s, покупок %u", selected,
                    g_unf ? "найден" : "не найден", g_stats.autobuy_calls);
    }
    if (now < g_next_buy_ms) return;
    if (!g_unf) {
        if (now < g_next_resolve_ms) return;
        g_next_resolve_ms = now + 2000;
        g_unf = find_unf();
        g_stats.v2_ready = g_unf != nullptr;
        if (!g_unf) return;
    }
    const uint32_t mask = g_cfg.buy_mask & ((1u << kBuyCount) - 1u);
    if (!mask) return;
    // find the next selected item starting at g_buy_cursor
    for (int step = 0; step < kBuyCount; ++step) {
        const int i = (g_buy_cursor + step) % kBuyCount;
        if (!(mask & (1u << i))) continue;
        const uint8_t raw = buy_item_raw(i);
        g_buy_cursor = i + 1;
        bool wrapped = true;
        for (int k = g_buy_cursor; k < kBuyCount; ++k)
            if (mask & (1u << k)) { wrapped = false; break; }
        if (wrapped) g_buy_cursor = 0;
        if (!raw) break;
        struct WId { uint8_t raw; };
        struct NByte { uint8_t has; uint8_t val; };
        auto buy_fn = reinterpret_cast<void* (*)(void*, WId, NByte, const void*)>(g_base + off::cur().kUnfZxxm);
        buy_fn(g_unf, WId{raw}, NByte{0, 0}, nullptr);
        ++g_stats.autobuy_calls;
        static uint32_t logged = 0;
        if (logged < 6 || (g_stats.autobuy_calls % 40) == 0) {
            ++logged;
            LOGI("autobuy: zxxm(raw=0x%02X %s) sent (call #%u)", raw, kBuyItems[i].name, g_stats.autobuy_calls);
        }
        if (wrapped) g_next_buy_ms = now + uint64_t(g_cfg.buy_interval_ms);
        else g_next_buy_ms = now + 380;
        return;
    }
    g_next_buy_ms = now + 500;
}

// ---------------------------------------------------------------------------
uint8_t resolve_weapon_raw(int idx) {
    const uint8_t fallback = kBuyItems[idx].weapon_raw;
    if (!g_weapon_ids_tried) {
        g_weapon_ids_tried = true;
        void* k = il2::g.klass("Axlebolt.Standoff.Gameplay.Features.Weaponry.dll", "Axlebolt.Standoff.Gameplay.Features.Weaponry.Data", "WeaponIds");
        if (k) g_weapon_ids_klass = k;
        LOGI("WeaponIds klass=%p", k);
    }
    if (g_weapon_ids_klass) {
        uint64_t sf = 0;
        if (safe_read_u64(reinterpret_cast<uintptr_t>(g_weapon_ids_klass) + lay::kClassStaticFields, sf) && sf) {
            uint8_t v = 0;
            if (safe_read(sf + fallback, &v, 1) && v != 0) return v;
        }
    }
    return fallback;
}

}  // namespace

namespace {
std::string& build_status_storage() {
    static std::string s = "не определена";
    return s;
}
}  // namespace

uint64_t file_size_of(const std::string& path) {
    if (path.empty()) return 0;
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return static_cast<uint64_t>(st.st_size);
}

void set_build_status(const char* text) { build_status_storage() = text ? text : "не определена"; }

const std::string& build_status() { return build_status_storage(); }

uint64_t now_ms() { return mono_ns() / 1000000ull; }

void init(uintptr_t libunity_base) { g_base = libunity_base; }

void reset() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_local = nullptr;
    g_had_local_state = false;
    g_was_alive = false;
    g_snap = Snapshot{};
    g_prev_hp.clear();
    g_last_seen.clear();
    g_unf = nullptr;
    g_next_resolve_ms = 0;
    g_next_buy_ms = 0;
    g_buy_cursor = 0;
}

bool snapshot_copy(Snapshot& out) {
    std::lock_guard<std::mutex> lk(g_mu);
    out = g_snap;
    return out.have_local;
}

const Stats& stats() { return g_stats; }

int buy_item_count() { return kBuyCount; }
const char* buy_item_name(int i) { return (i >= 0 && i < kBuyCount) ? kBuyItems[i].name : ""; }
uint8_t buy_item_raw(int i) { return (i >= 0 && i < kBuyCount) ? resolve_weapon_raw(i) : 0; }
bool unf_resolved() { return g_unf != nullptr; }
const char* resolve_status() { return g_resolve_status.c_str(); }

// ---------------------------------------------------------------------------
// Bot runtime: Physics.Raycast probes -> occupancy grid -> brain -> synthetic touch
// ---------------------------------------------------------------------------
nav::Grid g_grid;
bot::Brain g_brain;
BotState g_bot;
MatchInfo g_match;
std::atomic<uint64_t> g_bot_pause_until{0};
uint64_t g_last_fire_ms = 0;
uint64_t g_fire_held_since = 0;
uint64_t g_fire_tap_next = 0;
bool g_fire_holding = false;
Vec3 g_last_enemy_pos{};
bool g_last_enemy_known = false;
uint64_t g_last_enemy_ms = 0;
uint64_t g_bot_ticks = 0;
int g_scan_cursor = 0;
uint64_t g_local_gap_start = 0;

// Re-centres the occupancy grid around the player; a recentre throws the map away, so it is rare and cheap.
void grid_recenter(float x, float z, uint64_t t, bool force) {
    const float span = float(g_cfg.bot_grid_radius) * g_cfg.bot_cell;
    const bool inside = g_grid.valid() && std::fabs(x - g_grid.center_x()) < span * 0.42f && std::fabs(z - g_grid.center_z()) < span * 0.42f;
    if (!force && inside) return;
    g_grid.reset(x, z, g_cfg.bot_grid_radius, g_cfg.bot_cell, uint32_t(t), 6000);
    g_scan_cursor = 0;
    g_brain.invalidate_path();
    LOGI("bot: grid centred at %.1f,%.1f side=%d cell=%.2f", x, z, g_grid.side(), double(g_cfg.bot_cell));
}

// One burst of horizontal probes. Each direction is measured by bisecting the raycast distance so the wall ends up
// in the right cell instead of "somewhere within 22 m".
void scan_step(const Vec3& lpos, uint64_t t) {
    if (!g_cfg.bot_scan || !g_grid.valid()) return;
    g_grid.set_now(uint32_t(t));
    constexpr int kDirs = 32;
    static const float kHeights[2] = {0.55f, 1.35f};
    const int rays = std::clamp(g_cfg.bot_scan_rays, 1, 16);
    const float range = g_cfg.bot_scan_range;
    for (int i = 0; i < rays; ++i) {
        const float ang = 6.28318530718f * float(g_scan_cursor % kDirs) / float(kDirs);
        ++g_scan_cursor;
        const float dx = std::sin(ang), dz = std::cos(ang);
        for (float h : kHeights) {
            const Vec3 o = {lpos.x, lpos.y + h, lpos.z};
            const Vec3 d = {dx, 0.0f, dz};
            ++g_stats.raycasts;
            ++g_bot.probes;
            if (!call_raycast(o, d, range, -1)) {
                g_grid.mark_probe(lpos.x, lpos.z, dx, dz, -1.0f, range);
                continue;
            }
            float lo = 0.0f, hi = range;
            for (int it = 0; it < 6; ++it) {
                const float mid = 0.5f * (lo + hi);
                ++g_stats.raycasts;
                if (call_raycast(o, d, mid, -1)) hi = mid;
                else lo = mid;
            }
            g_grid.mark_probe(lpos.x, lpos.z, dx, dz, hi, range);
        }
    }
}

struct EnemyPick {
    bool found = false;
    const Entity* e = nullptr;
    float err = 999.0f;
};

// Closest enemy that is worth turning to: distance plus a small penalty for being far from the crosshair.
EnemyPick pick_enemy(const std::vector<Entity>& ents, Vec3 fwd, const Vec3& eye, float range, bool need_vis) {
    EnemyPick best;
    float best_score = 1e30f;
    int vis_checks = 0;
    for (const Entity& e : ents) {
        if (!e.enemy || !e.alive) continue;
        if (e.dist > range) continue;
        const Vec3 to = {e.ax - eye.x, e.ay - eye.y, e.az - eye.z};
        const float len = len3(to);
        if (!(len > 0.2f)) continue;
        const float dot = std::clamp(dot3(fwd, to * (1.0f / len)), -1.0f, 1.0f);
        const float err = std::acos(dot) * 57.29577951f;
        const float score = e.dist + err * 0.15f;
        if (score >= best_score) continue;
        if (need_vis && vis_checks < 6 && len > 0.6f) {
            ++vis_checks;
            ++g_stats.raycasts;
            if (call_raycast(eye, to * (1.0f / len), len - 0.35f, -1)) continue;
        }
        best_score = score;
        best.found = true;
        best.e = &e;
        best.err = err;
    }
    return best;
}

void apply_bot_move(bool want, float heading, float power, float cam_yaw) {
    if (!want || !g_cfg.joy_set || !actuate::ready()) {
        actuate::release_move();
        return;
    }
    // The stick is camera relative: pushing "up" walks along the camera forward. Rotate the world heading into
    // that frame and scale it by the calibrated radius.
    const float rel = nav::wrap_pi(heading - cam_yaw);
    const float r = g_cfg.joy_r * std::clamp(power, 0.15f, 1.0f);
    const float x = g_cfg.joy_cx + std::sin(rel) * r;
    const float y = g_cfg.joy_cy - std::cos(rel) * r;
    actuate::move_to(x, y);
}

void apply_bot_fire(bool want, bool tap, uint64_t t) {
    if (!want) {
        if (g_fire_holding) {
            actuate::release_fire();
            g_fire_holding = false;
        }
        g_fire_tap_next = 0;
        return;
    }
    if (!g_cfg.fire_set || !actuate::ready()) return;
    if (!tap) {
        if (!g_fire_holding) {
            actuate::fire_down(g_cfg.fire_x, g_cfg.fire_y);
            g_fire_holding = true;
            g_fire_held_since = t;
            ++g_bot.triggers;
        }
        return;
    }
    if (g_fire_holding) {
        if (t - g_fire_held_since >= uint64_t(g_cfg.fire_tap_ms)) {
            actuate::release_fire();
            g_fire_holding = false;
            g_fire_tap_next = t + uint64_t(g_cfg.fire_tap_period_ms);
        }
        return;
    }
    if (t >= g_fire_tap_next) {
        actuate::fire_down(g_cfg.fire_x, g_cfg.fire_y);
        g_fire_holding = true;
        g_fire_held_since = t;
        ++g_bot.triggers;
    }
}

std::string match_text(uint64_t t) {
    const uint64_t dur = (g_match.end_ms ? g_match.end_ms : t) - g_match.start_ms;
    const uint64_t secs = dur / 1000ull;
    char silver[128];
    if (econ::ready()) {
        std::snprintf(silver, sizeof silver, "%lld (за матч: %+lld)", (long long)econ::silver(), (long long)econ::earned_this_match());
    } else {
        std::snprintf(silver, sizeof silver, "неизвестно — %s", econ::status());
    }
    char buf[640];
    std::snprintf(buf, sizeof buf,
                  "📊 Итог матча\n"
                  "Время: %lluм %lluс\n"
                  "Фраги (локальная оценка): %u\n"
                  "Смерти: %u\n"
                  "Серебро: %s",
                  (unsigned long long)(secs / 60ull), (unsigned long long)(secs % 60ull), g_match.frags, g_match.deaths, silver);
    return std::string(buf);
}

void match_begin(uint64_t t) {
    g_match = MatchInfo{};
    g_match.active = true;
    g_match.start_ms = t;
    econ::match_start(econ::ready() ? econ::silver() : 0);
    LOGI("match: begin");
}

void match_finish(uint64_t t, const char* why) {
    if (!g_match.active) return;
    g_match.active = false;
    g_match.end_ms = t;
    econ::match_end();
    LOGI("match: end (%s) frags=%u deaths=%u", why, g_match.frags, g_match.deaths);
    if (g_cfg.tg_match && g_cfg.tg_enabled) tg::enqueue(match_text(t));
}

void match_on_local_found(uint64_t t) {
    if (!g_match.active) {
        match_begin(t);
    } else if (g_local_gap_start && t > g_local_gap_start + 20000ull) {
        match_finish(t, "игрок пропадал >20 c");
        match_begin(t);
    }
    g_local_gap_start = 0;
}

// Reads the camera orientation the game is actually using: dsj.yagk is the quaternion the aim code writes and the
// gameplay applies, so it is the only honest source for "where am I looking right now".
Quat read_camera_quat(void* lnx, const Quat& fallback) {
    void* dsj = nullptr;
    if (!lnx) return fallback;
    if (!safe_read_ptr(reinterpret_cast<uintptr_t>(lnx) + off::lnx::kDsj, dsj) || !dsj) return fallback;
    Quat q{0, 0, 0, 1};
    if (!safe_read(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kYagk, &q, sizeof q)) return fallback;
    if (!std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) return fallback;
    if (quat_len(q) < 0.5f) return fallback;
    return q;
}

void bot_tick(uint64_t t, void* lnx, const Vec3& lpos, const Vec3& eye, const Quat& body_rot, bool alive, float hp, float max_hp,
              const std::vector<Entity>& ents, AimDecision& dec) {
    ++g_bot_ticks;

    if (!g_cfg.bot) {
        if (g_bot.enabled) {
            actuate::release_all();
            g_fire_holding = false;
            g_brain.reset(t);
            g_bot = BotState{};
            LOGI("bot: off");
        }
        return;
    }

    g_bot.enabled = true;
    if (!actuate::ready()) actuate::ensure_ready();   // rate limited inside
    g_bot.injection_ready = actuate::ready();
    g_bot.joy_ready = g_cfg.joy_set;
    g_bot.fire_ready = g_cfg.fire_set;

    if (t < g_bot_pause_until.load(std::memory_order_relaxed)) {
        g_bot.paused = true;
        g_bot.mode_text = "пауза (касание)";
        actuate::release_all();
        g_fire_holding = false;
        return;
    }
    g_bot.paused = false;

    const Quat cam = read_camera_quat(lnx, body_rot);
    const Vec3 cfwd = quat_forward(cam);
    const float cam_yaw = std::atan2(cfwd.x, cfwd.z);

    bot::Sensors s;
    s.have_local = true;
    s.alive = alive && hp > 0.5f;
    s.pos = lpos;
    s.hp = hp;
    s.max_hp = max_hp;
    s.camera_yaw = cam_yaw;

    const EnemyPick pick = pick_enemy(ents, cfwd, eye, g_cfg.bot_engage_range, g_cfg.aim_vis);
    if (pick.found && s.alive) {
        const Entity& e = *pick.e;
        s.enemy_visible = true;
        s.enemy_feet = {e.x, e.y, e.z};
        s.enemy_aim = {e.ax, e.ay, e.az};
        s.enemy_dist = e.dist;
        s.enemy_hp = e.hp;
        s.aim_error_deg = pick.err;
        g_last_enemy_pos = {e.x, e.y, e.z};
        g_last_enemy_known = true;
        g_last_enemy_ms = t;
    }
    s.last_enemy_known = g_last_enemy_known && t <= g_last_enemy_ms + 8000ull;
    s.last_enemy_pos = g_last_enemy_pos;

    bot::Params bp;
    // Without a calibrated stick / trigger the synthetic touch cannot hit anything, and pretending to move would make
    // the stuck detector poison cells for no reason. Calibration is part of "can move".
    const bool act_ready = actuate::ready();
    bp.move_enabled = g_cfg.bot_move && act_ready && g_cfg.joy_set;
    bp.fire_enabled = g_cfg.bot_fire && act_ready && g_cfg.fire_set;
    bp.weapon_tap = g_cfg.bot_tap;
    bp.hunt = g_cfg.bot_hunt;
    bp.move_while_firing = g_cfg.bot_strafe;
    bp.retreat_enabled = g_cfg.bot_retreat;
    bp.engage_range = g_cfg.bot_engage_range;
    bp.fire_angle_deg = g_cfg.bot_fire_angle;
    bp.retreat_hp = g_cfg.bot_retreat_hp;
    bp.repath_ms = uint32_t(std::max(g_cfg.bot_repath_ms, 100));
    bp.stuck_ms = uint32_t(std::max(g_cfg.bot_stuck_ms, 100));
    bp.burst_ms = uint32_t(std::max(g_cfg.bot_burst_ms, 0));
    bp.burst_pause_ms = uint32_t(std::max(g_cfg.bot_burst_pause_ms, 0));
    bp.spawn_hold_ms = uint32_t(std::max(g_cfg.bot_spawn_hold_ms, 0));
    g_brain.set_params(bp);

    grid_recenter(lpos.x, lpos.z, t, false);
    if (g_cfg.bot_scan && (g_bot_ticks % uint64_t(std::max(g_cfg.bot_scan_every, 1))) == 0) scan_step(lpos, t);

    const bot::Intent in = g_brain.update(s, g_grid, t);

    g_bot.mode = int(in.mode);
    g_bot.mode_text = bot::mode_name(in.mode);
    g_bot.want_move = in.want_move;
    g_bot.want_fire = in.want_fire;
    g_bot.waypoints = g_brain.waypoints();
    g_bot.stuck = g_brain.stuck_count();
    g_bot.dist_to_goal = g_brain.dist_to_goal();
    g_bot.cells_blocked = g_grid.blocked_count();
    g_bot.cells_free = g_grid.free_count();

    // Steering wins over the aimbot only when the aimbot has no target: an enemy on screen is always worth facing.
    if (in.want_face && !dec.write) {
        const float dx = in.face_point.x - eye.x, dy = in.face_point.y - eye.y, dz = in.face_point.z - eye.z;
        const float horiz = std::sqrt(dx * dx + dz * dz);
        if (horiz > 0.05f && std::isfinite(horiz)) {
            const float yaw_deg = std::atan2(dx, dz) * 57.29577951f;
            const float pitch_deg = -std::atan2(dy, horiz) * 57.29577951f;
            dec.write = true;
            dec.instant = true;
            dec.target = nullptr;
            dec.full = quat_euler_pitch_yaw(pitch_deg, yaw_deg);
            dec.yaw = quat_yaw_only(yaw_deg);
        }
    }

    // Stick mapping must use the yaw the camera will have *after* this frame's quaternion write, otherwise a sharp
    // turn makes the bot push the stick in the old direction for one tick and drift off the route.
    float stick_yaw = cam_yaw;
    if (dec.write && dec.instant) {
        const Vec3 dfwd = quat_forward(dec.full);
        stick_yaw = std::atan2(dfwd.x, dfwd.z);
    }
    apply_bot_move(in.want_move, in.move_heading, in.move_power, stick_yaw);
    apply_bot_fire(in.want_fire, in.tap_fire, t);
    if (in.want_fire) g_last_fire_ms = t;
}

// ---------------------------------------------------------------------------
// main-thread tick (hooked lnx.ndem)
// ---------------------------------------------------------------------------
// Closed-loop camera probe: project a ray in every direction and see which one lands in the centre of the screen. The
// result is where the camera actually looks, which is the only honest way to tell whether the aim write took effect -
// the game itself never tells us.
bool measure_camera(void* cam, const Vec3& eye, int sw, int sh, float& yaw_out, float& pitch_out) {
    if (!cam || sw <= 0 || sh <= 0) return false;
    const float cx = float(sw) * 0.5f, cy = float(sh) * 0.5f;
    auto score = [&](float yaw, float pitch, float& dx, float& dy) -> bool {
        const float cp = std::cos(pitch);
        const Vec3 dir = {std::sin(yaw) * cp, std::sin(pitch), std::cos(yaw) * cp};
        const Vec3 s = call_w2s(cam, eye + dir * 25.0f);
        if (!(s.z > 0.05f) || !std::isfinite(s.x) || !std::isfinite(s.y)) return false;
        dx = s.x - cx;
        dy = (float(sh) - s.y) - cy;
        return true;
    };
    float best = 1e30f, by = 0;
    for (int i = 0; i < 48; ++i) {
        const float yaw = -3.14159265f + float(i) * (6.2831853f / 48.0f);
        float dx = 0, dy = 0;
        if (!score(yaw, 0.0f, dx, dy)) continue;
        if (std::fabs(dx) < best) {
            best = std::fabs(dx);
            by = yaw;
        }
    }
    if (best > 1e29f) return false;
    for (float step = 6.2831853f / 96.0f; step > 0.003f; step *= 0.5f) {
        for (int k = -1; k <= 1; k += 2) {
            float dx = 0, dy = 0;
            if (score(by + float(k) * step, 0.0f, dx, dy) && std::fabs(dx) < best) {
                best = std::fabs(dx);
                by += float(k) * step;
            }
        }
    }
    float best_p = 1e30f, bp = 0;
    for (int i = 0; i < 25; ++i) {
        const float pitch = -1.2f + float(i) * (2.4f / 24.0f);
        float dx = 0, dy = 0;
        if (!score(by, pitch, dx, dy)) continue;
        if (std::fabs(dy) < best_p) {
            best_p = std::fabs(dy);
            bp = pitch;
        }
    }
    yaw_out = by;
    pitch_out = bp;
    return true;
}

void on_tick(void* lnx) {
    if (!g_base || !lnx) return;
    const uint64_t t = now_ms();
    ++g_stats.ticks;

    // --- local player discovery (needs the Unity main thread; we are on it) ---
    if (t >= g_next_local_scan_ms) {
        g_next_local_scan_ms = t + 1500;
        void* p = scan_local_player();
        if (p) {
            g_local_misses = 0;
            if (p != g_local) {
                LOGI("local player = %p", p);
                g_local = p;
                g_had_local_state = false;
                g_was_alive = false;
                g_unf = nullptr;  // scope/container may belong to the previous match
                g_next_resolve_ms = 0;
                tg::enqueue("🎮 Игрок найден в матче");
                match_on_local_found(t);
            }
        } else if (g_local) {
            if (++g_local_misses >= 3) {
                LOGI("local player lost");
                if (g_local_gap_start == 0) g_local_gap_start = t;
                g_local = nullptr;
                g_local_misses = 0;
                g_had_local_state = false;
                g_was_alive = false;
                g_unf = nullptr;
                std::lock_guard<std::mutex> lk(g_mu);
                g_snap.have_local = false;
                g_snap.ents.clear();
            }
        }
        g_stats.local_found = g_local != nullptr;
    }

    // Only the local player's lnx drives the rest.
    void* owner = nullptr;
    if (g_local) {
        if (!safe_read_ptr(reinterpret_cast<uintptr_t>(lnx) + off::yul::kOwner, owner) || owner != g_local) {
            static uint64_t last = 0;
            if (t > last + 2000) {
                last = t;
                diag::stage("lnx", false, "lnx=%p owner=%p local=%p (off::yul::kOwner)", lnx, owner, g_local);
            }
            g_aim.write = false;
            return;
        }
        diag::stage("lnx", true, "lnx=%p owner=local=%p", lnx, owner);
    }
    if (!g_local) {
        g_aim.write = false;
        return;
    }

    // dt for smoothing
    const uint64_t ns = mono_ns();
    float dt = g_last_tick_ns ? float(double(ns - g_last_tick_ns) / 1e9) : 0.016f;
    g_last_tick_ns = ns;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.25f) dt = 0.25f;
    (void)dt;

    // --- local data ---
    const Vec3 lpos = call_wxad(g_local);
    uint64_t ydk = 0;
    safe_read_u64(reinterpret_cast<uintptr_t>(g_local) + off::cxw::kHp, ydk);
    float hp = 0, max_hp = 0;
    if (ydk) {
        safe_read(ydk + off::ydk::kHp, &hp, 4);
        safe_read(ydk + off::ydk::kMaxHp, &max_hp, 4);
    }
    uint8_t team = 0;
    safe_read(reinterpret_cast<uintptr_t>(g_local) + off::cxw::kTeam, &team, 1);
    const Quat lrot = call_kwts(g_local);
    const Vec3 lfwd = quat_forward(lrot);
    const float lyaw = std::atan2(lfwd.x, lfwd.z);
    const bool alive = hp > 0.5f;

    // eye position from the camera pivot transforms owned by lnx
    Vec3 eye = {lpos.x, lpos.y + 1.55f, lpos.z};
    {
        uint64_t tr = 0;
        if (safe_read_u64(reinterpret_cast<uintptr_t>(lnx) + off::lnx::kOvrt, tr) && tr) {
            const Vec3 p = call_tr_pos(reinterpret_cast<void*>(tr));
            if (finite3(p) && std::fabs(p.x - lpos.x) < 6 && std::fabs(p.y - lpos.y) < 6 && std::fabs(p.z - lpos.z) < 6) eye = p;
            else {
                uint64_t tr2 = 0;
                if (safe_read_u64(reinterpret_cast<uintptr_t>(lnx) + off::lnx::kUtde, tr2) && tr2) {
                    const Vec3 p2 = call_tr_pos(reinterpret_cast<void*>(tr2));
                    if (finite3(p2) && std::fabs(p2.x - lpos.x) < 6 && std::fabs(p2.y - lpos.y) < 6 && std::fabs(p2.z - lpos.z) < 6) eye = p2;
                }
            }
        }
    }

    diag::stage("player", alive, "pos=(%.1f,%.1f,%.1f) eye=(%.1f,%.1f,%.1f) hp=%.0f/%.0f team=%u yaw=%.0f°", double(lpos.x),
                double(lpos.y), double(lpos.z), double(eye.x), double(eye.y), double(eye.z), double(hp), double(max_hp),
                unsigned(team), double(lyaw * 57.29577951f));

    // camera
    auto get_main = reinterpret_cast<void* (*)(const void*)>(g_base + off::cur().kCameraGetMain);
    void* cam = get_main(nullptr);
    int sw = 0, sh = 0;
    if (cam) {
        sw = call_pixel_w(cam);
        sh = call_pixel_h(cam);
        if (sw <= 0 || sw > 8192 || sh <= 0 || sh > 8192) { sw = 0; sh = 0; }
    }
    diag::stage("camera", cam && sw > 0 && sh > 0, "cam=%p %dx%d", cam, sw, sh);

    // --- world entities ---
    std::vector<Entity> ents;
    ents.reserve(16);
    bool have_world = false;
    if (cam && sw > 0 && sh > 0) {
        uint64_t world = 0;
        safe_read_u64(reinterpret_cast<uintptr_t>(g_local) + off::cxw::kWorld, world);
        void* xvb = find_xvb(reinterpret_cast<void*>(world));
        if (xvb) {
            const Span sp = call_cjng(xvb);
            if (sp.ptr && sp.len > 0 && sp.len < 8192) {
                have_world = true;
                diag::entities_begin();
                const auto elems = reinterpret_cast<const uint64_t*>(sp.ptr);
                for (int64_t i = 0; i < sp.len; ++i) {
                    uint64_t e = 0;
                    if (!safe_read_u64(reinterpret_cast<uintptr_t>(elems + i), e) || e < 0x100000) continue;
                    if (!obj_is_safe(e, "cxw")) continue;
                    if (reinterpret_cast<void*>(e) == g_local) continue;

                    const Vec3 pos = call_wxad(reinterpret_cast<void*>(e));
                    if (!finite3(pos) || std::fabs(pos.x) > 30000 || std::fabs(pos.z) > 30000 || pos.y < -2000 || pos.y > 8000) continue;

                    uint64_t eydk = 0;
                    float ehp = 0, emax = 0;
                    safe_read_u64(e + off::cxw::kHp, eydk);
                    if (eydk) {
                        safe_read(eydk + off::ydk::kHp, &ehp, 4);
                        safe_read(eydk + off::ydk::kMaxHp, &emax, 4);
                    }
                    if (!std::isfinite(ehp) || ehp < -1 || ehp > 100000 || !std::isfinite(emax) || emax < 0 || emax > 100000) continue;
                    uint8_t eteam = 0;
                    safe_read(e + off::cxw::kTeam, &eteam, 1);

                    // World box: a human-sized box around the root position.
                    //
                    // The game's culling bounds (xdz) are only recorded for the report, not used for drawing: on this
                    // build they come back with a tiny Y extent, so the projected box was a wide flat rectangle that
                    // did not fit a player - the "расплющенные боксы" from the screenshot.
                    const Vec3 c = {pos.x, pos.y + 0.95f, pos.z};
                    const Vec3 ex = {0.42f, 0.95f, 0.42f};
                    {
                        uint64_t xdz = 0;
                        if (safe_read_u64(e + off::cxw::kBounds, xdz) && xdz) {
                            Vec3 bc{}, be{};
                            if (safe_read(xdz + off::xdz::kCenter, &bc, 12) && safe_read(xdz + off::xdz::kExtents, &be, 12)) {
                                static int bounds_logged = 0;
                                if (bounds_logged < 4) {
                                    ++bounds_logged;
                                    diag::line("bounds: c=(%.2f,%.2f,%.2f) e=(%.2f,%.2f,%.2f) pos=(%.2f,%.2f,%.2f)", double(bc.x),
                                               double(bc.y), double(bc.z), double(be.x), double(be.y), double(be.z), double(pos.x),
                                               double(pos.y), double(pos.z));
                                }
                            }
                        }
                    }

                    Entity en;
                    en.obj = reinterpret_cast<void*>(e);
                    en.x = pos.x; en.y = pos.y; en.z = pos.z;
                    en.hp = ehp; en.max_hp = emax;
                    en.dist = len3(pos - eye);
                    en.team = eteam;
                    en.enemy = eteam != team;
                    en.alive = ehp > 0.5f;
                    en.ay = c.y + ex.y * (g_cfg.aim_head ? 0.72f : 0.10f);
                    en.ax = c.x;
                    en.az = c.z;
                    // entity yaw (for radar arrow optional)
                    const Quat erot = call_kwts(reinterpret_cast<void*>(e));
                    const Vec3 ef = quat_forward(erot);
                    en.yaw = std::atan2(ef.x, ef.z);

                    // project box corners
                    bool box_ok = true;
                    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
                    for (int ci = 0; ci < 8 && box_ok; ++ci) {
                        const Vec3 corner = {c.x + ((ci & 1) ? ex.x : -ex.x), c.y + ((ci & 2) ? ex.y : -ex.y),
                                             c.z + ((ci & 4) ? ex.z : -ex.z)};
                        const Vec3 s = call_w2s(cam, corner);
                        if (!(s.z > 0.05f) || !std::isfinite(s.x) || !std::isfinite(s.y)) { box_ok = false; break; }
                        const float px = s.x, py = float(sh) - s.y;
                        if (px < minx) minx = px;
                        if (px > maxx) maxx = px;
                        if (py < miny) miny = py;
                        if (py > maxy) maxy = py;
                    }
                    if (box_ok) {
                        const float bw = maxx - minx, bh = maxy - miny;
                        if (bw > 1.0f && bh > 1.0f && bw < float(sw) * 1.6f && bh < float(sh) * 2.5f) {
                            en.on_screen = true;
                            en.x0 = minx; en.y0 = miny; en.x1 = maxx; en.y1 = maxy;
                            en.sx = (minx + maxx) * 0.5f;
                            en.sy = (miny + maxy) * 0.5f;
                        }
                    }
                    if (en.on_screen) {
                        const Vec3 ap = call_w2s(cam, {en.ax, en.ay, en.az});
                        if (ap.z > 0.05f && std::isfinite(ap.x) && std::isfinite(ap.y)) {
                            en.ax_sx = ap.x;
                            en.ax_sy = float(sh) - ap.y;
                        } else {
                            en.ax_sx = en.sx;
                            en.ax_sy = en.y0 + (en.y1 - en.y0) * 0.18f;
                        }
                    }
                    {
                        uint64_t ek = 0;
                        safe_read_u64(e, ek);
                        const char* en_name = il2::klass_name_safe(reinterpret_cast<void*>(ek));
                        char name_copy[40] = "?";
                        if (en_name) std::snprintf(name_copy, sizeof name_copy, "%s", en_name);
                        diag::entity(en.obj, name_copy, en.enemy, en.alive, en.on_screen, en.team, en.dist, en.hp, en.max_hp,
                                     en.on_screen ? en.x1 - en.x0 : 0.0f, en.on_screen ? en.y1 - en.y0 : 0.0f);
                    }
                    ents.push_back(en);
                }
            }
        }
    }
    g_stats.world_found = have_world;
    g_stats.entities = uint32_t(ents.size());
    {
        size_t enemies = 0, onscreen = 0, alive = 0;
        for (const Entity& e : ents) {
            if (e.enemy) ++enemies;
            if (e.on_screen) ++onscreen;
            if (e.alive) ++alive;
        }
        diag::entities_end(int(ents.size()));
        diag::stage("entities", !ents.empty(), "всего %zu, врагов %zu, живых %zu, на экране %zu", ents.size(), enemies, alive, onscreen);
        if ((g_stats.ticks % 120) == 1) {
            diag::line("tick %llu: ents=%zu enemies=%zu onscreen=%zu alive=%d hp=%.0f/%.0f cam=%dx%d",
                       (unsigned long long)g_stats.ticks, ents.size(), enemies, onscreen, int(alive), double(hp),
                       double(max_hp), sw, sh);
        }
    }

    // --- aim target selection (main thread: Unity Physics.Raycast allowed) ---
    AimDecision dec;
    struct AimReason {
        int enemies = 0, in_range = 0, in_fov = 0, blocked = 0;
    } aim_reason;
    const float aim_r = g_cfg.aim_fov * (sh > 0 ? float(sh) / 1080.0f : 1.0f);
    // The bot aims too: with the aimbot switched off it still needs a target decision, just without the FOV limit
    // (it turns to whoever is closest inside its engage range) and with instant convergence.
    const bool aim_manual = g_cfg.aim;
    const bool aim_for_bot = g_cfg.bot && g_cfg.bot_fire;
    if ((aim_manual || aim_for_bot) && cam && sw > 0 && sh > 0 && alive) {
        const float cx = float(sw) * 0.5f, cy = float(sh) * 0.5f;
        const float r2 = aim_r * aim_r;
        float best = 1e30f;
        int best_i = -1;
        int n_enemies = 0, n_range = 0, n_fov = 0, n_blocked = 0;
        for (size_t i = 0; i < ents.size(); ++i) {
            Entity& e = ents[i];
            if (!e.enemy || !e.alive) continue;
            ++n_enemies;
            if (aim_manual && !e.on_screen) continue;
            if (e.dist > (aim_manual ? g_cfg.aim_max_dist : g_cfg.bot_engage_range)) continue;
            ++n_range;
            const float dx = e.ax_sx - cx, dy = e.ax_sy - cy;
            const float d2 = dx * dx + dy * dy;
            if (aim_manual && d2 > r2) continue;
            ++n_fov;
            // Off-screen enemies have no projected aim point yet, so the bot ranks by distance instead.
            const float score = aim_manual ? d2 : e.dist;
            if (g_cfg.aim_vis) {
                ++g_stats.raycasts;
                const Vec3 target = {e.ax, e.ay, e.az};
                const Vec3 dir = norm3(target - eye);
                const float md = e.dist - 0.35f;
                if (md > 0.5f && call_raycast(eye, dir, md, -1)) { ++n_blocked; continue; }  // blocked by world geometry
            }
            if (score < best) { best = score; best_i = int(i); }
        }
        aim_reason = {n_enemies, n_range, n_fov, n_blocked};
        if (best_i >= 0) {
            Entity& e = ents[size_t(best_i)];
            e.is_target = true;
            const float dx = e.ax - eye.x, dy = e.ay - eye.y, dz = e.az - eye.z;
            const float horiz = std::sqrt(dx * dx + dz * dz);
            const float yaw_deg = std::atan2(dx, dz) * 57.29577951f;
            const float pitch_deg = -std::atan2(dy, horiz) * 57.29577951f;
            dec.write = true;
            dec.instant = !aim_manual;   // bot acquisition snaps, the human aimbot keeps its smoothing
            dec.target = e.obj;
            dec.full = quat_euler_pitch_yaw(pitch_deg, yaw_deg);
            dec.yaw = quat_yaw_only(yaw_deg);
            dec.sx = e.ax_sx;
            dec.sy = e.ax_sy;
            dec.want_yaw_deg = yaw_deg;
            dec.want_pitch_deg = pitch_deg;
        }
        diag::stage("aim", dec.write, "врагов %d, в радиусе %d, в FOV %d, за стеной %d, цель %p, радиус %.0f px",
                    aim_reason.enemies, aim_reason.in_range, aim_reason.in_fov, aim_reason.blocked, dec.target, double(aim_r));
        if ((g_stats.ticks % 120) == 1) {
            diag::line("aim: manual=%d for_bot=%d write=%d enemies=%d range=%d fov=%d blocked=%d raycast=%d",
                       int(aim_manual), int(aim_for_bot), int(dec.write), aim_reason.enemies, aim_reason.in_range, aim_reason.in_fov,
                       aim_reason.blocked, int(g_cfg.aim_vis));
        }
    } else {
        static uint64_t last = 0;
        if (t > last + 2000) {
            last = t;
            diag::stage("aim", false, "аим/бот выключены или игрок мёртв (aim=%d bot_fire=%d alive=%d)", int(g_cfg.aim), int(aim_for_bot),
                        int(alive));
        }
    }
    // --- economy (silver chain, if the operator configured one) ---
    econ::tick(t);

    // --- bot (map probes, route, trigger); may take over the camera orientation ---
    bot_tick(t, lnx, lpos, eye, lrot, alive, hp, max_hp, ents, dec);
    {

        diag::stage("bot", g_cfg.bot && g_cfg.joy_set && g_cfg.fire_set,
                    "режим %s, точек %zu, до цели %.1f м, застреваний %u, огонь %d, движение %d",
                    g_bot.mode_text, g_bot.waypoints, double(g_bot.dist_to_goal), g_bot.stuck, int(g_bot.want_fire),
                    int(g_bot.want_move));
    }
    diag::stage("hud", g_cfg.joy_set && g_cfg.fire_set, "джойстик %s (%.0f,%.0f r=%.0f), огонь %s (%.0f,%.0f), инъекция %s",
                g_cfg.joy_set ? "есть" : "нет", double(g_cfg.joy_cx), double(g_cfg.joy_cy), double(g_cfg.joy_r),
                g_cfg.fire_set ? "есть" : "нет", double(g_cfg.fire_x), double(g_cfg.fire_y),
                actuate::ready() ? "готова" : "нет");

    g_aim = dec;

    {
        static uint64_t next_probe = 0;
        static float cam_yaw = 0, cam_pitch = 0;
        static bool cam_ok = false;
        if (cam && t >= next_probe) {
            next_probe = t + 2000;
            cam_ok = measure_camera(cam, eye, sw, sh, cam_yaw, cam_pitch);
            if (cam_ok) {
                const float want = dec.write ? dec.want_yaw_deg : cam_yaw * 57.29577951f;
                float d = want - cam_yaw * 57.29577951f;
                while (d > 180.0f) d -= 360.0f;
                while (d < -180.0f) d += 360.0f;
                diag::stage("aim_effect", !dec.write || std::fabs(d) < 6.0f, "камера yaw=%.0f° pitch=%.0f°, цель %.0f°, ошибка %.0f°",
                            double(cam_yaw * 57.29577951f), double(cam_pitch * 57.29577951f), double(want), double(d));
                diag::line("camera probe: yaw=%.1f° pitch=%.1f° (want %.1f°/%.1f°, write=%d)", double(cam_yaw * 57.29577951f),
                           double(cam_pitch * 57.29577951f), double(dec.want_yaw_deg), double(dec.want_pitch_deg), int(dec.write));
            } else {
                diag::stage("aim_effect", false, "камеру измерить не удалось (w2s не проецирует пробные лучи)");
            }
        }
    }

    // --- one automatic diagnostics report: 45 s after a match is detected, the report is saved and (when Telegram is
    //     configured) sent. The operator does not have to press anything, and the report carries real numbers.
    if (!g_auto_report_done && g_local) {
        if (g_auto_report_at == 0) g_auto_report_at = t + 45000;
        else if (t >= g_auto_report_at) {
            g_auto_report_done = true;
            const char* saved = diag::save();
            diag::line("автоотчёт: %s", saved ? saved : "файл не записался");
            if (tg::enabled()) tg::enqueue("=== автоотчёт мода ===\n" + diag::text());
        }
    }

    // --- events (kills / death / respawn) ---
    if (have_world) {
        for (const Entity& e : ents) {
            if (!e.enemy) continue;
            auto it = g_prev_hp.find(e.obj);
            if (it != g_prev_hp.end() && it->second > 0.5f && e.hp <= 0.5f) {
                // Attribution is an estimate: the mod has no kill-feed offset, so an enemy that dies while we were
                // firing counts as our frag. Telegram says "оценка" for that reason.
                if (t <= g_last_fire_ms + 1500ull && g_match.active) ++g_match.frags;
                if (g_cfg.tg_kills) {
                    char buf[160];
                    std::snprintf(buf, sizeof buf, "☠️ Враг убит (дистанция %d м)", int(e.dist + 0.5f));
                    tg::enqueue(buf);
                }
            }
            g_prev_hp[e.obj] = e.hp;
            g_last_seen[e.obj] = t;
        }
        if ((g_stats.ticks & 0x3F) == 0) {
            for (auto it = g_last_seen.begin(); it != g_last_seen.end();) {
                if (t > it->second + 4000) {
                    g_prev_hp.erase(it->first);
                    it = g_last_seen.erase(it);
                } else ++it;
            }
        }
    }
    if (g_had_local_state) {
        if (g_was_alive && !alive) {
            if (g_match.active) ++g_match.deaths;
            tg::enqueue("💀 Вы погибли");
        }
        else if (!g_was_alive && alive) tg::enqueue("♻️ Возрождение");
    }
    g_had_local_state = true;
    g_was_alive = alive;

    // --- auto-buy (uses the resolved container instance; main thread) ---
    try_autobuy(t, alive);

    // --- publish ---
    {
        std::lock_guard<std::mutex> lk(g_mu);
        Snapshot& s = g_snap;
        ++s.frame;
        s.tick_ms = t;
        s.have_local = true;
        s.alive = alive;
        s.local_obj = g_local;
        s.lx = lpos.x; s.ly = lpos.y; s.lz = lpos.z;
        s.ex = eye.x; s.ey = eye.y; s.ez = eye.z;
        s.yaw = lyaw;
        s.hp = hp; s.max_hp = max_hp;
        s.team = team;
        s.sw = sw; s.sh = sh;
        s.aim_radius_px = aim_r;
        s.aim_active = dec.write;
        s.aim_target = dec.target;
        s.aim_sx = dec.sx;
        s.aim_sy = dec.sy;
        s.unf_found = g_unf != nullptr;
        s.ents = std::move(ents);
    }
}

const BotState& bot_state() { return g_bot; }
const MatchInfo& match() { return g_match; }

void bot_pause(uint32_t ms) {
    // Called from the touch hook thread and from the menu (every frame while it is open). Only the timestamp is
    // published here: the synthetic fingers are released by the game tick, because all JNI/actuator state belongs to
    // that thread. The log line fires on the transition only, otherwise it would spam logcat 60x per second.
    const uint64_t now = now_ms();
    const uint64_t until = now + uint64_t(ms);
    const uint64_t cur = g_bot_pause_until.load(std::memory_order_relaxed);
    const bool already_paused = cur > now;
    if (until > cur) g_bot_pause_until.store(until, std::memory_order_relaxed);
    if (!already_paused) LOGI("bot: pause requested (%u ms)", ms);
}

void bot_reset() {
    const uint64_t t = now_ms();
    actuate::release_all();
    g_fire_holding = false;
    g_brain.reset(t);
    if (g_grid.valid()) g_grid.reset(g_grid.center_x(), g_grid.center_z(), g_cfg.bot_grid_radius, g_cfg.bot_cell, uint32_t(t), 6000);
    g_scan_cursor = 0;
    LOGI("bot: map and route dropped");
}

void match_report_now() {
    const uint64_t t = now_ms();
    if (!g_cfg.tg_enabled) return;
    if (!g_match.active) {
        tg::enqueue("📊 Статистика недоступна: матч не идёт (локальный игрок не найден)");
        return;
    }
    tg::enqueue(match_text(t));
}

bool apply_aim_angles(void* lnx) {
    if (!g_aim.write) return false;
    void* dsj = nullptr;
    if (!safe_read_ptr(reinterpret_cast<uintptr_t>(lnx) + off::lnx::kDsj, dsj) || !dsj) {
        static uint64_t last = 0;
        const uint64_t now = now_ms();
        if (now > last + 2000) {
            last = now;
            diag::stage("aim_dsj", false, "lnx.dsj (off::lnx::kDsj) = %p", dsj);
        }
        return false;
    }
    float sm = g_cfg.aim_smooth;
    if (g_aim.instant) sm = 1.0f;      // bot steering snaps, the aimbot keeps its smoothing
    if (!(sm >= 1.0f)) sm = 1.0f;
    const float alpha = sm <= 1.0f ? 1.0f : (1.0f / sm);
    Quat cur = {0, 0, 0, 1}, cur_yaw = {0, 0, 0, 1};
    safe_read(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kYagk, &cur, sizeof cur);
    safe_read(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kDxrv, &cur_yaw, sizeof cur_yaw);
    if (!std::isfinite(cur.x) || !std::isfinite(cur.y) || !std::isfinite(cur.z) || !std::isfinite(cur.w) || quat_len(cur) < 0.5f)
        cur = {0, 0, 0, 1};
    if (!std::isfinite(cur_yaw.x) || !std::isfinite(cur_yaw.y) || !std::isfinite(cur_yaw.z) || !std::isfinite(cur_yaw.w) ||
        quat_len(cur_yaw) < 0.5f)
        cur_yaw = {0, 0, 0, 1};
    const Quat out = alpha >= 0.999f ? g_aim.full : quat_slerp(cur, g_aim.full, alpha);
    const Quat out_yaw = alpha >= 0.999f ? g_aim.yaw : quat_slerp(cur_yaw, g_aim.yaw, alpha);
    Quat prev = {0, 0, 0, 1}, prev_yaw = {0, 0, 0, 1};
    safe_read(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kYagk, &prev, sizeof prev);
    safe_read(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kDxrv, &prev_yaw, sizeof prev_yaw);
    *reinterpret_cast<Quat*>(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kYagk) = out;
    *reinterpret_cast<Quat*>(reinterpret_cast<uintptr_t>(dsj) + off::dsj::kDxrv) = out_yaw;
    ++g_stats.aim_writes;
    {
        // Is this offset real? A look controller holds a unit quaternion here, and it should be close to the body
        // rotation; if it is garbage, the write goes into untouched memory and the camera never moves.
        const float len_before = quat_len(cur), len_at_dsj = quat_len(prev);
        diag::stage("aim_dsj", len_at_dsj > 0.5f, "dsj=%p, до записи в yagk=(%.2f,%.2f,%.2f,%.2f)|%.2f, yawq|%.2f",
                    dsj, double(prev.x), double(prev.y), double(prev.z), double(prev.w), double(len_at_dsj),
                    double(quat_len(prev_yaw)));
        if (g_stats.aim_writes <= 5 || (g_stats.aim_writes % 200) == 0) {
            diag::line("aim_write #%u: dsj=%p cur=(%.2f,%.2f,%.2f,%.2f)|%.2f want=(%.2f,%.2f,%.2f,%.2f) "
                       "read_before_write=(%.2f,%.2f,%.2f,%.2f)|%.2f yawq|%.2f smooth=%.1f",
                       g_stats.aim_writes, dsj, double(cur.x), double(cur.y), double(cur.z), double(cur.w), double(len_before),
                       double(out.x), double(out.y), double(out.z), double(out.w), double(prev.x), double(prev.y), double(prev.z),
                       double(prev.w), double(len_at_dsj), double(quat_len(prev_yaw)), double(g_cfg.aim_smooth));
        }
    }
    return true;
}

void apply_raw_aim(void* lnx) {
    if (!g_base || !lnx) return;
    reinterpret_cast<void (*)(void*, const void*)>(g_base + off::cur().kLnxXxsp)(lnx, nullptr);
}

}  // namespace game
