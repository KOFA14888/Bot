#pragma once
#include <string>

namespace tg {

// Called once from the bootstrap thread: reads standoff_tg.txt, starts the sender thread.
void init();
// Store the JavaVM* obtained from the nativeInjectEvent hook (fallback when JNI_GetCreatedJavaVMs is hidden).
void set_vm(void* java_vm);
// Non-blocking enqueue (drops when the queue is full or Telegram is not configured).
void enqueue(const std::string& text);
bool enabled();
// Re-read standoff_tg.txt (menu button).
void reload();
// Thread-safe one-line status for the menu.
std::string status_line();

}  // namespace tg
