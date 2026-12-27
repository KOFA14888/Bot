#include "esp.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace esp {
namespace {

inline ImU32 col(float r, float g, float b, float a = 1.0f) { return ImGui::ColorConvertFloat4ToU32({r, g, b, a}); }

struct TeamColors {
    ImU32 box, fill, text, snap, radar;
};

TeamColors colors_for(bool enemy) {
    if (enemy) return {col(1.0f, 0.25f, 0.25f), col(1.0f, 0.25f, 0.25f, 0.10f), col(1.0f, 0.92f, 0.92f), col(1.0f, 0.25f, 0.25f, 0.85f), col(1.0f, 0.25f, 0.25f)};
    return {col(0.35f, 0.95f, 0.45f), col(0.35f, 0.95f, 0.45f, 0.08f), col(0.9f, 1.0f, 0.9f), col(0.35f, 0.95f, 0.45f, 0.7f), col(0.35f, 0.95f, 0.45f)};
}

void draw_shadow_text(ImDrawList* dl, ImVec2 pos, ImU32 color, const char* text) {
    dl->AddText({pos.x + 1.0f, pos.y + 1.0f}, IM_COL32(0, 0, 0, 200), text);
    dl->AddText(pos, color, text);
}

void draw_radar(ImDrawList* dl, float w, float h, const game::Snapshot& snap, const Config& cfg) {
    const float radius = std::clamp(std::min(w, h) * 0.15f, 70.0f, 190.0f);
    const float margin = radius * 0.35f + 12.0f;
    const ImVec2 center(margin + radius, h - margin - radius);
    const float range = cfg.radar_range > 5.0f ? cfg.radar_range : 60.0f;
    const float scale = radius / range;

    dl->AddCircleFilled(center, radius, IM_COL32(10, 14, 20, 150), 48);
    dl->AddCircle(center, radius, IM_COL32(140, 180, 255, 170), 64, 1.5f);
    dl->AddCircle(center, radius * 0.5f, IM_COL32(140, 180, 255, 60), 48, 1.0f);
    dl->AddLine({center.x - radius, center.y}, {center.x + radius, center.y}, IM_COL32(140, 180, 255, 50), 1.0f);
    dl->AddLine({center.x, center.y - radius}, {center.x, center.y + radius}, IM_COL32(140, 180, 255, 50), 1.0f);

    const float sy = std::sin(snap.yaw), cy = std::cos(snap.yaw);
    auto to_radar = [&](float wx, float wz, ImVec2& out) -> bool {
        const float dx = wx - snap.lx, dz = wz - snap.lz;
        const float fwd = dx * sy + dz * cy;
        const float right = dx * cy - dz * sy;
        out = {center.x + right * scale, center.y - fwd * scale};
        const float r = std::sqrt(right * right + fwd * fwd) * scale;
        return r <= radius;
    };

    // local player arrow (always points up because the radar is rotated by the local yaw)
    const ImVec2 tip(center.x, center.y - 9.0f), l(center.x - 6.0f, center.y + 7.0f), r(center.x + 6.0f, center.y + 7.0f);
    dl->AddTriangleFilled(tip, l, r, IM_COL32(255, 255, 255, 235));

    for (const game::Entity& e : snap.ents) {
        if (!e.alive) continue;
        if (!e.enemy && !cfg.esp_radar_allies) continue;
        ImVec2 p;
        const bool in_range = to_radar(e.x, e.z, p);
        const TeamColors tc = colors_for(e.enemy);
        if (in_range) {
            dl->AddCircleFilled(p, 4.5f, tc.radar, 12);
            dl->AddCircle(p, 5.5f, IM_COL32(0, 0, 0, 190), 12, 1.2f);
        } else {
            // clamp to the rim with a small notch so off-range enemies still show direction
            const float dx = p.x - center.x, dy = p.y - center.y;
            const float l2 = std::sqrt(dx * dx + dy * dy);
            if (l2 > 1.0f) {
                const ImVec2 q(center.x + dx / l2 * (radius - 5.0f), center.y + dy / l2 * (radius - 5.0f));
                dl->AddCircleFilled(q, 3.0f, tc.radar, 10);
            }
        }
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "RADAR %.0fm", range);
    dl->AddText({center.x - radius, center.y + radius + 3.0f}, IM_COL32(190, 210, 255, 220), buf);
}

}  // namespace

