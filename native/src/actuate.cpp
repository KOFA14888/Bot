#include "actuate.h"

#include <dlfcn.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "config.h"
#include "log.h"

namespace actuate {
namespace {

// android.view.MotionEvent / InputDevice constants (stable public API, no NDK header needed).
constexpr int kActionDown = 0;
constexpr int kActionUp = 1;
constexpr int kActionMove = 2;
constexpr int kActionPointerDown = 5;
constexpr int kActionPointerUp = 6;
constexpr int kPointerIndexShift = 8;
constexpr int kToolTypeFinger = 1;
constexpr int kSourceTouchscreen = 0x1002;

JavaVM* g_vm = nullptr;
InjectFn g_sink = nullptr;
jobject g_thiz = nullptr;

struct FingerState {
    bool down = false;
    int id = 0;
    float x = 0, y = 0;
};
FingerState g_fingers[2];
jlong g_down_time_ms = 0;

bool g_jni_ready = false;
bool g_jni_failed = false;
jclass g_cls_me = nullptr;
jclass g_cls_pp = nullptr;
jclass g_cls_pc = nullptr;
jmethodID g_obtain = nullptr;
jmethodID g_recycle = nullptr;
jmethodID g_pp_ctor = nullptr;
jmethodID g_pc_ctor = nullptr;
jfieldID g_pp_id = nullptr;
jfieldID g_pp_tool = nullptr;
jfieldID g_pc_x = nullptr;
jfieldID g_pc_y = nullptr;
jfieldID g_pc_pressure = nullptr;
jfieldID g_pc_size = nullptr;

Status g_status;
char g_err[192] = "";

jlong mono_ms();   // defined below, needed by the rate-limited error logger

void set_error(const char* text) {
    std::snprintf(g_err, sizeof g_err, "%s", text ? text : "");
    g_status.error = g_err;
    // Rate limit: a rejected injection repeats every tick, the log only needs it once every 5 seconds.
    static jlong last_log = 0;
    const jlong now = mono_ms();
    if (now - last_log < 5000) return;
    last_log = now;
    LOGW("actuate: %s", g_err);
}

jlong mono_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return jlong(ts.tv_sec) * 1000 + jlong(ts.tv_nsec) / 1000000;
}

JNIEnv* env_of_thread() {
    if (!g_vm) return nullptr;
    JNIEnv* env = nullptr;
    const jint st = g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
        LOGI("actuate: injection thread attached to the JVM");
    } else if (st != JNI_OK) {
        return nullptr;
    }
    return env;
}

bool init_jni(JNIEnv* env) {
    if (g_jni_ready) return true;
    if (g_jni_failed) return false;
    g_jni_failed = true;

    jclass me = env->FindClass("android/view/MotionEvent");
    jclass pp = env->FindClass("android/view/MotionEvent$PointerProperties");
    jclass pc = env->FindClass("android/view/MotionEvent$PointerCoords");
    if (!me || !pp || !pc) {
        env->ExceptionClear();
        set_error("MotionEvent classes not found");
        return false;
    }
    g_cls_me = static_cast<jclass>(env->NewGlobalRef(me));
    g_cls_pp = static_cast<jclass>(env->NewGlobalRef(pp));
    g_cls_pc = static_cast<jclass>(env->NewGlobalRef(pc));
    env->DeleteLocalRef(me);
    env->DeleteLocalRef(pp);
    env->DeleteLocalRef(pc);

    g_obtain = env->GetStaticMethodID(
        g_cls_me, "obtain",
        "(JJII[Landroid/view/MotionEvent$PointerProperties;[Landroid/view/MotionEvent$PointerCoords;IIFFIIII)"
        "Landroid/view/MotionEvent;");
    g_recycle = env->GetMethodID(g_cls_me, "recycle", "()V");
    g_pp_ctor = env->GetMethodID(g_cls_pp, "<init>", "()V");
    g_pc_ctor = env->GetMethodID(g_cls_pc, "<init>", "()V");
    g_pp_id = env->GetFieldID(g_cls_pp, "id", "I");
    g_pp_tool = env->GetFieldID(g_cls_pp, "toolType", "I");
    g_pc_x = env->GetFieldID(g_cls_pc, "x", "F");
    g_pc_y = env->GetFieldID(g_cls_pc, "y", "F");
    g_pc_pressure = env->GetFieldID(g_cls_pc, "pressure", "F");
    g_pc_size = env->GetFieldID(g_cls_pc, "size", "F");
    if (env->ExceptionCheck()) env->ExceptionClear();

    if (!g_obtain || !g_pp_ctor || !g_pc_ctor || !g_pp_id || !g_pp_tool || !g_pc_x || !g_pc_y || !g_pc_pressure || !g_pc_size) {
        set_error("MotionEvent.obtain / PointerProperties lookup failed");
        return false;
    }
    g_jni_failed = false;
    g_jni_ready = true;
    g_status.jni_ready = true;
    LOGI("actuate: JNI bridge ready");
    return true;
}

