// Detection surface: what this mod looks like from the outside, and what can honestly be reduced.
//
// There is no such thing as a guaranteed anti-ban here, and this file does not pretend otherwise. What it does:
//   1. *reports* the surfaces a client-side anti-cheat can see (module path in /proc/self/maps, the .so still on
//      disk, inline hooks inside libunity.so, logcat tag, config files, Telegram traffic), so the operator decides;
//   2. performs the reductions that are actually available from inside the process (unlink our own library, drop
//      the hooks on demand, silence logging);
//   3. leaves everything that needs root to the deploy side (randomised library name, delayed restore of the
//      original libmain.so after the process is up, cleanup of /data/local/tmp) - see injector/deploy_adb.py and
//      apk-injector/.
//
// Honest limits, stated up front:
//   * a memory integrity check of libunity.so .text will see the ShadowHook trampolines no matter what we do here;
//     only fewer hooks help, and `drop_hooks()` removes all of them;
//   * comparing the loaded module list against base.apk finds any injected library regardless of its name - the
//     randomised name only defeats string/name-based scans;
//   * restoring libmain.so on disk does not hide the in-memory hook state, it only defeats file-hash checks.
#pragma once
#include <string>

namespace stealth {

// Called once from the bootstrap thread after the hooks are installed: probes the surfaces and tries the unlink.
void init();

// False when logging is disabled (runtime switch, see log.h).
void set_log_enabled(bool on);
bool log_enabled();

// Fills in what only main.cpp knows: how many inline hooks are live and how many were expected.
void set_hook_info(int installed, int expected);

// main.cpp registers the teardown: it must unhook in the safe order and never FreeLibrary (the game still calls
// through the plts we may have rewritten).
using UnhookFn = bool (*)();
void set_unhook(UnhookFn fn);
// Drops every hook. The mod stops working until the game is restarted; that is the point.
bool drop_hooks();
bool hooks_dropped();

// Tries to delete our own .so from the native lib directory while it stays mapped. Requires write permission on
// that directory, which the app UID normally does not have - the injector does it with root after launch.
bool attempt_unlink();

// Multi-line human readable report for the menu (and for logcat on demand).
const std::string& report();
void refresh_report();

// Path of this module as the loader sees it (empty when unknown).
const std::string& module_path();

}  // namespace stealth
