#pragma once
// Logging with a runtime and a compile-time off switch.
//
// The tag is the single easiest fingerprint this mod leaves: `adb logcat` is readable by the anti-cheat if it holds
// READ_LOGS, and a process writing "StandoffMod" lines about aim writes is not subtle. Therefore:
//   * MOD_TAG can be overridden at build time (-DMOD_TAG="...") so the tag is not a fixed string in the binary;
//   * -DMOD_SILENT removes every call at compile time (release builds of the injector use this);
//   * stealth::set_log_enabled(false) silences it at runtime (menu switch), which matters because the string
//     literals are still in .rodata either way.
#include <android/log.h>

#include <atomic>

#ifndef MOD_TAG
#define MOD_TAG "imservice"
#endif

extern std::atomic<bool> g_log_enabled;

#if defined(MOD_SILENT)
#define LOGI(...) ((void)0)
#define LOGW(...) ((void)0)
#define LOGE(...) ((void)0)
#else
#define LOGI(...)                                   \
    do {                                            \
        if (g_log_enabled.load(std::memory_order_relaxed)) __android_log_print(ANDROID_LOG_INFO, MOD_TAG, __VA_ARGS__); \
    } while (0)
#define LOGW(...)                                   \
    do {                                            \
        if (g_log_enabled.load(std::memory_order_relaxed)) __android_log_print(ANDROID_LOG_WARN, MOD_TAG, __VA_ARGS__); \
    } while (0)
#define LOGE(...)                                   \
    do {                                            \
        if (g_log_enabled.load(std::memory_order_relaxed)) __android_log_print(ANDROID_LOG_ERROR, MOD_TAG, __VA_ARGS__); \
    } while (0)
#endif
