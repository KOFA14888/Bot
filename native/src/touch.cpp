#include "touch.h"

#include <cmath>

#include "log.h"

namespace touch {

TouchInput g_touch;

namespace {
constexpr int kActionMask = 0xff;
enum : int { DOWN = 0, UP = 1, MOVE = 2, CANCEL = 3, POINTER_DOWN = 5, POINTER_UP = 6 };

touch::TouchInput::Observer g_observer = nullptr;

void notify_observer(int action, float x, float y) {
    if (!g_observer) return;
    int kind = 2;
    if (action == DOWN || action == POINTER_DOWN) kind = 0;
    else if (action == MOVE) kind = 1;
    g_observer(kind, x, y);
}
}  // namespace

void TouchInput::set_observer(Observer fn) { g_observer = fn; }

bool TouchInput::init_jni(JNIEnv* env) {
    if (jni_ready_) return true;
    if (jni_failed_) return false;
    jclass c = env->FindClass("android/view/MotionEvent");
    if (!c) {
        env->ExceptionClear();
        jni_failed_ = true;
        LOGE("touch: FindClass(MotionEvent) failed");
        return false;
    }
    cls_ = static_cast<jclass>(env->NewGlobalRef(c));
    env->DeleteLocalRef(c);
    m_action_ = env->GetMethodID(cls_, "getActionMasked", "()I");
    m_index_ = env->GetMethodID(cls_, "getActionIndex", "()I");
    m_count_ = env->GetMethodID(cls_, "getPointerCount", "()I");
    m_pid_ = env->GetMethodID(cls_, "getPointerId", "(I)I");
    m_x_ = env->GetMethodID(cls_, "getX", "(I)F");
    m_y_ = env->GetMethodID(cls_, "getY", "(I)F");
    if (!m_action_ || !m_index_ || !m_count_ || !m_pid_ || !m_x_ || !m_y_) {
        env->ExceptionClear();
        jni_failed_ = true;
        LOGE("touch: MotionEvent method lookup failed");
        return false;
    }
    jni_ready_ = true;
    LOGI("touch: JNI ready");
    return true;
}

void TouchInput::set_capture_rects(const Rect* r, int n) {
    std::lock_guard<std::mutex> g(mu_);
    rects_.assign(r, r + n);
}

void TouchInput::set_toggle(float cx, float cy, float r, bool enabled) {
    std::lock_guard<std::mutex> g(mu_);
    toggle_x_ = cx;
    toggle_y_ = cy;
    toggle_r_ = r;
    toggle_enabled_ = enabled;
}

std::vector<Event> TouchInput::drain() {
    std::lock_guard<std::mutex> g(mu_);
    std::vector<Event> out;
    out.swap(q_);
    return out;
}

bool TouchInput::on_event(JNIEnv* env, jobject ev) {
    if (!env || !ev || !init_jni(env)) return false;
    if (!env->IsInstanceOf(ev, cls_)) return false;  // key events etc.
    const int action = env->CallIntMethod(ev, m_action_) & kActionMask;
    const int idx = env->CallIntMethod(ev, m_index_);
    const int count = env->CallIntMethod(ev, m_count_);
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        return false;
    }
    ++seen_;
    std::lock_guard<std::mutex> g(mu_);
    auto pos_of = [&](int i, float& x, float& y) {
        x = env->CallFloatMethod(ev, m_x_, i);
        y = env->CallFloatMethod(ev, m_y_, i);
    };

    if (!captured_) {
        float x, y;
        pos_of(idx, x, y);
        last_x_ = x;
        last_y_ = y;
        if (action != DOWN && action != POINTER_DOWN) {
            notify_observer(action, x, y);
            return false;
        }
        bool inside = false;
        for (const Rect& r : rects_)
            if (x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1) {
                inside = true;
                break;
            }
        if (!inside) {
            if (toggle_enabled_) {
                const float dx = x - toggle_x_, dy = y - toggle_y_;
                const float rr = toggle_r_ > 4.0f ? toggle_r_ : 4.0f;
                if (dx * dx + dy * dy <= rr * rr) {
                    q_.push_back({Event::Toggle, x, y});
                    ++swallowed_;
                    return true;
                }
            }
            notify_observer(action, x, y);
            return false;
        }
        captured_ = true;
        tracked_id_ = env->CallIntMethod(ev, m_pid_, idx);
        q_.push_back({Event::Down, x, y});
        ++swallowed_;
        return true;
    }
    // A touch of the menu is in progress: it owns the whole gesture, other fingers are ignored too.
    ++swallowed_;
    int tracked_idx = -1;
    for (int i = 0; i < count; ++i)
        if (env->CallIntMethod(ev, m_pid_, i) == tracked_id_) {
            tracked_idx = i;
            break;
        }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (action == CANCEL || (action == UP) || (action == POINTER_UP && idx == tracked_idx)) {
        float x = last_x_, y = last_y_;
        if (tracked_idx >= 0) pos_of(tracked_idx, x, y);
        last_x_ = x;
        last_y_ = y;
        q_.push_back({Event::Up, x, y});
        captured_ = false;
        tracked_id_ = -1;
    } else if (tracked_idx >= 0) {
        float x, y;
        pos_of(tracked_idx, x, y);
        last_x_ = x;
        last_y_ = y;
        q_.push_back({Event::Move, x, y});
    }
    return true;
}

}  // namespace touch