void draw(float disp_w, float disp_h, const game::Snapshot& snap, const Config& cfg) {
    if (disp_w <= 1.0f || disp_h <= 1.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    if (!snap.have_local || snap.sw <= 0 || snap.sh <= 0) {
        if (cfg.esp_radar) draw_radar(dl, disp_w, disp_h, snap, cfg);
        return;
    }
    // Camera pixel space -> surface pixel space (render scale can differ from the surface size).
    const float kx = disp_w / float(snap.sw);
    const float ky = disp_h / float(snap.sh);
    const float cx = disp_w * 0.5f, cy = disp_h * 0.5f;

    // ---- FOV circle ----
    if (cfg.aim && cfg.aim_fov_draw) {
        const float r = snap.aim_radius_px * ky;
        dl->AddCircle({cx, cy}, r, IM_COL32(255, 255, 255, 150), 72, 1.6f);
        dl->AddCircle({cx, cy}, r + 1.5f, IM_COL32(0, 0, 0, 110), 72, 1.2f);
    }

    // ---- players ----
    if (cfg.esp) {
        const float font_size = ImGui::GetFontSize();
        for (const game::Entity& e : snap.ents) {
            if (!e.enemy && !cfg.esp_allies) continue;
            const bool enemy = e.enemy;
            const TeamColors tc = colors_for(enemy);
            const bool targeted = e.is_target;

            if (e.on_screen) {
                float x0 = e.x0 * kx, x1 = e.x1 * kx;
                const float y0 = e.y0 * ky, y1 = e.y1 * ky;
                // A player is taller than wide. A box that comes out wider than it is tall means one projected corner
                // was off, and that is exactly the flat "расплющенный" rectangle from the screenshot: shrink the width
                // around the box centre instead of drawing a pancake.
                float bw = x1 - x0, bh = y1 - y0;
                if (bh > 2.0f && bw > bh * 0.85f) {
                    const float mid = (x0 + x1) * 0.5f;
                    const float half = bh * 0.36f;
                    x0 = mid - half;
                    x1 = mid + half;
                    bw = x1 - x0;
                }
                if (cfg.esp_box) {
                    if (targeted) {
                        dl->AddRectFilled({x0, y0}, {x1, y1}, col(1.0f, 0.9f, 0.2f, 0.10f));
                        dl->AddRect({x0 - 1.0f, y0 - 1.0f}, {x1 + 1.0f, y1 + 1.0f}, col(1.0f, 0.9f, 0.2f), 0.0f, 0, 2.4f);
                    }
                    dl->AddRectFilled({x0, y0}, {x1, y1}, tc.fill);
                    dl->AddRect({x0 - 1.0f, y0 - 1.0f}, {x1 + 1.0f, y1 + 1.0f}, IM_COL32(0, 0, 0, 220), 0.0f, 0, 3.6f);
                    dl->AddRect({x0, y0}, {x1, y1}, tc.box, 0.0f, 0, 2.2f);
                }
                if (cfg.esp_hp && e.max_hp > 0.01f) {
                    const float frac = std::clamp(e.hp / e.max_hp, 0.0f, 1.0f);
                    const float bar_w = std::clamp(bw * 0.09f, 4.0f, 9.0f);
                    const float gap = 5.0f;
                    const float bx0 = x0 - gap - bar_w, bx1 = x0 - gap;
                    dl->AddRectFilled({bx0 - 1.2f, y0 - 1.2f}, {bx1 + 1.2f, y1 + 1.2f}, IM_COL32(0, 0, 0, 210));
                    const ImU32 hpc = frac > 0.5f ? col(0.3f, 0.95f, 0.35f) : frac > 0.25f ? col(1.0f, 0.8f, 0.2f) : col(1.0f, 0.25f, 0.25f);
                    const float fy0 = y1 - bh * frac;
                    dl->AddRectFilled({bx0, fy0}, {bx1, y1}, hpc);
                }
                if (cfg.esp_snap) {
                    dl->AddLine({cx, disp_h - 2.0f}, {x0 + bw * 0.5f, y1}, tc.snap, 1.6f);
                }
                if (cfg.esp_dist) {
                    char buf[48];
                    std::snprintf(buf, sizeof buf, "%d м", int(e.dist + 0.5f));
                    const ImVec2 ts = ImGui::CalcTextSize(buf);
                    dl->AddRectFilled({x0 + bw * 0.5f - ts.x * 0.5f - 3.0f, y1 + 2.0f}, {x0 + bw * 0.5f + ts.x * 0.5f + 3.0f, y1 + ts.y + 4.0f},
                                      IM_COL32(0, 0, 0, 150), 3.0f);
                    draw_shadow_text(dl, {x0 + bw * 0.5f - ts.x * 0.5f, y1 + 3.0f}, tc.text, buf);
                }
                if (e.alive && e.max_hp > 0.01f) {
                    // tiny hp text above the box
                    char hb[24];
                    std::snprintf(hb, sizeof hb, "%d hp", int(e.hp + 0.5f));
                    const ImVec2 ts = ImGui::CalcTextSize(hb);
                    if (font_size > 0) draw_shadow_text(dl, {x0 + bw * 0.5f - ts.x * 0.5f, y0 - ts.y - 2.0f}, tc.text, hb);
                }
            }
            // aim target marker
            if (targeted && snap.aim_active && e.on_screen) {
                const ImVec2 p(snap.aim_sx * kx, snap.aim_sy * ky);
                dl->AddCircle(p, 7.0f, col(1.0f, 0.9f, 0.2f), 16, 2.0f);
                dl->AddCircleFilled(p, 2.2f, col(1.0f, 0.9f, 0.2f));
            }
        }
    }

    if (cfg.esp_radar) draw_radar(dl, disp_w, disp_h, snap, cfg);
}

}  // namespace esp
