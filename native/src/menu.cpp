#include "menu.h"

#include "diag.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "actuate.h"
#include "config.h"
#include "econ.h"
#include "game.h"
#include "log.h"
#include "stealth.h"
#include "imgui.h"
#include "telegram.h"

namespace menu {

Menu g_menu;

namespace {
bool g_style_scaled = false;

void scale_style_for(float h) {
    // Make widgets finger-friendly on a phone screen (menu is driven by touches, not a mouse).
    const float s = std::clamp(h / 1080.0f, 0.75f, 1.9f);
    ImGuiStyle& st = ImGui::GetStyle();
    st.FramePadding = ImVec2(12.0f * s, 9.0f * s);
    st.ItemSpacing = ImVec2(10.0f * s, 9.0f * s);
    st.ScrollbarSize = 18.0f * s;
    st.GrabMinSize = 22.0f * s;
}
}  // namespace

void apply_style() {
    g_style_scaled = false;
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10.0f;
    s.ChildRounding = 8.0f;
    s.FrameRounding = 6.0f;
    s.GrabRounding = 6.0f;
    s.PopupRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.WindowBorderSize = 1.0f;
    s.FrameBorderSize = 0.0f;
    s.WindowPadding = ImVec2(14, 12);
    s.FramePadding = ImVec2(12, 9);
    s.ItemSpacing = ImVec2(10, 9);
    s.ItemInnerSpacing = ImVec2(8, 6);
    s.ScrollbarSize = 16.0f;
    s.GrabMinSize = 20.0f;
    s.AntiAliasedLines = true;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ImVec4(0.93f, 0.95f, 0.98f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.56f, 0.62f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.065f, 0.085f, 0.96f);
    c[ImGuiCol_ChildBg] = ImVec4(0.07f, 0.085f, 0.11f, 0.60f);
    c[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.085f, 0.11f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.25f, 0.55f, 0.95f, 0.55f);
    c[ImGuiCol_FrameBg] = ImVec4(0.11f, 0.13f, 0.17f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.16f, 0.20f, 0.27f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.18f, 0.26f, 0.38f, 1.00f);
    c[ImGuiCol_TitleBg] = ImVec4(0.07f, 0.09f, 0.13f, 1.00f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.09f, 0.14f, 0.22f, 1.00f);
    c[ImGuiCol_CheckMark] = ImVec4(0.30f, 0.72f, 1.00f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.26f, 0.66f, 1.00f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.42f, 0.80f, 1.00f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.32f, 0.52f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.20f, 0.44f, 0.72f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.26f, 0.55f, 0.90f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.34f, 0.55f, 0.85f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.42f, 0.68f, 0.90f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.26f, 0.52f, 0.85f, 1.00f);
    c[ImGuiCol_Tab] = ImVec4(0.09f, 0.12f, 0.17f, 1.00f);
    c[ImGuiCol_TabHovered] = ImVec4(0.20f, 0.42f, 0.70f, 0.90f);
    c[ImGuiCol_TabSelected] = ImVec4(0.16f, 0.36f, 0.60f, 1.00f);
    c[ImGuiCol_TabSelectedOverline] = ImVec4(0.30f, 0.72f, 1.00f, 1.00f);
    c[ImGuiCol_TabDimmed] = ImVec4(0.08f, 0.10f, 0.14f, 1.00f);
    c[ImGuiCol_TabDimmedSelected] = ImVec4(0.13f, 0.28f, 0.48f, 1.00f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.05f, 0.06f, 0.08f, 0.80f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.22f, 0.38f, 0.58f, 0.90f);
    c[ImGuiCol_Separator] = ImVec4(0.25f, 0.32f, 0.42f, 0.60f);
}

void Menu::draw_tab_esp(bool& changed) {
    changed |= ImGui::Checkbox("ESP включён", &g_cfg.esp);
    ImGui::Separator();
    changed |= ImGui::Checkbox("Показывать союзников", &g_cfg.esp_allies);
    changed |= ImGui::Checkbox("Рамка (box)", &g_cfg.esp_box);
    changed |= ImGui::Checkbox("Полоска HP", &g_cfg.esp_hp);
    changed |= ImGui::Checkbox("Дистанция", &g_cfg.esp_dist);
    changed |= ImGui::Checkbox("Линии к цели (snapline)", &g_cfg.esp_snap);
    ImGui::Separator();
    changed |= ImGui::Checkbox("Радар (map scan)", &g_cfg.esp_radar);
    changed |= ImGui::Checkbox("Союзники на радаре", &g_cfg.esp_radar_allies);
    if (ImGui::SliderFloat("Диапазон радара, м", &g_cfg.radar_range, 15.0f, 250.0f, "%.0f")) changed = true;
}

void Menu::draw_tab_aim(bool& changed) {
    changed |= ImGui::Checkbox("Aimbot включён", &g_cfg.aim);
    ImGui::Separator();
    if (ImGui::SliderFloat("FOV, px (при 1080p)", &g_cfg.aim_fov, 20.0f, 800.0f, "%.0f")) changed = true;
    if (ImGui::SliderFloat("Сглаживание (1 = мгновенно)", &g_cfg.aim_smooth, 1.0f, 20.0f, "%.1f")) changed = true;
    if (ImGui::SliderFloat("Макс. дистанция, м", &g_cfg.aim_max_dist, 20.0f, 600.0f, "%.0f")) changed = true;
    changed |= ImGui::Checkbox("Целиться в голову", &g_cfg.aim_head);
    changed |= ImGui::Checkbox("Проверка видимости (raycast)", &g_cfg.aim_vis);
    changed |= ImGui::Checkbox("Рисовать круг FOV", &g_cfg.aim_fov_draw);
    ImGui::Separator();
    ImGui::TextWrapped("Аим применяется в тике игрока (lnx.ndem) записью кватернионов в dsj. Цель выбирается по ближайшей точке прицела к перекрестию в пределах FOV.");
}

void Menu::draw_tab_bot(bool& changed) {
    changed |= ImGui::Checkbox("Бот включён (идёт и стреляет сам)", &g_cfg.bot);
    if (ImGui::Button("Сбросить карту и маршрут", ImVec2(-1.0f, 0.0f))) game::bot_reset();
    ImGui::Separator();

    ImGui::TextDisabled("Поведение");
    changed |= ImGui::Checkbox("Двигаться", &g_cfg.bot_move);
    changed |= ImGui::Checkbox("Стрелять", &g_cfg.bot_fire);
    changed |= ImGui::Checkbox("Тап-режим (пистолеты/полуавто)", &g_cfg.bot_tap);
    changed |= ImGui::Checkbox("Идти к последнему замеченному врагу", &g_cfg.bot_hunt);
    changed |= ImGui::Checkbox("Стрейф во время стрельбы", &g_cfg.bot_strafe);
    changed |= ImGui::Checkbox("Отходить при низком HP", &g_cfg.bot_retreat);
    if (ImGui::SliderFloat("Дистанция боя, м", &g_cfg.bot_engage_range, 5.0f, 120.0f, "%.0f")) changed = true;
    if (ImGui::SliderFloat("Угол открытия огня, °", &g_cfg.bot_fire_angle, 0.5f, 30.0f, "%.1f")) changed = true;
    if (ImGui::SliderFloat("HP для отхода", &g_cfg.bot_retreat_hp, 1.0f, 100.0f, "%.0f")) changed = true;
    if (ImGui::SliderInt("Перестроение маршрута, мс", &g_cfg.bot_repath_ms, 200, 3000)) changed = true;
    if (ImGui::SliderInt("Пауза после респавна, мс", &g_cfg.bot_spawn_hold_ms, 0, 8000)) changed = true;
    if (ImGui::SliderInt("Очередь, мс", &g_cfg.bot_burst_ms, 0, 3000)) changed = true;
    if (ImGui::SliderInt("Пауза между очередями, мс", &g_cfg.bot_burst_pause_ms, 0, 1500)) changed = true;

    ImGui::Separator();
    ImGui::TextDisabled("Сканирование карты (Physics.Raycast)");
    changed |= ImGui::Checkbox("Сканировать", &g_cfg.bot_scan);
    if (ImGui::SliderInt("Лучей за тик", &g_cfg.bot_scan_rays, 1, 16)) changed = true;
    if (ImGui::SliderInt("Тиков между пачками", &g_cfg.bot_scan_every, 1, 10)) changed = true;
    if (ImGui::SliderFloat("Дальность скана, м", &g_cfg.bot_scan_range, 6.0f, 40.0f, "%.0f")) changed = true;
    if (ImGui::SliderFloat("Клетка сетки, м", &g_cfg.bot_cell, 0.5f, 3.0f, "%.1f")) changed = true;

    ImGui::Separator();
    if (!g_cfg.joy_set || !g_cfg.fire_set) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "Без калибровки бот не двигается и не стреляет.");
        if (!g_cfg.joy_set) ImGui::TextWrapped("  - нет джойстика: «Захватить джойстик», затем коснись стика в игре");
        if (!g_cfg.fire_set) ImGui::TextWrapped("  - нет кнопки огня: «Захватить кнопку огня», затем коснись её в игре");
    }
    ImGui::TextDisabled("Калибровка HUD (нажми, затем коснись элемента в игре)");
    if (ImGui::Button("Захватить джойстик", ImVec2(-1.0f, 0.0f))) {
        actuate::calib_begin(actuate::CalibTarget::Joystick);
        open = false;   // touches must reach the game, not the menu
    }
    if (ImGui::Button("Захватить кнопку огня", ImVec2(-1.0f, 0.0f))) {
        actuate::calib_begin(actuate::CalibTarget::FireButton);
        open = false;
    }
    if (ImGui::Button("Отменить калибровку", ImVec2(-1.0f, 0.0f))) actuate::calib_cancel();
    ImGui::TextWrapped("Подсказка: %s", actuate::calib_hint());
    ImGui::Text("Джойстик: %s (%.0f, %.0f, r=%.0f)", g_cfg.joy_set ? "есть" : "нет", double(g_cfg.joy_cx), double(g_cfg.joy_cy),
                double(g_cfg.joy_r));
    ImGui::Text("Кнопка огня: %s (%.0f, %.0f)", g_cfg.fire_set ? "есть" : "нет", double(g_cfg.fire_x), double(g_cfg.fire_y));
    if (ImGui::SliderInt("Тап: удержание, мс", &g_cfg.fire_tap_ms, 20, 400)) changed = true;
    if (ImGui::SliderInt("Тап: период, мс", &g_cfg.fire_tap_period_ms, 60, 800)) changed = true;

    ImGui::Separator();
    const game::BotState& b = game::bot_state();
    const actuate::Status& a = actuate::status();
    ImGui::Text("Режим: %s | %s", b.mode_text, b.paused ? "пауза" : "активен");
    ImGui::Text("Маршрут: %zu точек, до цели %.1f м", b.waypoints, double(b.dist_to_goal));
    ImGui::Text("Сетка: свободно %zu / стены %zu (замеров %u)", b.cells_free, b.cells_blocked, b.probes);
    ImGui::Text("Застреваний: %u | нажатий огня: %u", b.stuck, b.triggers);
    ImGui::Text("Инъекция тача: %s (отправлено %u, ошибок %u)", b.injection_ready ? "готова" : "нет", a.sent, a.failed);
    if (!b.injection_ready && a.error && *a.error) ImGui::TextDisabled("Причина: %s", a.error);
    ImGui::TextWrapped("Бот ходит и стреляет через синтетические касания по реальному HUD, поэтому сначала откалибруй джойстик и кнопку огня. Любое реальное касание вне меню ставит бота на паузу на 1.5 с, а меню — снимает пальцы.");
}