int active_count() {
    int n = 0;
    for (const FingerState& f : g_fingers)
        if (f.down) ++n;
    return n;
}

// Builds one multi-pointer MotionEvent from the current finger state and hands it to the game.
bool emit(int action) {
    if (!g_sink || !g_thiz) {
        set_error("no inject sink");
        return false;
    }
    JNIEnv* env = env_of_thread();
    if (!env || !init_jni(env)) return false;

    const int n = active_count();
    if (n <= 0) return false;

    int ids[2];
    float xs[2], ys[2];
    int k = 0;
    for (const FingerState& f : g_fingers) {
        if (!f.down) continue;
        ids[k] = f.id;
        xs[k] = f.x;
        ys[k] = f.y;
        ++k;
    }

    jobjectArray props = env->NewObjectArray(n, g_cls_pp, nullptr);
    jobjectArray coords = env->NewObjectArray(n, g_cls_pc, nullptr);
    if (!props || !coords) {
        env->ExceptionClear();
        set_error("NewObjectArray failed");
        return false;
    }
    for (int i = 0; i < n; ++i) {
        jobject p = env->NewObject(g_cls_pp, g_pp_ctor);
        jobject c = env->NewObject(g_cls_pc, g_pc_ctor);
        if (!p || !c) {
            env->ExceptionClear();
            set_error("PointerProperties/PointerCoords alloc failed");
            return false;
        }
        env->SetIntField(p, g_pp_id, ids[i]);
        env->SetIntField(p, g_pp_tool, kToolTypeFinger);
        env->SetFloatField(c, g_pc_x, xs[i]);
        env->SetFloatField(c, g_pc_y, ys[i]);
        env->SetFloatField(c, g_pc_pressure, 1.0f);
        env->SetFloatField(c, g_pc_size, 1.0f);
        env->SetObjectArrayElement(props, i, p);
        env->SetObjectArrayElement(coords, i, c);
        env->DeleteLocalRef(p);
        env->DeleteLocalRef(c);
    }

    const jlong now = mono_ms();
    const jlong event_time = now > g_down_time_ms ? now : g_down_time_ms;
    jobject me = env->CallStaticObjectMethod(g_cls_me, g_obtain, g_down_time_ms, event_time, jint(action), jint(n), props, coords, jint(0),
                                            jint(0), jfloat(1.0f), jfloat(1.0f), jint(0), jint(0), jint(kSourceTouchscreen), jint(0));
    env->DeleteLocalRef(props);
    env->DeleteLocalRef(coords);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        set_error("MotionEvent.obtain threw");
        ++g_status.failed;
        return false;
    }
    if (!me) {
        set_error("MotionEvent.obtain returned null");
        ++g_status.failed;
        return false;
    }

    const bool ok = g_sink(env, g_thiz, me, 0);
    if (env->ExceptionCheck()) env->ExceptionClear();
    // Deliberately not calling recycle(): the game may keep the object; the GC reclaims it instead of risking a
    // double recycle corrupting the MotionEvent pool.
    env->DeleteLocalRef(me);

    if (ok) {
        ++g_status.sent;
    } else {
        ++g_status.failed;
        set_error("nativeInjectEvent returned false");
    }
    return ok;
}

// ---- calibration state ----
CalibTarget g_calib = CalibTarget::None;
bool g_calib_tracking = false;
float g_calib_dx = 0, g_calib_dy = 0, g_calib_r = 0;
char g_calib_msg[160] = "ожидание";

void calib_msg(const char* text) {
    std::snprintf(g_calib_msg, sizeof g_calib_msg, "%s", text ? text : "");
}

