// Diagnostics: what each stage of the mod currently manages to do on the running game build.
//
// Why this exists: the offsets in offsets.h come from a dump, and a wrong one does not crash - it silently returns
// "no objects" or writes a quaternion nobody reads. From a screenshot it is impossible to tell which stage broke, so
// every stage records its state and the report (menu tab + file + Telegram) carries the raw numbers needed to fix it.
#pragma once
#include <cstdint>
#include <string>

namespace diag {

// One pipeline stage: name, whether it works right now, and a short detail (may contain the raw pointers).
void stage(const char* name, bool ok, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

// Rolling log line (kept in memory, mirrored to logcat). Use it for anything that explains a *why*.
void line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Entity table, rewritten every tick. `klass` is the resolved il2cpp class name (or "?").
void entities_begin();
void entity(void* obj, const char* klass, bool enemy, bool alive, bool on_screen, uint8_t team, float dist, float hp,
            float max_hp, float bw, float bh);
void entities_end(int total);

// Full report: stages, entity table, rolling log.
std::string text();

// Iteration for the menu: stage name, whether it works, and its detail string.
int stage_count();
bool stage_at(int i, const char** name, bool* ok, const char** detail);

// Writes the report next to the game's own files (the app can always write there) and returns that path.
const char* save();
const char* path();

}  // namespace diag
