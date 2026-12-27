// Standoff 2 1.2.0 internal native mod (ARM64, IL2CPP).
// Hooks: lnx.ndem (player module tick, main thread) -> world scan / ESP snapshot / aimbot / auto-buy,
//        nativeInjectEvent (touch) -> ImGui menu input, eglSwapBuffers -> ImGui rendering.
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <dlfcn.h>
#include <jni.h>
#include <link.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

#include "actuate.h"
#include "backends/imgui_impl_opengl3.h"
#include "config.h"
#include "diag.h"
#include "esp.h"
#include "game.h"
#include "il2cpp.h"
#include "imgui.h"
#include "log.h"
#include "menu.h"
#include "offsets.h"
#include "shadowhook.h"
#include "stealth.h"
#include "telegram.h"
#include "touch.h"

namespace {

uintptr_t g_base = 0;

// Hook handles live at namespace scope so the stealth teardown can drop them at runtime.
void* g_h_swap = nullptr;
void* g_h_inject = nullptr;
void* g_h_ndem = nullptr;

void (*orig_ndem)(void*, const void*) = nullptr;
EGLBoolean (*orig_swap)(EGLDisplay, EGLSurface) = nullptr;
jboolean (*orig_inject)(JNIEnv*, jobject, jobject, jint) = nullptr;

bool find_unity(uintptr_t& base, uint64_t& extent, std::string& path) {
    struct Ctx {
        uintptr_t* base;
        uint64_t* extent;
        std::string* path;
        bool found;
    } ctx{&base, &extent, &path, false};
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* p) -> int {
            auto* c = static_cast<Ctx*>(p);
            const char* n = info->dlpi_name;
            if (!n) return 0;
            const size_t ln = std::strlen(n);
            const char* suf = "/libunity.so";
            const size_t lf = std::strlen(suf);
            if (ln < lf || std::strcmp(n + ln - lf, suf) != 0) return 0;
            *c->base = info->dlpi_addr;
            *c->path = n;
            uint64_t ext = 0;
            for (int i = 0; i < info->dlpi_phnum; ++i)
                if (info->dlpi_phdr[i].p_type == PT_LOAD) ext = std::max<uint64_t>(ext, info->dlpi_phdr[i].p_vaddr + info->dlpi_phdr[i].p_memsz);
            *c->extent = ext;
            c->found = true;
            return 1;
        },
        &ctx);
    return ctx.found;
}

