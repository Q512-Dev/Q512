#include "wallet_gui/fast_render.hpp"

#include "imgui.h"

#include <SDL.h>

#include <cstddef>
#include <cstdint>

namespace q512::gui {
namespace {

struct Ctx {
    SDL_Renderer* renderer;
    const ImDrawVert* vtx;
    int vtx_count;
    const ImDrawIdx* idx;
    SDL_Texture* tex;
    ImVec2 white;
};

bool Solid(const Ctx& c, ImDrawIdx i)
{
    const ImVec2& uv = c.vtx[i].uv;
    return uv.x == c.white.x && uv.y == c.white.y;
}

void Draw(const Ctx& c, int begin, int end, bool solid, SDL_BlendMode blend)
{
    if (end <= begin) return;
    const char* base = reinterpret_cast<const char*>(c.vtx);
    if (solid) SDL_SetRenderDrawBlendMode(c.renderer, blend);
    SDL_RenderGeometryRaw(c.renderer, solid ? nullptr : c.tex,
        reinterpret_cast<const float*>(base + offsetof(ImDrawVert, pos)), static_cast<int>(sizeof(ImDrawVert)),
        reinterpret_cast<const SDL_Color*>(base + offsetof(ImDrawVert, col)), static_cast<int>(sizeof(ImDrawVert)),
        solid ? nullptr : reinterpret_cast<const float*>(base + offsetof(ImDrawVert, uv)), solid ? 0 : static_cast<int>(sizeof(ImDrawVert)),
        c.vtx_count, c.idx + begin, end - begin, static_cast<int>(sizeof(ImDrawIdx)));
}

bool OpaqueUniform(const Ctx& c, int i)
{
    const ImU32 col = c.vtx[c.idx[i]].col;
    return (col >> IM_COL32_A_SHIFT & 0xFF) == 0xFF && c.vtx[c.idx[i + 1]].col == col && c.vtx[c.idx[i + 2]].col == col;
}

// SDL's software renderer blends an untextured triangle through a temporary
// surface the size of its bounding box, which is very slow for the long fan
// triangles of rounded panels. Opaque one-colour triangles need no blending,
// so they are written directly.
void Flush(const Ctx& c, int begin, int end, bool solid)
{
    if (end <= begin) return;
    if (!solid) { Draw(c, begin, end, false, SDL_BLENDMODE_BLEND); return; }
    int run = begin;
    bool run_opaque = OpaqueUniform(c, begin);
    for (int i = begin + 3; i < end; i += 3) {
        const bool opaque = OpaqueUniform(c, i);
        if (opaque != run_opaque) {
            Draw(c, run, i, true, run_opaque ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
            run = i;
            run_opaque = opaque;
        }
    }
    Draw(c, run, end, true, run_opaque ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
}

// Two triangles (a,b,c) and (a,c,d) of one colour forming an axis-aligned
// rectangle, the way ImDrawList::PrimRect emits them.
bool RectAt(const Ctx& c, int i, int count, SDL_FRect& rect, ImU32& col)
{
    if (i + 6 > count) return false;
    const ImDrawIdx* t = c.idx + i;
    if (t[3] != t[0] || t[4] != t[2]) return false;
    const ImDrawVert& a = c.vtx[t[0]];
    const ImDrawVert& b = c.vtx[t[1]];
    const ImDrawVert& cc = c.vtx[t[2]];
    const ImDrawVert& d = c.vtx[t[5]];
    if (!Solid(c, t[0]) || !Solid(c, t[1]) || !Solid(c, t[2]) || !Solid(c, t[5])) return false;
    if (a.col != b.col || a.col != cc.col || a.col != d.col) return false;
    if (!(a.pos.y == b.pos.y && b.pos.x == cc.pos.x && cc.pos.y == d.pos.y && d.pos.x == a.pos.x)) return false;
    const float x0 = a.pos.x < cc.pos.x ? a.pos.x : cc.pos.x;
    const float y0 = a.pos.y < cc.pos.y ? a.pos.y : cc.pos.y;
    rect = SDL_FRect{x0, y0, (a.pos.x < cc.pos.x ? cc.pos.x : a.pos.x) - x0, (a.pos.y < cc.pos.y ? cc.pos.y : a.pos.y) - y0};
    col = a.col;
    return true;
}

} // namespace

void RenderDrawDataSoftware(ImDrawData* draw_data, SDL_Renderer* renderer)
{
    // Coordinates stay logical: main() applies the framebuffer scale with
    // SDL_RenderSetScale, which also scales clip rectangles.
    const int fb_w = static_cast<int>(draw_data->DisplaySize.x);
    const int fb_h = static_cast<int>(draw_data->DisplaySize.y);
    if (fb_w <= 0 || fb_h <= 0) return;

    SDL_Rect old_viewport;
    SDL_Rect old_clip;
    const bool old_clip_on = SDL_RenderIsClipEnabled(renderer) == SDL_TRUE;
    SDL_RenderGetViewport(renderer, &old_viewport);
    SDL_RenderGetClipRect(renderer, &old_clip);
    SDL_RenderSetViewport(renderer, nullptr);

    const ImVec2 off = draw_data->DisplayPos;
    Ctx ctx{};
    ctx.renderer = renderer;
    ctx.white = ImGui::GetIO().Fonts->TexUvWhitePixel;

    for (int n = 0; n < draw_data->CmdListsCount; ++n) {
        const ImDrawList* list = draw_data->CmdLists[n];
        for (int ci = 0; ci < list->CmdBuffer.Size; ++ci) {
            const ImDrawCmd* cmd = &list->CmdBuffer[ci];
            if (cmd->UserCallback) {
                if (cmd->UserCallback != ImDrawCallback_ResetRenderState) cmd->UserCallback(list, cmd);
                continue;
            }
            float x0 = cmd->ClipRect.x - off.x, y0 = cmd->ClipRect.y - off.y;
            float x1 = cmd->ClipRect.z - off.x, y1 = cmd->ClipRect.w - off.y;
            if (x0 < 0) x0 = 0;
            if (y0 < 0) y0 = 0;
            if (x1 > fb_w) x1 = static_cast<float>(fb_w);
            if (y1 > fb_h) y1 = static_cast<float>(fb_h);
            if (x1 <= x0 || y1 <= y0) continue;
            const SDL_Rect clip{static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1 - x0), static_cast<int>(y1 - y0)};
            SDL_RenderSetClipRect(renderer, &clip);

            ctx.vtx = list->VtxBuffer.Data + cmd->VtxOffset;
            ctx.vtx_count = list->VtxBuffer.Size - static_cast<int>(cmd->VtxOffset);
            ctx.idx = list->IdxBuffer.Data + cmd->IdxOffset;
            ctx.tex = reinterpret_cast<SDL_Texture*>(static_cast<std::uintptr_t>(cmd->GetTexID()));
            const int count = static_cast<int>(cmd->ElemCount);

            int run_begin = 0;
            bool run_solid = false;
            int i = 0;
            while (i + 3 <= count) {
                SDL_FRect rect;
                ImU32 col = 0;
                if (RectAt(ctx, i, count, rect, col)) {
                    Flush(ctx, run_begin, i, run_solid);
                    const Uint8 r = static_cast<Uint8>(col >> IM_COL32_R_SHIFT);
                    const Uint8 g = static_cast<Uint8>(col >> IM_COL32_G_SHIFT);
                    const Uint8 b = static_cast<Uint8>(col >> IM_COL32_B_SHIFT);
                    const Uint8 a = static_cast<Uint8>(col >> IM_COL32_A_SHIFT);
                    SDL_SetRenderDrawBlendMode(renderer, a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
                    SDL_SetRenderDrawColor(renderer, r, g, b, a);
                    SDL_RenderFillRectF(renderer, &rect);
                    i += 6;
                    run_begin = i;
                    continue;
                }
                const bool solid = Solid(ctx, ctx.idx[i]) && Solid(ctx, ctx.idx[i + 1]) && Solid(ctx, ctx.idx[i + 2]);
                if (i > run_begin && solid != run_solid) {
                    Flush(ctx, run_begin, i, run_solid);
                    run_begin = i;
                }
                if (i == run_begin) run_solid = solid;
                i += 3;
            }
            Flush(ctx, run_begin, i, run_solid);
        }
    }

    SDL_RenderSetViewport(renderer, &old_viewport);
    SDL_RenderSetClipRect(renderer, old_clip_on ? &old_clip : nullptr);
}

} // namespace q512::gui