// Locates the UnityPlayer instance without waiting for a real touch: UnityPlayer.currentActivity is a static field
// of the Unity runtime, and every Unity activity keeps the player in mUnityPlayer.
bool discover_thiz(JNIEnv* env) {
    jclass cls_up = env->FindClass("com.unity3d.player.UnityPlayer");
    if (!cls_up) {
        env->ExceptionClear();
        set_error("UnityPlayer class not found");
        return false;
    }
    const jfieldID f_act = env->GetStaticFieldID(cls_up, "currentActivity", "Landroid/app/Activity;");
    jobject activity = f_act ? env->GetStaticObjectField(cls_up, f_act) : nullptr;
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls_up);
    if (!activity) {
        set_error("UnityPlayer.currentActivity is null");
        return false;
    }
    jclass cls_act = env->GetObjectClass(activity);
    const jfieldID f_player = env->GetFieldID(cls_act, "mUnityPlayer", "Lcom/unity3d/player/UnityPlayer;");
    jobject player = f_player ? env->GetObjectField(activity, f_player) : nullptr;
    if (env->ExceptionCheck()) env->ExceptionClear();
    env->DeleteLocalRef(cls_act);
    env->DeleteLocalRef(activity);
    if (!player) {
        set_error("Activity.mUnityPlayer not found");
        return false;
    }
    g_thiz = env->NewGlobalRef(player);
    env->DeleteLocalRef(player);
    if (!g_thiz) return false;
    g_status.have_thiz = true;
    g_err[0] = 0;
    g_status.error = g_err;
    LOGI("actuate: UnityPlayer instance found through reflection");
    return true;
}

}  // namespace

bool ensure_ready() {
    if (g_sink && g_vm && g_thiz) return true;
    static uint64_t last_try = 0;
    const uint64_t now = uint64_t(mono_ms());
    if (last_try != 0 && now < last_try + 5000ull) return false;
    last_try = now;

    if (!g_vm) {
        typedef jint (*GetVMsFn)(JavaVM**, jsize, jsize*);
        void* sym = dlsym(RTLD_DEFAULT, "JNI_GetCreatedJavaVMs");
        if (!sym) {
            void* art = dlopen("libart.so", RTLD_NOW);
            if (art) sym = dlsym(art, "JNI_GetCreatedJavaVMs");
        }
        if (sym) {
            JavaVM* vms[2] = {nullptr, nullptr};
            jsize n = 0;
            if (reinterpret_cast<GetVMsFn>(sym)(vms, 2, &n) == JNI_OK && n > 0 && vms[0]) set_vm(vms[0]);
        }
    }
    JNIEnv* env = env_of_thread();
    if (!env) return false;
    if (!init_jni(env)) return false;
    if (!g_thiz) discover_thiz(env);
    return g_sink && g_vm && g_thiz;
}

void set_sink(InjectFn fn) {
    g_sink = fn;
    g_status.have_sink = fn != nullptr;
}

void set_vm(void* java_vm) {
    if (!java_vm || g_vm) return;
    g_vm = reinterpret_cast<JavaVM*>(java_vm);
    g_status.have_vm = true;
    LOGI("actuate: JavaVM cached");
}

void set_thiz(void* thiz) {
    if (!thiz || g_thiz) return;
    g_thiz = static_cast<jobject>(thiz);
    g_status.have_thiz = true;
}

bool ready() { return g_sink && g_vm && g_thiz; }

const Status& status() {
    g_status.have_sink = g_sink != nullptr;
    g_status.have_vm = g_vm != nullptr;
    g_status.have_thiz = g_thiz != nullptr;
    g_status.move_down = g_fingers[Move].down;
    g_status.fire_down = g_fingers[Fire].down;
    return g_status;
}

// ---------------------------------------------------------------------------
// Virtual fingers
// ---------------------------------------------------------------------------
bool move_to(float x, float y) {
    if (!ready()) return false;
    FingerState& f = g_fingers[Move];
    if (!f.down) {
        const int n = active_count();
        f.down = true;
        f.id = 100;
        f.x = x;
        f.y = y;
        if (n == 0) g_down_time_ms = mono_ms();
        const bool ok = emit(n == 0 ? kActionDown : (kActionPointerDown | (n << kPointerIndexShift)));
        if (!ok) f.down = false;   // never leave a finger the game believes is down
        return ok;
    }
    if (std::fabs(f.x - x) < 0.5f && std::fabs(f.y - y) < 0.5f) return true;   // no-jitter filter
    f.x = x;
    f.y = y;
    return emit(kActionMove);
}

