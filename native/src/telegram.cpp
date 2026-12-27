#include "telegram.h"

#include <jni.h>
#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

#include "config.h"
#include "log.h"

namespace tg {
namespace {

std::mutex g_mu;
std::condition_variable g_cv;
std::deque<std::string> g_queue;
std::string g_token, g_chat, g_source;
std::string g_status = "not configured";
bool g_loaded = false;
bool g_worker_started = false;
JavaVM* g_vm = nullptr;
uint64_t g_last_send_ms = 0;

uint64_t mono_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000ull + uint64_t(ts.tv_nsec) / 1000000ull;
}

std::string url_encode(const std::string& in) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size() * 3);
    for (unsigned char c : in) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            out.push_back(char(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

void load_file_locked() {
    g_loaded = true;
    g_token.clear();
    g_chat.clear();
    g_source.clear();
    const std::string dir = own_dir();
    std::string paths[7];
    // Neutral names first, the old recognisable ones as a fallback for existing installs.
    paths[0] = dir + "push.txt";
    paths[1] = dir + "standoff_tg.txt";
    // external files dir: /storage/emulated/0/Android/data/<pkg>/files/
    {
        std::string d = dir;  // /data/data/<pkg>/files/
        const std::string key = "/data/data/";
        const std::string suf = "/files/";
        if (d.rfind(key, 0) == 0 && d.size() > key.size() + suf.size() && d.compare(d.size() - suf.size(), suf.size(), suf) == 0) {
            const std::string pkg = d.substr(key.size(), d.size() - key.size() - suf.size());
            paths[2] = "/storage/emulated/0/Android/data/" + pkg + "/files/push.txt";
            paths[3] = "/storage/emulated/0/Android/data/" + pkg + "/files/standoff_tg.txt";
        }
    }
    paths[4] = "/data/local/tmp/push.txt";
    paths[5] = "/data/local/tmp/standoff_tg.txt";
    paths[6] = "/sdcard/push.txt";
    for (int i = 0; i < 7; ++i) {
        if (paths[i].empty()) continue;
        std::ifstream f(paths[i]);
        if (!f) continue;
        std::string line;
        while (std::getline(f, line)) {
            line = trim(line);
            if (line.empty() || line[0] == '#') continue;
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = trim(line.substr(0, eq));
            const std::string v = trim(line.substr(eq + 1));
            if (k == "token") g_token = v;
            else if (k == "chat" || k == "chat_id") g_chat = v;
        }
        if (!g_token.empty() && !g_chat.empty()) {
            g_source = paths[i];
            g_status = "loaded: " + g_source;
            LOGI("telegram: config loaded from %s (token %zu chars, chat %s)", g_source.c_str(), g_token.size(), g_chat.c_str());
            return;
        }
    }
    g_status = "standoff_tg.txt not found";
    LOGW("telegram: standoff_tg.txt not found");
}

bool http_get(const std::string& url, int& code) {
    code = -1;
    if (!g_vm) return false;
    JNIEnv* env = nullptr;
    bool attached = false;
    const jint st = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    } else if (st != JNI_OK || !env) {
        return false;
    }
    bool ok = false;
    jclass c_url = env->FindClass("java/net/URL");
    jclass c_http = env->FindClass("java/net/HttpURLConnection");
    if (c_url && c_http) {
        jmethodID m_init = env->GetMethodID(c_url, "<init>", "(Ljava/lang/String;)V");
        jmethodID m_open = env->GetMethodID(c_url, "openConnection", "()Ljava/net/URLConnection;");
        jstring js = env->NewStringUTF(url.c_str());
        jobject u = (m_init && m_open && js) ? env->NewObject(c_url, m_init, js) : nullptr;
        jobject conn = u ? env->CallObjectMethod(u, m_open) : nullptr;
        if (conn) {
            jmethodID m_method = env->GetMethodID(c_http, "setRequestMethod", "(Ljava/lang/String;)V");
            jmethodID m_ct = env->GetMethodID(c_http, "setConnectTimeout", "(I)V");
            jmethodID m_rt = env->GetMethodID(c_http, "setReadTimeout", "(I)V");
            jmethodID m_cache = env->GetMethodID(c_http, "setUseCaches", "(Z)V");
            jmethodID m_code = env->GetMethodID(c_http, "getResponseCode", "()I");
            jmethodID m_disc = env->GetMethodID(c_http, "disconnect", "()V");
            jstring get = env->NewStringUTF("GET");
            if (m_method && get) env->CallVoidMethod(conn, m_method, get);
            if (m_ct) env->CallVoidMethod(conn, m_ct, 7000);
            if (m_rt) env->CallVoidMethod(conn, m_rt, 9000);
            if (m_cache) env->CallVoidMethod(conn, m_cache, JNI_FALSE);
            if (env->ExceptionCheck()) env->ExceptionClear();
            if (m_code) {
                const jint rc = env->CallIntMethod(conn, m_code);
                if (env->ExceptionCheck()) env->ExceptionClear();
                else { code = rc; ok = (rc == 200); }
            }
            if (m_disc) env->CallVoidMethod(conn, m_disc);
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->DeleteLocalRef(conn);
        }
        if (u) env->DeleteLocalRef(u);
        if (js) env->DeleteLocalRef(js);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (c_url) env->DeleteLocalRef(c_url);
    if (c_http) env->DeleteLocalRef(c_http);
    if (attached) g_vm->DetachCurrentThread();
    return ok;
}

bool send_message(const std::string& text) {
    std::string token, chat;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        token = g_token;
        chat = g_chat;
    }
    if (token.empty() || chat.empty() || !g_vm) return false;
    // Trim overly long messages (Telegram accepts more, but keep URLs short).
    std::string body = text;
    if (body.size() > 900) {
        body.resize(900);
        while (!body.empty() && (static_cast<unsigned char>(body.back()) & 0xC0) == 0x80) body.pop_back();
    }
    const std::string url = "https://api.telegram.org/bot" + token + "/sendMessage?chat_id=" + url_encode(chat) + "&text=" + url_encode(body) +
                            "&disable_web_page_preview=true";
    int code = -1;
    const bool ok = http_get(url, code);
    if (!ok) LOGW("telegram: send failed (http %d)", code);
    return ok;
}

void worker() {
    LOGI("telegram: worker started");
    for (;;) {
        std::string msg;
        {
            std::unique_lock<std::mutex> lk(g_mu);
            g_cv.wait(lk, [] { return !g_queue.empty(); });
            msg = g_queue.front();
            g_queue.pop_front();
            if (msg.empty()) continue;
        }
        if (!g_cfg.tg_enabled) continue;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (g_token.empty() || g_chat.empty()) continue;
        }
        const uint64_t now = mono_ms();
        if (now < g_last_send_ms + 1200) {
            std::this_thread::sleep_for(std::chrono::milliseconds(g_last_send_ms + 1200 - now));
        }
        g_last_send_ms = mono_ms();
        // wait for the JavaVM if the inject hook has not fired yet
        for (int i = 0; i < 100 && !g_vm; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (!g_vm) {
            LOGW("telegram: JavaVM not available, dropping message");
            continue;
        }
        if (send_message(msg)) LOGI("telegram: sent (%zu bytes)", msg.size());
    }
}

}  // namespace

