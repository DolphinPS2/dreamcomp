#include "dream/render/vmu_overlay.h"
#include "dream/render/overlay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace dream::render::vmu {
namespace {

std::mutex g_mtx;
std::array<std::uint8_t, 192> g_raw_lcd{};
std::uint64_t g_write_seq = 0;
std::atomic<int> g_mode{1};

std::array<std::uint8_t, 192> g_active_lcd{};
std::uint64_t g_seen_seq = 0;
bool g_have_valid = false;
bool g_pending_clear = false;
std::chrono::steady_clock::time_point g_clear_at{};

int parse_mode_from_disk() {
    std::vector<std::filesystem::path> candidates;
    if (const char* s = std::getenv("DREAMCOMP_SETTINGS"); s && *s) candidates.emplace_back(s);
    if (const char* a = std::getenv("APPDATA"); a && *a) {
        candidates.emplace_back(std::filesystem::path(a) / "dreamcomp" / "ecco" / "settings.ini");
        candidates.emplace_back(std::filesystem::path(a) / "settings.ini");
    }
    if (const char* h = std::getenv("HOME"); h && *h)
        candidates.emplace_back(std::filesystem::path(h) / ".config" / "dreamcomp" / "ecco" / "settings.ini");

    for (const auto& p : candidates) {
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) continue;
        std::ifstream in(p);
        std::string l;
        while (std::getline(in, l)) {
            if (!l.empty() && l.back() == 13) l.pop_back();
            if (l.rfind("vmu_lcd", 0) == 0 && l.find(61) != std::string::npos) {
                std::string v = l.substr(l.find(61) + 1);
                while (!v.empty() && (v.front() == 32 || v.front() == 9)) v.erase(v.begin());
                while (!v.empty() && (v.back() == 32 || v.back() == 9)) v.pop_back();
                if (v == "off" || v == "false" || v == "0") return 0;
                if (v == "top-right") return 2;
                if (v == "bottom-left") return 3;
                if (v == "bottom-right") return 4;
                return 1;
            }
        }
        return 1;
    }
    return 1;
}

}  // namespace

void push_lcd_frame(const std::uint8_t* data, std::size_t size) {
    if (!data || size == 0) return;
    std::lock_guard<std::mutex> lock(g_mtx);
    std::copy_n(data, std::min(size, g_raw_lcd.size()), g_raw_lcd.begin());
    ++g_write_seq;
}

void reload_settings() {
    g_mode.store(parse_mode_from_disk(), std::memory_order_relaxed);
}

bool is_visible() {
    return g_mode.load(std::memory_order_relaxed) != 0 && g_have_valid;
}

bool update_texture(std::vector<std::uint32_t>& out_rgba, bool force_redraw) {
    if (g_mode.load(std::memory_order_relaxed) == 0) return false;

    std::array<std::uint8_t, 192> raw{};
    std::uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        raw = g_raw_lcd;
        seq = g_write_seq;
    }

    const auto now = std::chrono::steady_clock::now();
    bool changed = force_redraw;

    if (seq != g_seen_seq) {
        g_seen_seq = seq;
        bool any_bit = false;
        for (std::uint8_t b : raw) {
            if (b != 0) { any_bit = true; break; }
        }
        if (any_bit) {
            g_pending_clear = false;
            if (!g_have_valid || g_active_lcd != raw) {
                g_active_lcd = raw;
                g_have_valid = true;
                changed = true;
            }
        } else if (g_have_valid && !g_pending_clear) {
            // Задержка очистки 55 мс: убирает мигание между кадрами анимации, но мгновенно гасит экран при выходе из паузы/загрузки
            g_pending_clear = true;
            g_clear_at = now;
        }
    }

    if (g_pending_clear &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - g_clear_at).count() >= 55) {
        g_pending_clear = false;
        g_active_lcd.fill(0);
        g_have_valid = false;
        changed = true;
    }

    if (!changed) return false;

    out_rgba.assign(static_cast<std::size_t>(kTexW) * kTexH, 0x00000000u);
    if (!g_have_valid) return true;

    constexpr std::uint32_t kShadow = 0x700A0500u;
    constexpr std::uint32_t kOn     = 0xFFFFF4D8u;
    constexpr int s = 4;
    constexpr int sh = 2;
    for (int row = 0; row < 32; ++row) {
        const std::uint8_t* p = g_active_lcd.data() + 6 * (31 - row);
        for (int col = 0; col < 48; ++col) {
            const int src_col = 47 - col;
            if (((p[src_col / 8] >> (7 - (src_col % 8))) & 1u) == 0) continue;
            const int px = col * s;
            const int py = row * s;
            dream::render::fill_rect(out_rgba.data(), kTexW, kTexW, kTexH, px + sh, py + sh, s, s, kShadow);
            dream::render::fill_rect(out_rgba.data(), kTexW, kTexW, kTexH, px, py, s, s, kOn);
        }
    }
    return true;
}

Rect compute_viewport(std::uint32_t win_w, std::uint32_t win_h, float render_aspect) {
    const int mode = g_mode.load(std::memory_order_relaxed);
    const int scale = std::max(2, static_cast<int>(win_h / 280u));
    const int vw = 48 * scale;
    const int vh = 32 * scale;
    const int pad = scale * 6;
    const int game_w = (render_aspect > 0.0f && render_aspect < 1.4f)
                           ? static_cast<int>(win_h * (4.0f / 3.0f))
                           : static_cast<int>(win_w);
    const int bar = std::max(0, (static_cast<int>(win_w) - game_w) / 2);

    int vx = pad, vy = pad;
    switch (mode) {
        case 1:  // Смещено левее (0.025f), ровно под левый край иконки дельфина и шкал
            vx = (bar >= vw + 16) ? (bar - vw) / 2 : static_cast<int>(win_w * 0.025f);
            vy = (bar >= vw + 16) ? pad * 2 : static_cast<int>(win_h * 0.235f);
            break;
        case 2:
            vx = (bar >= vw + 16) ? (static_cast<int>(win_w) - bar + (bar - vw) / 2) : (static_cast<int>(win_w) - vw - pad);
            vy = (bar >= vw + 16) ? pad * 2 : pad;
            break;
        case 3:
            vx = (bar >= vw + 16) ? (bar - vw) / 2 : pad;
            vy = static_cast<int>(win_h) - vh - pad * 2;
            break;
        case 4:
        default:
            vx = (bar >= vw + 16) ? (static_cast<int>(win_w) - bar + (bar - vw) / 2) : (static_cast<int>(win_w) - vw - pad);
            vy = static_cast<int>(win_h) - vh - pad * 2;
            break;
    }
    return Rect{std::max(0, vx), std::max(0, vy), vw, vh};
}

}  // namespace dream::render::vmu
