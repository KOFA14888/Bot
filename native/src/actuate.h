// Synthetic touch: the bot has no game-internal way to press "forward" or "fire" (those managed methods are not
// part of the confirmed offset set), so it pushes real MotionEvents into the same JNI entry point the OS uses:
// UnityPlayer.nativeInjectEvent(InputEvent, int), whose RVA is already in offsets.h for the aim/ESP build.
//
// Two virtual fingers are multiplexed (move stick + trigger). They are emitted as proper multi-pointer events with
// their own pointer ids so the game sees one continuous gesture per finger.
//
// Limits that matter on a device (also written down in HANDOFF.md):
//   * our pointer ids are 100/101 and each event carries only *our* pointers, so real fingers must stay off the
//     screen while the bot drives; the touch hook pauses the bot on any real touch;
//   * nothing here is verified in game yet - the first device run has to confirm that injecting from the game tick
//     thread is accepted (see the log lines "actuate:" in logcat).
#pragma once
#include <jni.h>

#include <cstdint>

namespace actuate {

enum Finger : int { Move = 0, Fire = 1 };

// Sink provided by main.cpp: forwards the event to the original nativeInjectEvent.
using InjectFn = bool (*)(JNIEnv* env, jobject thiz, jobject event, jint flags);

struct Status {
    bool have_sink = false;
    bool have_vm = false;
    bool have_thiz = false;
    bool jni_ready = false;
    const char* error = "";
    uint32_t sent = 0;
    uint32_t failed = 0;
    bool move_down = false;
    bool fire_down = false;
};

void set_sink(InjectFn fn);
void set_vm(void* java_vm);
void set_thiz(void* thiz);          // jobject; the caller keeps the global reference alive

bool ready();
const Status& status();

// Best-effort: fills in the missing pieces (JavaVM via JNI_GetCreatedJavaVMs, the UnityPlayer jobject via
// UnityPlayer.currentActivity -> Activity.mUnityPlayer) so the bot can inject before the player touches anything.
// Rate limited to one attempt every few seconds; returns true when the bridge is complete.
bool ensure_ready();

// Virtual fingers. Coordinates are display pixels, the same space MotionEvent.getX()/getY() reports.
bool move_to(float x, float y);     // first call puts the finger down, later calls drag it
bool release_move();
bool fire_down(float x, float y);
bool release_fire();
void release_all();

// ---- HUD calibration ------------------------------------------------------
// Standoff 2 lets the player move the stick and the fire button anywhere, so their positions are measured on the
// device instead of being hardcoded: the user touches the real stick / button once and the touch hook reports it.
enum class CalibTarget { None, Joystick, FireButton };

void calib_begin(CalibTarget t);
void calib_cancel();
bool calib_active();
// kind: 0 down, 1 move, 2 up. Fed from the touch hook with every *real* finger, before menu handling.
void calib_feed(int kind, float x, float y);
const char* calib_hint();

}  // namespace actuate