bool bytes_match(uint32_t rva, const uint8_t* expect, size_t n) {
    if (!g_base) return false;
    return std::memcmp(reinterpret_cast<const void*>(g_base + rva), expect, n) == 0;
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
// Sink handed to actuate: the bot's synthetic MotionEvents travel through the very same path as real ones.
bool actuate_sink(JNIEnv* env, jobject thiz, jobject ev, jint flags) {
    if (!orig_inject) return false;
    return orig_inject(env, thiz, ev, flags) == JNI_TRUE;
}

// Stealth teardown: removes every inline hook and stops synthetic input. The module stays loaded on purpose - the
// game may still branch through the trampolines that were just restored, and FreeLibrary on a live patch is how you
// get a crash instead of a clean detach.
bool unhook_hooks() {
    bool ok = true;
    actuate::release_all();
    if (g_h_inject) {
        ok = shadowhook_unhook(g_h_inject) == 0 && ok;
        g_h_inject = nullptr;
    }
    if (g_h_ndem) {
        ok = shadowhook_unhook(g_h_ndem) == 0 && ok;
        g_h_ndem = nullptr;
    }
    if (g_h_swap) {
        ok = shadowhook_unhook(g_h_swap) == 0 && ok;
        g_h_swap = nullptr;
    }
    LOGI("stealth: unhook result %d", int(ok));
    return ok;
}

// Real fingers detected by the touch hook are handled here: HUD calibration first, then the bot safety pause.
void on_real_touch(int kind, float x, float y) {
    if (actuate::calib_active()) {
        actuate::calib_feed(kind, x, y);
        return;
    }
    if (kind == 0 && g_cfg.bot && !menu::g_menu.open) game::bot_pause(1500);
}

void hk_ndem(void* self, const void* mi) {
    // Order matters. The original first: it consumes the touch input and writes the view angles the player asked for.
    // Writing our quaternions *before* it meant the game overwrote them in the same frame - the aimbot looked alive
    // (writes counter grew) and did nothing on screen. So: run the game, take the snapshot, then overwrite the angles
    // and push them into the transforms with xxsp().
    orig_ndem(self, mi);
    game::on_tick(self);
    if (game::apply_aim_angles(self)) game::apply_raw_aim(self);
}

jboolean hk_inject(JNIEnv* env, jobject thiz, jobject ev, jint flags) {
    static std::atomic<bool> vm_saved{false};
    if (!vm_saved.load(std::memory_order_relaxed)) {
        JavaVM* vm = nullptr;
        if (env && env->GetJavaVM(&vm) == JNI_OK && vm) {
            tg::set_vm(vm);
            actuate::set_vm(vm);
            vm_saved.store(true, std::memory_order_relaxed);
        }
    }
    if (!actuate::status().have_thiz && env && thiz) {
        jobject ref = env->NewGlobalRef(thiz);
        if (ref) {
            actuate::set_thiz(ref);
            LOGI("actuate: UnityPlayer captured from nativeInjectEvent");
        }
    }
    if (touch::g_touch.on_event(env, ev)) return JNI_TRUE;
    return orig_inject(env, thiz, ev, flags);
}

// ---------------------------------------------------------------------------
// ImGui overlay (render thread = the thread that calls eglSwapBuffers)
// ---------------------------------------------------------------------------
EGLContext g_ctx = EGL_NO_CONTEXT;
bool g_imgui_ready = false;
bool g_bg_list_ready = false;
uint64_t g_last_frame_ns = 0;
float g_fps = 0.0f;

void shutdown_imgui() {
    if (!g_imgui_ready) return;
    ImGui_ImplOpenGL3_Shutdown();
    ImGui::DestroyContext();
    g_imgui_ready = false;
    g_bg_list_ready = false;
}

bool init_imgui(float height) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    menu::apply_style();

    float font_size = std::max(15.0f, height / 34.0f);
    if (font_size > 42.0f) font_size = 42.0f;
    ImFont* font = nullptr;
    const char* paths[] = {"/system/fonts/Roboto-Regular.ttf", "/system/fonts/RobotoStatic-Regular.ttf", "/system/fonts/DroidSans.ttf",
                           "/system/fonts/NotoSans-Regular.ttf"};
    for (const char* path : paths) {
        if (access(path, R_OK) != 0) continue;
        ImFontConfig fc;
        fc.SizePixels = font_size;
        fc.OversampleH = 2;
        fc.OversampleV = 2;
        font = io.Fonts->AddFontFromFileTTF(path, font_size, &fc, io.Fonts->GetGlyphRangesCyrillic());
        if (font) {
            LOGI("imgui font: %s @ %.1f", path, font_size);
            break;
        }
    }
    if (!font) {
        ImFontConfig fc;
        fc.SizePixels = font_size;
        font = io.Fonts->AddFontDefault(&fc);
    }
    if (!ImGui_ImplOpenGL3_Init("#version 300 es")) {
        ImGui::DestroyContext();
        return false;
    }
    g_imgui_ready = true;
    g_bg_list_ready = false;
    LOGI("ImGui ready (GL_VERSION=%s)", reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    return true;
}

void render_overlay(EGLDisplay d, EGLSurface s) {
    static uint32_t frames = 0;
    ++frames;
    EGLint w = 0, h = 0;
    if (!eglQuerySurface(d, s, EGL_WIDTH, &w) || !eglQuerySurface(d, s, EGL_HEIGHT, &h) || w <= 0 || h <= 0) {
        if (frames == 1 || frames % 600 == 0) LOGW("swap #%u: eglQuerySurface failed (w=%d h=%d)", frames, w, h);
        return;
    }
    const EGLContext ctx = eglGetCurrentContext();
    if (ctx == EGL_NO_CONTEXT) return;
    if (ctx != g_ctx) {
        shutdown_imgui();
        g_ctx = ctx;
        LOGI("swap #%u: new EGL context %p, surface %dx%d", frames, ctx, w, h);
    }
    if (!g_imgui_ready) {
        if (!init_imgui(float(h))) return;
    }

    const uint64_t now_ns = game::now_ms() * 1000000ull;
    float dt = g_last_frame_ns ? float(double(now_ns - g_last_frame_ns) / 1e9) : 0.016f;
    g_last_frame_ns = now_ns;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.25f) dt = 0.25f;
    g_fps = g_fps > 0.0f ? g_fps * 0.9f + (1.0f / dt) * 0.1f : 1.0f / dt;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(w), float(h));
    io.DeltaTime = dt;

    // A short tap can deliver MotionEvent DOWN and UP inside one frame. ImGui resolves hover and clicks per frame, so
    // applying both at once (and then moving the pointer away) makes the tap land nowhere: the widget is never hovered
    // while the button is down. That is why the top tab row felt dead. The UP is therefore deferred to the next frame,
    // which costs 1 frame of latency and makes every tap consistent.
    static bool pending_up = false;
    static float pending_up_x = 0.0f, pending_up_y = 0.0f;
    if (pending_up) {
        io.AddMousePosEvent(pending_up_x, pending_up_y);
        io.AddMouseButtonEvent(0, false);
        pending_up = false;
    }

    for (const touch::Event& e : touch::g_touch.drain()) {
        if (e.kind == touch::Event::Toggle) {
            menu::g_menu.toggle();
            pending_up = false;
            io.AddMouseButtonEvent(0, false);
            if (!menu::g_menu.open) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // no stale hover on the game HUD
            continue;
        }
        io.AddMousePosEvent(e.x, e.y);
        if (e.kind == touch::Event::Down) {
            io.AddMouseButtonEvent(0, true);
        } else if (e.kind == touch::Event::Up) {
            // keep the button down for the rest of this frame; the release lands at the top of the next one
            pending_up = true;
            pending_up_x = e.x;
            pending_up_y = e.y;
        }
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();

    const uint64_t now = game::now_ms();
    menu::g_menu.draw(float(w), float(h), g_fps, now);
    if (menu::g_menu.has_capture) {
        const touch::Rect r = menu::g_menu.capture;
        touch::g_touch.set_capture_rects(&r, 1);
    } else {
        touch::g_touch.set_capture_rects(nullptr, 0);
    }
    touch::g_touch.set_toggle(menu::g_menu.toggle_x, menu::g_menu.toggle_y, menu::g_menu.toggle_r, menu::g_menu.toggle_visible);

    game::Snapshot snap;
    const bool have_snap = game::snapshot_copy(snap);
    if (have_snap) esp::draw(float(w), float(h), snap, g_cfg);

    config_tick();

    ImGui::Render();

    GLboolean saved_mask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    glGetBooleanv(GL_COLOR_WRITEMASK, saved_mask);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glColorMask(saved_mask[0], saved_mask[1], saved_mask[2], saved_mask[3]);

    if (frames == 3 || frames % 1800 == 0) {
        LOGI("overlay frame #%u %dx%d fps=%.0f ents=%u menu=%d touch_seen=%u", frames, w, h, g_fps, game::stats().entities,
             int(menu::g_menu.open), touch::g_touch.seen());
    }
}

