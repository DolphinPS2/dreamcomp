#pragma once
#include <cstdint>
#include <vector>

namespace dream::render::vmu {

constexpr std::uint32_t kTexW = 192;
constexpr std::uint32_t kTexH = 128;

struct Rect { int x = 0, y = 0, w = 0, h = 0; };

void push_lcd_frame(const std::uint8_t* data, std::size_t size);
void reload_settings();
bool update_texture(std::vector<std::uint32_t>& out_rgba, bool force_redraw);
bool is_visible();
Rect compute_viewport(std::uint32_t win_w, std::uint32_t win_h, float render_aspect);

}  // namespace dream::render::vmu