void Menu::draw_tab_stealth(bool& changed) {
    (void)changed;
    ImGui::TextWrapped("Здесь видно, что мод оставляет снаружи, и что из этого можно убрать прямо сейчас.");
    ImGui::Separator();
    bool logs = stealth::log_enabled();
    if (ImGui::Checkbox("Писать в logcat", &logs)) stealth::set_log_enabled(logs);
    ImGui::TextWrapped("logcat-строки — самый простой признак: тег и текст видны любому, кто читает логи.");
    ImGui::Separator();
    if (ImGui::Button("Обновить отчёт", ImVec2(-1.0f, 0.0f))) stealth::refresh_report();
    if (ImGui::Button("Снять все хуки (мод выключится до перезапуска)", ImVec2(-1.0f, 0.0f))) ImGui::OpenPopup("confirm_unhook");
    if (ImGui::BeginPopup("confirm_unhook")) {
        ImGui::TextWrapped("Восстанавливаются оригинальные байты функций и снимается оверлей. Игра продолжит работать без мода до следующего запуска.");
        if (ImGui::Button("Да, снять")) {
            const bool ok = stealth::drop_hooks();
            stealth::set_log_enabled(stealth::log_enabled());
            if (!ok) LOGW("stealth: drop_hooks failed (callback missing?)");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Отмена")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (stealth::hooks_dropped()) ImGui::TextDisabled("Хуки сняты — перезапусти игру, чтобы вернуть мод.");
    ImGui::Separator();
    ImGui::TextWrapped("%s", stealth::report().c_str());
    ImGui::Separator();
    ImGui::TextWrapped("Со стороны деплоя: случайное имя библиотеки и восстановление libmain.so после запуска — "
                       "флаги --lib-name и --cleanup-after N у injector/deploy_adb.py.");
}

void Menu::draw_tab_buy(bool& changed) {
    if (ImGui::Checkbox("Авто-закупка включена", &g_cfg.buy)) {
        changed = true;
        // Switching the auto-buy on with an empty list is the most common "it does nothing": preset a sane loadout so
        // the switch alone already works.
        if (g_cfg.buy && g_cfg.buy_mask == 0) g_cfg.buy_mask = (1u << 0) | (1u << 2) | (1u << 10);
    }
    if (g_cfg.buy && g_cfg.buy_mask == 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "Ничего не выбрано - закупать нечего.");
        if (ImGui::Button("Выбрать стандартный набор (броня, AKR, HE)")) {
            g_cfg.buy_mask = (1u << 0) | (1u << 2) | (1u << 10);
            changed = true;
        }
    }
    if (ImGui::SliderInt("Интервал цикла, мс", &g_cfg.buy_interval_ms, 500, 10000)) changed = true;
    ImGui::Separator();
    ImGui::TextWrapped("Что покупать (по очереди, пока открыт магазин):");
    const int n = game::buy_item_count();
    if (ImGui::BeginTable("buy_items", 2, ImGuiTableFlags_SizingStretchSame)) {
        for (int i = 0; i < n; ++i) {
            ImGui::TableNextColumn();
            bool on = (g_cfg.buy_mask & (1u << i)) != 0;
            if (ImGui::Checkbox(game::buy_item_name(i), &on)) {
                if (on) g_cfg.buy_mask |= (1u << i);
                else g_cfg.buy_mask &= ~(1u << i);
                changed = true;
            }
        }
        ImGui::EndTable();
    }
    ImGui::Separator();
    ImGui::Text("Магазин (unf): %s", game::unf_resolved() ? "найден" : "не найден");
    ImGui::TextWrapped("Статус: %s", game::resolve_status());
    ImGui::TextDisabled("Закупка идёт, пока игрок жив; звать её лучше во время фазы закупки.");
}

void Menu::draw_tab_telegram(bool& changed) {
    changed |= ImGui::Checkbox("Отправлять уведомления", &g_cfg.tg_enabled);
    changed |= ImGui::Checkbox("События убийств", &g_cfg.tg_kills);
    changed |= ImGui::Checkbox("Итоги матча (фраги/смерти/серебро)", &g_cfg.tg_match);
    if (ImGui::Button("Отправить итоги матча сейчас", ImVec2(-1.0f, 0.0f))) game::match_report_now();
    ImGui::Separator();
    const std::string st = tg::status_line();
    ImGui::TextWrapped("Статус: %s", st.c_str());
    if (ImGui::Button("Перечитать standoff_tg.txt", ImVec2(-1.0f, 0.0f))) tg::reload();
    if (ImGui::Button("Отправить тестовое сообщение", ImVec2(-1.0f, 0.0f))) {
        if (tg::enabled()) tg::enqueue("Standoff mod: тестовое сообщение, связь работает.");
        else ImGui::OpenPopup("tg_not_ready");
    }
    if (ImGui::BeginPopup("tg_not_ready")) {
        ImGui::TextWrapped("Telegram не настроен: положи standoff_tg.txt с token= и chat= в files/ приложения (или /data/local/tmp/).");
        if (ImGui::Button("OK")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::Separator();
    ImGui::TextWrapped("Файл standoff_tg.txt:\n  token=123456:AA...\n  chat=123456789\nПути: files/ приложения, files/ на SD (Android/data/<pkg>/files), /data/local/tmp/.");
}

void Menu::draw_tab_info(float fps, uint64_t now_ms) {
    const game::Stats& s = game::stats();
    ImGui::Text("Сборка: %s", game::build_status().c_str());
    ImGui::Text("internal native");
    ImGui::Separator();
    ImGui::Text("FPS (render): %.0f", fps);
    ImGui::Text("Тиков игрока: %llu", (unsigned long long)s.ticks);
    ImGui::Text("Сущностей в мире: %u", s.entities);
    ImGui::Text("Локальный игрок: %s", s.local_found ? "найден" : "не найден");
    ImGui::Text("Мир (xvb): %s", s.world_found ? "виден" : "нет");
    ImGui::Text("Raycast-проверок: %u", s.raycasts);
    ImGui::Text("Записей аима: %u", s.aim_writes);
    ImGui::Text("Запросов покупки: %u", s.autobuy_calls);
    const game::BotState& b = game::bot_state();
    const game::MatchInfo& m = game::match();
    ImGui::Separator();
    ImGui::Text("Бот: %s (%s)", b.enabled ? b.mode_text : "выкл", b.paused ? "пауза" : "ок");
    ImGui::Text("Матч: %s | фраги %u | смерти %u", m.active ? "идёт" : "нет", m.frags, m.deaths);
    ImGui::TextWrapped("Серебро: %s", econ::status());
    ImGui::Separator();
    ImGui::Text("Конфиг: %s", config_file_path().c_str());
    if (ImGui::Button("Сохранить конфиг", ImVec2(-1.0f, 0.0f))) config_save();
    if (ImGui::Button("Сбросить настройки", ImVec2(-1.0f, 0.0f))) {
        Config d;
        g_cfg = d;
        config_mark_dirty();
    }
    ImGui::TextDisabled("Аптайм: %.0f c", double(now_ms) / 1000.0);
}

void Menu::draw(float disp_w, float disp_h, float fps, uint64_t now_ms) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float s = std::clamp(disp_h / 1080.0f, 0.75f, 1.9f);

    if (actuate::calib_active()) {
        ImDrawList* bdl = ImGui::GetBackgroundDrawList();
        const char* hint = actuate::calib_hint();
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        const ImVec2 c(disp_w * 0.5f, disp_h * 0.12f);
        bdl->AddRectFilled({c.x - ts.x * 0.5f - 18.0f, c.y - ts.y - 14.0f}, {c.x + ts.x * 0.5f + 18.0f, c.y + ts.y + 14.0f},
                           IM_COL32(12, 18, 28, 225), 10.0f);
        bdl->AddRect({c.x - ts.x * 0.5f - 18.0f, c.y - ts.y - 14.0f}, {c.x + ts.x * 0.5f + 18.0f, c.y + ts.y + 14.0f},
                     IM_COL32(70, 165, 255, 235), 10.0f, 0, 2.0f);
        bdl->AddText({c.x - ts.x * 0.5f, c.y - ts.y * 0.5f}, IM_COL32(235, 245, 255, 255), hint);
    }


    if (!open) {
        has_capture = false;
        // floating button on the right edge
        const float r = 30.0f * s;
        const float x = disp_w - r - 14.0f * s;
        const float y = disp_h * 0.5f;
        toggle_x = x;
        toggle_y = y;
        toggle_r = r + 12.0f * s;
        toggle_visible = true;
        const bool hot = false;
        (void)hot;
        dl->AddCircleFilled({x, y}, r, IM_COL32(16, 24, 38, 205), 40);
        dl->AddCircle({x, y}, r, IM_COL32(70, 165, 255, 235), 40, 2.5f);
        const char* label = "CFG";
        const ImVec2 ts = ImGui::CalcTextSize(label);
        dl->AddText({x - ts.x * 0.5f, y - ts.y * 0.5f}, IM_COL32(225, 238, 255, 255), label);
        return;
    }
    toggle_visible = false;
    if (g_cfg.bot) game::bot_pause(400);   // never drive the HUD while the menu owns the screen

    if (!g_style_scaled) {
        g_style_scaled = true;
        scale_style_for(disp_h);
    }

    const float win_w = std::clamp(std::min(disp_w * 0.92f, disp_h * 0.62f), 520.0f, 1180.0f);
    const float win_h = std::clamp(disp_h * 0.82f, 440.0f, 900.0f);
    const ImVec2 pos((disp_w - win_w) * 0.5f, (disp_h - win_h) * 0.5f);
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus;
    bool changed = false;
    if (ImGui::Begin("Standoff 2 · 1.2.0", &open, flags)) {
        // Section picker: two large arrows + a combo with every section. This is the reliable path on a phone; the tab
        // bar underneath mirrors the same selection for anyone who wants it.
        static const char* k_labels[] = {"ESP", "Аим", "Бот", "Закуп", "Скрыт", "TG", "Инфо", "Диаг"};
        static const char* k_full[] = {"ESP / Радар", "Aimbot", "Бот", "Авто-закупка", "Скрытность", "Telegram", "Инфо", "Диагностика"};
        constexpr int k_count = 8;

        ImGui::TextDisabled("Внутренний мод: ESP · Aimbot · Auto-buy · Telegram");
        ImGui::Separator();

        const float nav_h = ImGui::GetFrameHeight();
        const float arrow_w = nav_h * 1.3f;
        if (ImGui::Button("<", ImVec2(arrow_w, nav_h))) {
            section = (section + k_count - 1) % k_count;
            force_section = section;
        }
        ImGui::SameLine();
        if (ImGui::Button(">", ImVec2(arrow_w, nav_h))) {
            section = (section + 1) % k_count;
            force_section = section;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##section", k_full[section])) {
            for (int i = 0; i < k_count; ++i) {
                if (ImGui::Selectable(k_full[i], i == section)) {
                    section = i;
                    force_section = i;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::Separator();

        const auto tab_flags = [&](int i) {
            return force_section == i ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        };
        // FittingPolicyResizeDown keeps every tab inside the bar (they shrink) instead of clipping them away, and the
        // labels are short so shrinking never hides the text completely.
        if (ImGui::BeginTabBar("main_tabs", ImGuiTabBarFlags_FittingPolicyResizeDown)) {
            if (ImGui::BeginTabItem(k_labels[0], nullptr, tab_flags(0))) {
                section = 0;
                draw_tab_esp(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[1], nullptr, tab_flags(1))) {
                section = 1;
                draw_tab_aim(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[2], nullptr, tab_flags(2))) {
                section = 2;
                draw_tab_bot(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[3], nullptr, tab_flags(3))) {
                section = 3;
                draw_tab_buy(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[4], nullptr, tab_flags(4))) {
                section = 4;
                draw_tab_stealth(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[5], nullptr, tab_flags(5))) {
                section = 5;
                draw_tab_telegram(changed);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[6], nullptr, tab_flags(6))) {
                section = 6;
                draw_tab_info(fps, now_ms);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(k_labels[7], nullptr, tab_flags(7))) {
                section = 7;
                draw_tab_diag();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        force_section = -1;
    }
    const ImVec2 wpos = ImGui::GetWindowPos();
    const ImVec2 wsize = ImGui::GetWindowSize();
    ImGui::End();
    capture = {wpos.x, wpos.y, wpos.x + wsize.x, wpos.y + wsize.y};
    has_capture = true;
    if (changed) config_mark_dirty();
}


void Menu::draw_tab_diag() {
    // Every stage of the pipeline with its state: this is the answer to "what exactly does not work" - a screenshot of
    // this tab is enough to tell which offset is dead, without adb or logcat.
    ImGui::TextWrapped("Стадии: что мод реально смог сделать на этой сборке игры.");
    ImGui::Separator();
    const int n = diag::stage_count();
    for (int i = 0; i < n; ++i) {
        const char* name = nullptr;
        const char* detail = nullptr;
        bool ok = false;
        if (!diag::stage_at(i, &name, &ok, &detail)) continue;
        ImGui::TextColored(ok ? ImVec4(0.4f, 0.95f, 0.5f, 1.0f) : ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s %s", ok ? "OK  " : "FAIL",
                           name);
        if (detail && detail[0]) ImGui::TextWrapped("     %s", detail);
    }
    ImGui::Separator();
    if (ImGui::Button("Сохранить отчёт", ImVec2(-1.0f, 0.0f))) {
        const char* p = diag::save();
        diag::line("отчёт сохранён: %s", p ? p : "не удалось");
    }
    if (ImGui::Button("Отправить отчёт в Telegram", ImVec2(-1.0f, 0.0f))) {
        if (!tg::enabled()) {
            diag::line("отчёт не отправлен: Telegram не настроен");
        } else {
            tg::enqueue("=== отчёт мода ===\n" + diag::text());
            diag::line("отчёт отправлен в Telegram");
        }
    }
    ImGui::TextDisabled("Файл: %s", diag::path());
    ImGui::Separator();
    static char copy_buf[1];
    (void)copy_buf;
    if (ImGui::BeginChild("##report", ImVec2(0, 0), true)) {
        const std::string r = diag::text();
        ImGui::TextUnformatted(r.c_str());
    }
    ImGui::EndChild();
}

}  // namespace menu
