#pragma once
#include <cstdint>

#include "touch.h"

namespace menu {

// Applies the dark/accent ImGui style (call once after ImGui::CreateContext, before NewFrame).
void apply_style();

class Menu {
public:
    bool open = false;
    // Draws the menu window (when open) or the floating button (when closed). Call between NewFrame and Render.
    void draw(float disp_w, float disp_h, float fps, uint64_t now_ms);
    void toggle() { open = !open; }

    // Results of the last draw() call (for touch capture and the floating button hit test).
    touch::Rect capture{};
    bool has_capture = false;
    float toggle_x = 0, toggle_y = 0, toggle_r = 0;
    bool toggle_visible = false;

    // Section navigation. The tab bar alone is not usable on a phone: seven tabs with finger-sized padding do not fit
    // into the window, ImGui clips the bar and hides the rest behind scroll arrows that are too small to hit - which is
    // exactly the "can't open the tabs at the top" report. section/force_section drive the combo + arrows and the tab
    // bar in lockstep, so every section is always reachable.
    int section = 0;
    int force_section = -1;

private:
    void draw_tab_esp(bool& changed);
    void draw_tab_aim(bool& changed);
    void draw_tab_bot(bool& changed);
    void draw_tab_stealth(bool& changed);
    void draw_tab_buy(bool& changed);
    void draw_tab_telegram(bool& changed);
    void draw_tab_info(float fps, uint64_t now_ms);
    void draw_tab_diag();
};

extern Menu g_menu;

}  // namespace menu