void set_vm(void* java_vm) {
    if (java_vm && !g_vm) {
        g_vm = reinterpret_cast<JavaVM*>(java_vm);
        LOGI("telegram: JavaVM cached %p", g_vm);
        g_cv.notify_all();
    }
}

void init() {
    {
        std::lock_guard<std::mutex> lk(g_mu);
        load_file_locked();
        if (!g_worker_started) {
            g_worker_started = true;
            std::thread(worker).detach();
        }
    }
    if (!g_vm) {
        typedef jint (*GetVMsFn)(JavaVM**, jsize, jsize*);
        void* sym = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
        if (!sym) {
            void* h = dlopen("libart.so", RTLD_NOW);
            if (h) sym = dlsym(h, "JNI_GetCreatedJavaVMs");
        }
        if (sym) {
            auto fn = reinterpret_cast<GetVMsFn>(sym);
            JavaVM* vms[4] = {};
            jsize n = 0;
            if (fn(vms, 4, &n) == JNI_OK && n > 0) set_vm(vms[0]);
        }
        if (!g_vm) LOGW("telegram: JNI_GetCreatedJavaVMs unavailable, waiting for nativeInjectEvent hook");
    }
}

void reload() {
    std::lock_guard<std::mutex> lk(g_mu);
    load_file_locked();
}

bool enabled() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_cfg.tg_enabled && !g_token.empty() && !g_chat.empty();
}

void enqueue(const std::string& text) {
    if (!g_cfg.tg_enabled) return;
    std::lock_guard<std::mutex> lk(g_mu);
    if (g_token.empty() || g_chat.empty()) return;
    // Telegram rejects messages over 4096 characters, and a diagnostics report is longer than that: split it on line
    // boundaries so the operator receives the whole thing instead of an error.
    constexpr size_t kChunk = 3300;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = std::min(text.size(), start + kChunk);
        if (end < text.size()) {
            const size_t nl = text.rfind('\n', end);
            if (nl != std::string::npos && nl > start) end = nl + 1;
        }
        if (g_queue.size() >= 24) g_queue.pop_front();
        g_queue.push_back(text.substr(start, end - start));
        g_cv.notify_one();
        start = end;
    }
}

std::string status_line() {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_token.empty() && !g_chat.empty()) {
        return "OK: chat " + g_chat + " (" + g_source + ")";
    }
    return g_status;
}

}  // namespace tg
