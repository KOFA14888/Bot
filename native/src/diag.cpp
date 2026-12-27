#include "diag.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

#include "log.h"

namespace diag {
namespace {

constexpr int kStageMax = 24;
constexpr int kEntMax = 16;
constexpr int kLineMax = 120;
constexpr size_t kLineLen = 256;

struct Stage {
    char name[40] = {};
    bool ok = false;
    char detail[300] = {};
    uint64_t hb = 0;    // last time this stage reported
};

struct EntRow {
    void* obj = nullptr;
    char klass[40] = {};
    bool enemy = false, alive = false, on_screen = false;
    uint8_t team = 0;
    float dist = 0, hp = 0, max_hp = 0, bw = 0, bh = 0;
};

std::mutex g_mu;
Stage g_stages[kStageMax];
int g_stage_n = 0;
EntRow g_ents[kEntMax];
int g_ent_n = 0;
int g_ent_total = 0;
std::vector<std::string> g_lines;
uint64_t g_boot_ms = 0;

// The game process owns this directory, so the file can always be written without any permission prompt.
constexpr const char* kPath = "/data/data/com.axlebolt.standoff2/files/standoff_report.txt";
constexpr const char* kPathAlt = "/data/local/tmp/standoff_report.txt";
std::string g_saved_path = kPath;

uint64_t mono_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000ull + uint64_t(ts.tv_nsec) / 1000000ull;
}

void vformat(char* out, size_t cap, const char* fmt, va_list ap) {
    if (cap == 0) return;
    std::vsnprintf(out, cap, fmt, ap);
    out[cap - 1] = '\0';
}

}  // namespace

void stage(const char* name, bool ok, const char* fmt, ...) {
    if (!name) return;
    char detail[300] = {};
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vformat(detail, sizeof detail, fmt, ap);
        va_end(ap);
    }
    std::lock_guard<std::mutex> lk(g_mu);
    for (int i = 0; i < g_stage_n; ++i) {
        if (std::strcmp(g_stages[i].name, name) != 0) continue;
        g_stages[i].ok = ok;
        std::snprintf(g_stages[i].detail, sizeof g_stages[i].detail, "%s", detail);
        g_stages[i].hb = mono_ms();
        return;
    }
    if (g_stage_n >= kStageMax) return;
    Stage& s = g_stages[g_stage_n++];
    std::snprintf(s.name, sizeof s.name, "%s", name);
    s.ok = ok;
    std::snprintf(s.detail, sizeof s.detail, "%s", detail);
    s.hb = mono_ms();
}

void line(const char* fmt, ...) {
    if (!fmt) return;
    char buf[kLineLen];
    va_list ap;
    va_start(ap, fmt);
    vformat(buf, sizeof buf, fmt, ap);
    va_end(ap);
    LOGI("[diag] %s", buf);
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_lines.size() >= size_t(kLineMax)) g_lines.erase(g_lines.begin());
    g_lines.emplace_back(buf);
}

void entities_begin() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_ent_n = 0;
}

void entity(void* obj, const char* klass, bool enemy, bool alive, bool on_screen, uint8_t team, float dist, float hp,
            float max_hp, float bw, float bh) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_ent_n >= kEntMax) return;
    EntRow& r = g_ents[g_ent_n++];
    r.obj = obj;
    std::snprintf(r.klass, sizeof r.klass, "%s", klass ? klass : "?");
    r.enemy = enemy;
    r.alive = alive;
    r.on_screen = on_screen;
    r.team = team;
    r.dist = dist;
    r.hp = hp;
    r.max_hp = max_hp;
    r.bw = bw;
    r.bh = bh;
}

void entities_end(int total) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_ent_total = total;
}

int stage_count() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_stage_n;
}

bool stage_at(int i, const char** name, bool* ok, const char** detail) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (i < 0 || i >= g_stage_n) return false;
    if (name) *name = g_stages[i].name;
    if (ok) *ok = g_stages[i].ok;
    if (detail) *detail = g_stages[i].detail;
    return true;
}

std::string text() {
    std::lock_guard<std::mutex> lk(g_mu);
    std::string out;
    out.reserve(4096);
    char buf[384];
    const uint64_t up = g_boot_ms ? mono_ms() - g_boot_ms : 0;
    std::snprintf(buf, sizeof buf, "=== Standoff mod report ===\nuptime: %llu c\nstages: %d\n\n", (unsigned long long)(up / 1000), g_stage_n);
    out += buf;
    for (int i = 0; i < g_stage_n; ++i) {
        const Stage& s = g_stages[i];
        std::snprintf(buf, sizeof buf, "[%s] %-12s %s\n", s.ok ? "OK " : "FAIL", s.name, s.detail);
        out += buf;
    }
    std::snprintf(buf, sizeof buf, "\nentities: %d (shown %d)\n", g_ent_total, g_ent_n);
    out += buf;
    for (int i = 0; i < g_ent_n; ++i) {
        const EntRow& r = g_ents[i];
        std::snprintf(buf, sizeof buf, "  %p klass=%-16.16s team=%u%s%s%s d=%.1f hp=%.0f/%.0f box=%.0fx%.0f\n", r.obj, r.klass,
                      unsigned(r.team), r.enemy ? " ENEMY" : " ally", r.alive ? "" : " dead", r.on_screen ? "" : " off", double(r.dist),
                      double(r.hp), double(r.max_hp), double(r.bw), double(r.bh));
        out += buf;
    }
    out += "\nlog:\n";
    for (const std::string& l : g_lines) {
        out += "  ";
        out += l;
        out += '\n';
    }
    return out;
}

const char* save() {
    g_boot_ms = g_boot_ms ? g_boot_ms : mono_ms();
    const std::string report = text();
    const char* candidates[2] = {kPath, kPathAlt};
    for (const char* p : candidates) {
        FILE* f = std::fopen(p, "wb");
        if (!f) continue;
        const size_t n = std::fwrite(report.data(), 1, report.size(), f);
        std::fclose(f);
        if (n == report.size()) {
            g_saved_path = p;
            LOGI("report saved to %s (%zu bytes)", p, n);
            return g_saved_path.c_str();
        }
    }
    LOGE("report could not be written (tried %s, %s)", kPath, kPathAlt);
    return nullptr;
}

const char* path() { return g_saved_path.c_str(); }

}  // namespace diag