bool release_move() {
    FingerState& f = g_fingers[Move];
    if (!f.down) return true;
    const int n = active_count();
    int index = 0;
    for (int i = 0; i < Move; ++i)
        if (g_fingers[i].down) ++index;
    const int action = (n == 1) ? kActionUp : (kActionPointerUp | (index << kPointerIndexShift));
    const bool ok = emit(action);
    f.down = false;
    return ok;
}

bool fire_down(float x, float y) {
    if (!ready()) return false;
    FingerState& f = g_fingers[Fire];
    if (f.down) {
        if (std::fabs(f.x - x) < 0.5f && std::fabs(f.y - y) < 0.5f) return true;
        f.x = x;
        f.y = y;
        return emit(kActionMove);
    }
    const int n = active_count();
    f.down = true;
    f.id = 101;
    f.x = x;
    f.y = y;
    if (n == 0) g_down_time_ms = mono_ms();
    const bool ok = emit(n == 0 ? kActionDown : (kActionPointerDown | (n << kPointerIndexShift)));
    if (!ok) f.down = false;
    return ok;
}

bool release_fire() {
    FingerState& f = g_fingers[Fire];
    if (!f.down) return true;
    const int n = active_count();
    int index = 0;
    for (int i = 0; i < Fire; ++i)
        if (g_fingers[i].down) ++index;
    const int action = (n == 1) ? kActionUp : (kActionPointerUp | (index << kPointerIndexShift));
    const bool ok = emit(action);
    f.down = false;
    return ok;
}

void release_all() {
    release_fire();
    release_move();
    for (FingerState& f : g_fingers) f.down = false;
}

// ---------------------------------------------------------------------------
// Calibration
// ---------------------------------------------------------------------------
void calib_begin(CalibTarget t) {
    g_calib = t;
    g_calib_tracking = false;
    g_calib_r = 0;
    switch (t) {
        case CalibTarget::Joystick: calib_msg("нажми на джойстик и потяни до упора"); break;
        case CalibTarget::FireButton: calib_msg("нажми на кнопку огня"); break;
        case CalibTarget::None: calib_msg("ожидание"); break;
    }
    LOGI("actuate: calibration started (%s)", g_calib_msg);
}

void calib_cancel() {
    g_calib = CalibTarget::None;
    g_calib_tracking = false;
    calib_msg("отменено");
}

bool calib_active() { return g_calib != CalibTarget::None; }

void calib_feed(int kind, float x, float y) {
    if (g_calib == CalibTarget::None) return;
    if (g_calib == CalibTarget::FireButton) {
        if (kind != 0) return;   // wait for a press
        g_cfg.fire_x = x;
        g_cfg.fire_y = y;
        g_cfg.fire_set = true;
        config_mark_dirty();
        g_calib = CalibTarget::None;
        char buf[128];
        std::snprintf(buf, sizeof buf, "кнопка огня: %.0f, %.0f", double(x), double(y));
        calib_msg(buf);
        LOGI("actuate: fire button calibrated at %.1f,%.1f", double(x), double(y));
        return;
    }
    // Joystick: the press point is the stick centre, the farthest drag is its radius.
    if (kind == 0) {
        g_calib_tracking = true;
        g_calib_dx = x;
        g_calib_dy = y;
        g_calib_r = 0;
        calib_msg("тяни джойстик до упора и отпусти");
    } else if (kind == 1 && g_calib_tracking) {
        const float dx = x - g_calib_dx, dy = y - g_calib_dy;
        const float r = std::sqrt(dx * dx + dy * dy);
        if (r > g_calib_r) g_calib_r = r;
    } else if (kind == 2 && g_calib_tracking) {
        g_calib_tracking = false;
        if (g_calib_r < 30.0f) {
            calib_msg("радиус слишком мал, повтори");
            return;
        }
        g_cfg.joy_cx = g_calib_dx;
        g_cfg.joy_cy = g_calib_dy;
        g_cfg.joy_r = g_calib_r;
        g_cfg.joy_set = true;
        config_mark_dirty();
        g_calib = CalibTarget::None;
        char buf[160];
        std::snprintf(buf, sizeof buf, "джойстик: центр %.0f, %.0f радиус %.0f", double(g_cfg.joy_cx), double(g_cfg.joy_cy),
                      double(g_cfg.joy_r));
        calib_msg(buf);
        LOGI("actuate: joystick calibrated centre %.1f,%.1f radius %.1f", double(g_cfg.joy_cx), double(g_cfg.joy_cy),
             double(g_cfg.joy_r));
    }
}

const char* calib_hint() { return g_calib_msg; }

}  // namespace actuate
