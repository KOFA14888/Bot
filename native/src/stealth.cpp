#include "stealth.h"

#include <dlfcn.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "config.h"
#include "log.h"
#include "telegram.h"

std::atomic<bool> g_log_enabled{true};

namespace stealth {
namespace {

std::string g_module_path;
std::string g_report = "ещё не проверялось";
int g_hooks_installed = 0;
int g_hooks_expected = 0;
UnhookFn g_unhook = nullptr;
bool g_dropped = false;
std::atomic<bool> g_unlinked{false};

// Finds the file this module was loaded from. dladdr on one of our own functions is the only reliable way inside a
// process that was not given its own path (the game chose the name we were loaded under).
std::string find_own_path() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&find_own_path), &info)) return {};
    return info.dli_fname ? std::string(info.dli_fname) : std::string();
}

bool file_exists(const std::string& path) { return !path.empty() && access(path.c_str(), F_OK) == 0; }

// Counts how many lines of /proc/self/maps mention our library. A file-backed mapping is visible by name; after a
// successful unlink the mapping stays but the name is suffixed " (deleted)".
int count_maps_hits(const std::string& needle) {
    int hits = 0;
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        if (needle.size() > 1 && line.find(needle) != std::string::npos) ++hits;
    }
    return hits;
}

std::string build_report() {
    std::ostringstream out;
    out << "Модуль: " << (g_module_path.empty() ? "?" : g_module_path) << "\n";
    if (!g_module_path.empty()) {
        const std::string base = g_module_path.substr(g_module_path.find_last_of('/') + 1);
        out << "Файл на диске: " << (file_exists(g_module_path) ? "есть" : "нет (unlink выполнен)") << "\n";
        out << "Строк в /proc/self/maps с именем: " << count_maps_hits(base) << "\n";
    }
    out << "Инлайн-хуков: " << g_hooks_installed << " из " << g_hooks_expected
        << (g_dropped ? " (сняты вручную)" : "") << "\n";
    out << "Логирование: " << (log_enabled() ? "включено (тег виден в logcat)" : "выключено") << "\n";
    out << "Конфиг: " << config_file_path() << "\n";
    out << "Telegram: " << (tg::enabled() ? "включён (сетевой обмен с api.telegram.org)" : "выключен") << "\n";
    out << "\nЧто остаётся видимым:\n";
    out << " · имя модуля в /proc/self/maps" << (g_unlinked.load() ? " (файл удалён, но маппинг остался)" : "") << "\n";
    out << " · изменённые байты в libunity.so, если клиентский античит хеширует .text\n";
    if (tg::enabled()) out << " · исходящие запросы к api.telegram.org из процесса игры\n";
    out << " · libmain.so отличается от файла в APK, пока не восстановлен\n";
    out << "\nЧего этот экран не обещает: полного обхода античита. ";
    out << "Клиентская проверка целостности кода ловится только снятием хуков (кнопка ниже).";
    return out.str();
}

}  // namespace

void init() {
    g_module_path = find_own_path();
    g_unlinked.store(attempt_unlink());
    g_report = build_report();
    LOGI("stealth: module=%s unlinked=%d", g_module_path.c_str(), int(g_unlinked.load()));
}

bool attempt_unlink() {
    if (g_module_path.empty()) return false;
    if (unlink(g_module_path.c_str()) == 0) return true;
    // EACCES/EPERM/EROFS are expected: the native lib dir belongs to the system. The injector does this with root.
    return false;
}

void set_log_enabled(bool on) { g_log_enabled.store(on, std::memory_order_relaxed); }
bool log_enabled() { return g_log_enabled.load(std::memory_order_relaxed); }

void set_hook_info(int installed, int expected) {
    g_hooks_installed = installed;
    g_hooks_expected = expected;
}

void set_unhook(UnhookFn fn) { g_unhook = fn; }

bool drop_hooks() {
    if (!g_unhook) return false;
    if (g_dropped) return true;
    const bool ok = g_unhook();
    if (ok) {
        g_dropped = true;
        g_hooks_installed = 0;
        g_report = build_report();
        LOGI("stealth: hooks dropped, mod inactive until restart");
    }
    return ok;
}

bool hooks_dropped() { return g_dropped; }

const std::string& report() { return g_report; }

void refresh_report() { g_report = build_report(); }

const std::string& module_path() { return g_module_path; }

}  // namespace stealth
