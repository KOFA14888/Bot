// Touch input for the overlay. Unity delivers every touch to UnityPlayer.nativeInjectEvent(InputEvent, int)
// (registered JNI native in libunity.so, RVA 0x5C1EC5C for 1.2.0). We read MotionEvent over JNI, decide whether
// the touch belongs to the menu (started inside one of the rects the menu published last frame, or on the
// floating "menu" button when the menu is closed) and either queue it for ImGui and swallow it, or pass it on.
#pragma once
#include <jni.h>

#include <cstdint>
#include <mutex>
#include <vector>

namespace touch {

struct Event {
    enum Kind : uint8_t { Down, Move, Up, Toggle } kind;
    float x, y;
};
struct Rect { float x0, y0, x1, y1; };

class TouchInput {
public:
    // Called for every *real* finger event that is passed through to the game (not for menu gestures).
    // kind: 0 down, 1 move, 2 up/cancel. Used by HUD calibration and by the bot safety pause.
    using Observer = void (*)(int kind, float x, float y);
    static void set_observer(Observer fn);
    // Hook body: true = event consumed (menu), false = pass to the game.
    bool on_event(JNIEnv* env, jobject ev);
    // Render thread: rectangles (display pixels) in which a new touch belongs to the menu. Replaced every frame.
    void set_capture_rects(const Rect* r, int n);
    // Render thread: floating button circle (display pixels). enabled=false while the menu is open.
    void set_toggle(float cx, float cy, float r, bool enabled);
    // Render thread: events since the last call, in order.
    std::vector<Event> drain();
    uint32_t seen() const { return seen_; }
    uint32_t swallowed() const { return swallowed_; }

private:
    bool init_jni(JNIEnv* env);
    std::mutex mu_;
    std::vector<Rect> rects_;
    std::vector<Event> q_;
    bool jni_ready_ = false, jni_failed_ = false, captured_ = false;
    int tracked_id_ = -1;
    jclass cls_ = nullptr;
    jmethodID m_action_ = nullptr, m_index_ = nullptr, m_count_ = nullptr, m_pid_ = nullptr, m_x_ = nullptr, m_y_ = nullptr;
    uint32_t seen_ = 0, swallowed_ = 0;
    float last_x_ = 0, last_y_ = 0;
    bool toggle_enabled_ = false;
    float toggle_x_ = 0, toggle_y_ = 0, toggle_r_ = 0;
};

extern TouchInput g_touch;

}  // namespace touch
