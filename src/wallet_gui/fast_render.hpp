#pragma once

struct ImDrawData;
struct SDL_Renderer;

namespace q512::gui {

// Draws ImGui output on SDL's software renderer much faster than the stock
// backend: solid rectangles become SDL fill-rects and other solid shapes are
// drawn untextured, so only text goes through the slow textured-triangle
// path. Output is identical. Used only when the renderer is "software".
void RenderDrawDataSoftware(ImDrawData* draw_data, SDL_Renderer* renderer);

} // namespace q512::gui