EGLBoolean hk_swap(EGLDisplay d, EGLSurface s) {
    render_overlay(d, s);
    return orig_swap(d, s);
}

// ---------------------------------------------------------------------------
// Bootstrap
// ---------------------------------------------------------------------------
void bootstrap() {
    LOGI("standoff mod bootstrap start");
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    uint64_t extent = 0;
    std::string path;
    for (int i = 0; i < 900; ++i) {
        if (find_unity(g_base, extent, path)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    if (!g_base) {
        LOGE("libunity.so not found, giving up");
        return;
    }
    LOGI("libunity base=%p extent=0x%llx path=%s", reinterpret_cast<void*>(g_base), (unsigned long long)extent, path.c_str());
    // Version gate: pick the profile that matches this build. Without a match the offsets belong to another version and
    // using them would call random addresses, so the mod refuses to hook instead of crashing the game.
    const uint64_t unity_size = game::file_size_of(path);
    const off::Profile* prof = off::resolve(extent, unity_size);
    if (!prof) {
        LOGE("неизвестная сборка: libunity extent=0x%llx size=%llu — известен только «%s»; профиль нужно добавить в "
             "offsets.h (см. HANDOFF.md, раздел про версии)",
             (unsigned long long)extent, (unsigned long long)unity_size, off::kStandoff2_1_2_0.label);
        game::set_build_status("неизвестная сборка — профиль не найден");
        return;
    }
    off::g_active = prof;
    diag::stage("build", true, "%s, extent=0x%llx size=%llu base=%p", prof->label, (unsigned long long)extent,
                (unsigned long long)unity_size, reinterpret_cast<void*>(g_base));
    LOGI("сборка распознана: %s (extent=0x%llx size=%llu)", prof->label, (unsigned long long)extent,
         (unsigned long long)unity_size);
    game::set_build_status(prof->label);

    // Prologue checks for the functions we hook (and the critical data sources).
    static const uint8_t kProNdem[8] = {0x08, 0xA4, 0x40, 0x39, 0x48, 0x00, 0x00, 0x34};
    static const uint8_t kProXxsp[8] = {0xFF, 0xC3, 0x00, 0xD1, 0xFF, 0xFB, 0x00, 0xA9};
    static const uint8_t kProInject[8] = {0xFF, 0xC3, 0x01, 0xD1, 0xFE, 0x23, 0x00, 0xF9};
    static const uint8_t kProWxad[8] = {0xFE, 0x57, 0xBE, 0xA9, 0xF4, 0x4F, 0x01, 0xA9};
    static const uint8_t kProCjng[8] = {0xFE, 0x57, 0xBE, 0xA9, 0xF4, 0x4F, 0x01, 0xA9};
    static const uint8_t kProZxxm[8] = {0xFF, 0x83, 0x02, 0xD1, 0xFE, 0x33, 0x00, 0xF9};
    static const uint8_t kProTryResolve[8] = {0xFE, 0x0F, 0x1C, 0xF8, 0xF8, 0x5F, 0x01, 0xA9};
    static const uint8_t kProRaycast[8] = {0xEE, 0x0F, 0x1A, 0xFC, 0xED, 0x33, 0x01, 0x6D};
    static const uint8_t kProW2s[8] = {0x41, 0x00, 0x80, 0x52, 0x52, 0xAC, 0xFF, 0x17};
    const bool ok_ndem = bytes_match(off::cur().kLnxNdem, kProNdem, 8);
    const bool ok_xxsp = bytes_match(off::cur().kLnxXxsp, kProXxsp, 8);
    const bool ok_inject = bytes_match(off::cur().kInjectEvent, kProInject, 8);
    LOGI("prologues: ndem=%d xxsp=%d inject=%d wxad=%d cjng=%d zxxm=%d tryResolve=%d raycast=%d w2s=%d", int(ok_ndem), int(ok_xxsp),
         int(ok_inject), int(bytes_match(off::cur().kCxwWxad, kProWxad, 8)), int(bytes_match(off::cur().kXvbCjng, kProCjng, 8)),
         int(bytes_match(off::cur().kUnfZxxm, kProZxxm, 8)), int(bytes_match(off::cur().kContainerTryResolve, kProTryResolve, 8)),
         int(bytes_match(off::cur().kPhysicsRaycast, kProRaycast, 8)), int(bytes_match(off::cur().kCameraWorldToScreen, kProW2s, 8)));
    if (!ok_ndem || !ok_xxsp || !ok_inject) {
        LOGE("prologue mismatch for hooked functions: wrong game build, not hooking");
        return;
    }

    // Let IL2CPP finish initialising and attach to the runtime.
    bool il2_ok = false;
    for (int i = 0; i < 240; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (il2::g.init(g_base)) {
            il2_ok = true;
            break;
        }
    }
    if (!il2_ok) {
        LOGE("il2cpp init failed (domain not ready)");
        diag::stage("il2cpp", false, "domain не поднялся за 120 с");
        return;
    }
    diag::stage("il2cpp", true, "api готов (domain=%p)", il2::g.domain);
    game::init(g_base);
    config_load();
    tg::init();
    touch::TouchInput::set_observer(&on_real_touch);
    actuate::set_sink(&actuate_sink);
    tg::enqueue("Standoff mod загружен (сборка 1.2.0)");

    if (shadowhook_init(SHADOWHOOK_MODE_UNIQUE, false) != 0) {
        LOGE("shadowhook_init failed: %s", shadowhook_to_errmsg(shadowhook_get_errno()));
        return;
    }

    void* egl = dlopen("libEGL.so", RTLD_NOW);
    void* swap = egl ? dlsym(egl, "eglSwapBuffers") : nullptr;
    g_h_swap = swap ? shadowhook_hook_func_addr(swap, reinterpret_cast<void*>(hk_swap), reinterpret_cast<void**>(&orig_swap)) : nullptr;
    g_h_inject = shadowhook_hook_func_addr(reinterpret_cast<void*>(g_base + off::cur().kInjectEvent), reinterpret_cast<void*>(hk_inject),
                                          reinterpret_cast<void**>(&orig_inject));
    g_h_ndem = shadowhook_hook_func_addr(reinterpret_cast<void*>(g_base + off::cur().kLnxNdem), reinterpret_cast<void*>(hk_ndem),
                                        reinterpret_cast<void**>(&orig_ndem));
    LOGI("hooks: eglSwapBuffers=%p nativeInjectEvent=%p lnx.ndem=%p", g_h_swap, g_h_inject, g_h_ndem);
    diag::stage("hooks", g_h_swap && g_h_inject && g_h_ndem, "swap=%p inject=%p ndem=%p", g_h_swap, g_h_inject, g_h_ndem);
    if (!g_h_swap || !g_h_inject || !g_h_ndem) {
        LOGE("hook installation failed: %s", shadowhook_to_errmsg(shadowhook_get_errno()));
        if (g_h_swap) shadowhook_unhook(g_h_swap);
        if (g_h_inject) shadowhook_unhook(g_h_inject);
        if (g_h_ndem) shadowhook_unhook(g_h_ndem);
        g_h_swap = g_h_inject = g_h_ndem = nullptr;
        return;
    }

    // Detection-surface bookkeeping: the menu shows it, and the operator decides what to switch off.
    stealth::set_unhook(&unhook_hooks);
    stealth::set_hook_info((g_h_swap ? 1 : 0) + (g_h_inject ? 1 : 0) + (g_h_ndem ? 1 : 0), 3);
    stealth::init();
    // The actuator needs its sink immediately; vm/thiz are filled in by ensure_ready (reflection) or by the first
    // real touch that passes through the hook.
    actuate::set_sink(&actuate_sink);
    const bool touch_ready = actuate::ensure_ready();
    LOGI("standoff mod ready (touch injection: %s)", touch_ready ? "ready" : "pending");
    diag::stage("touch", touch_ready, "инъекция тача %s", touch_ready ? "готова" : "нет (нужен первый реальный тап)");
}

}  // namespace

__attribute__((constructor)) static void standoff_mod_entry() {
    LOGI("libstandoff.so loaded");
    std::thread(bootstrap).detach();
}
