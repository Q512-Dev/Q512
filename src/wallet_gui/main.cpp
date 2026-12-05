// q512-gui: the Q512 desktop wallet. Dear ImGui on SDL2's 2D renderer, so the
// same code builds as a static Windows .exe (MinGW) and a static musl Linux
// binary that only needs an X11 display.
#include "compat/build_info.hpp"
#include "wallet_gui/app.hpp"
#include "wallet_gui/fast_render.hpp"
#include "wallet_gui/theme.hpp"

#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_sdl2.h"
#include "backends/imgui_impl_sdlrenderer2.h"

#include <SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "wallet_gui/fonts/inter_regular.inc"
#include "wallet_gui/fonts/inter_semibold.inc"
#include "wallet_gui/fonts/cousine_regular.inc"

namespace {

void PrintHelp()
{
    std::printf(
        "q512-gui: Q512 desktop wallet\n"
        "Run it from the unpacked Q512 folder (next to q512d, q512-miner and q512.conf).\n"
        "It attaches to a q512d already listening on the RPC port from q512.conf,\n"
        "or starts q512d from the same folder.\n\n"
        "  --scale=N        interface scale (default: from screen DPI), e.g. 1.25\n"
        "  --software       use the software renderer\n"
        "  --version        print version and build commit\n"
        "  --help           this text\n");
}

} // namespace

int main(int argc, char** argv)
{
    float forced_scale = 0;
    bool software = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") { PrintHelp(); return 0; }
        if (arg == "--version") {
            std::printf("Q512 wallet %s\n", q512::kVersionWithCommit);
            return 0;
        }
        if (arg.rfind("--scale=", 0) == 0) forced_scale = static_cast<float>(std::atof(arg.c_str() + 8));
        else if (arg == "--software") software = true;
    }
    if (const char* env = std::getenv("Q512_GUI_SCALE")) if (forced_scale <= 0) forced_scale = static_cast<float>(std::atof(env));

    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
        std::fprintf(stderr, "q512-gui: cannot open a window: %s\n", SDL_GetError());
#ifndef _WIN32
        std::fprintf(stderr, "Is a desktop session running? (DISPLAY is %s)\n", std::getenv("DISPLAY") ? std::getenv("DISPLAY") : "not set");
#endif
        return 1;
    }

    float scale = 1.0f;
    float ddpi = 0;
    if (SDL_GetDisplayDPI(0, &ddpi, nullptr, nullptr) == 0 && ddpi > 0) scale = std::clamp(ddpi / 96.0f, 1.0f, 3.0f);
    if (forced_scale > 0) scale = std::clamp(forced_scale, 0.75f, 4.0f);

    SDL_DisplayMode mode{};
    int width = static_cast<int>(1360 * scale), height = static_cast<int>(860 * scale);
    if (SDL_GetDesktopDisplayMode(0, &mode) == 0) {
        width = std::min(width, mode.w - 60);
        height = std::min(height, mode.h - 90);
    }
#if Q512_ENABLE_PROVISIONAL_MAINNET
    const std::string title = std::string("Q512 Wallet ") + q512::kVersionLabel + " (devtest chain)";
#else
    const std::string title = std::string("Q512 Wallet ") + q512::kVersionLabel;
#endif
    SDL_Window* window = SDL_CreateWindow(title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, width, height,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window) { std::fprintf(stderr, "q512-gui: SDL_CreateWindow failed: %s\n", SDL_GetError()); return 1; }
    SDL_SetWindowMinimumSize(window, static_cast<int>(1000 * std::min(scale, 1.2f)), static_cast<int>(640 * std::min(scale, 1.2f)));
    SDL_Renderer* renderer = nullptr;
    if (!software) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer) { std::fprintf(stderr, "q512-gui: no renderer: %s\n", SDL_GetError()); return 1; }
    bool software_renderer = false;
    {
        SDL_RendererInfo info{};
        if (SDL_GetRendererInfo(renderer, &info) == 0 && info.name) software_renderer = std::strcmp(info.name, "software") == 0;
        if (std::getenv("Q512_GUI_STOCK_RENDER")) software_renderer = false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    static const ImWchar ranges[] = {
        0x0020, 0x00FF,   // Latin-1
        0x2010, 0x2027,   // dashes, bullets, ellipsis
        0x2190, 0x2193,   // arrows
        0x2248, 0x2248,   // approx
        0,
    };
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = false;
    q512::gui::Fonts fonts;
    fonts.body = io.Fonts->AddFontFromMemoryCompressedTTF(inter_regular_compressed_data, inter_regular_compressed_size, 16.0f * scale, &cfg, ranges);
    fonts.strong = io.Fonts->AddFontFromMemoryCompressedTTF(inter_semibold_compressed_data, inter_semibold_compressed_size, 17.0f * scale, &cfg, ranges);
    fonts.title = io.Fonts->AddFontFromMemoryCompressedTTF(inter_semibold_compressed_data, inter_semibold_compressed_size, 25.0f * scale, &cfg, ranges);
    fonts.huge = io.Fonts->AddFontFromMemoryCompressedTTF(inter_semibold_compressed_data, inter_semibold_compressed_size, 34.0f * scale, &cfg, ranges);
    fonts.mono = io.Fonts->AddFontFromMemoryCompressedTTF(cousine_regular_compressed_data, cousine_regular_compressed_size, 14.5f * scale, &cfg, ranges);
    fonts.small = io.Fonts->AddFontFromMemoryCompressedTTF(inter_semibold_compressed_data, inter_semibold_compressed_size, 12.5f * scale, &cfg, ranges);
    io.FontDefault = fonts.body;

    q512::gui::theme::Apply(scale);
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);

    {
        q512::gui::App app(fonts, scale);
        int quiet_frames = 0;
        const bool frame_stats = std::getenv("Q512_GUI_FRAME_STATS") != nullptr;
        int stat_frames = 0;
        double stat_ui = 0, stat_draw = 0, stat_present = 0;
        Uint64 stat_start = SDL_GetTicks64();
        while (!app.QuitApproved()) {
            SDL_Event event;
            // Sleep until input arrives, waking a few times a second to show
            // fresh node/miner status. Keeps the GUI off the CPU while mining.
            // Input ImGui has queued but not applied yet (fast typing is fed
            // in one key per frame) is drained without sleeping.
            const bool pending_input = GImGui->InputEventsQueue.Size > 0;
            const int wait_ms = (quiet_frames < 3 || app.Busy()) ? 16 : 250;
            bool got = pending_input ? SDL_PollEvent(&event) != 0
                                     : SDL_WaitEventTimeout(&event, wait_ms) != 0;
            while (got) {
                ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT) app.RequestQuit();
                if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE &&
                    event.window.windowID == SDL_GetWindowID(window)) app.RequestQuit();
                if (event.type == SDL_DROPFILE && event.drop.file) {
                    app.OnFilesDropped(event.drop.file);
                    SDL_free(event.drop.file);
                }
                quiet_frames = 0;
                got = SDL_PollEvent(&event) != 0;
            }
            ++quiet_frames;
            if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) continue;
            const Uint64 t0 = SDL_GetPerformanceCounter();
            ImGui_ImplSDLRenderer2_NewFrame();
            ImGui_ImplSDL2_NewFrame();
            ImGui::NewFrame();
            app.Frame();
            ImGui::Render();
            const Uint64 t1 = SDL_GetPerformanceCounter();
            SDL_RenderSetScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
            SDL_SetRenderDrawColor(renderer, 16, 16, 15, 255);
            SDL_RenderClear(renderer);
            if (software_renderer) q512::gui::RenderDrawDataSoftware(ImGui::GetDrawData(), renderer);
            else ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
            const Uint64 t2 = SDL_GetPerformanceCounter();
            SDL_RenderPresent(renderer);
            const Uint64 t3 = SDL_GetPerformanceCounter();
            if (frame_stats) {
                const double f = 1000.0 / double(SDL_GetPerformanceFrequency());
                stat_ui += (t1 - t0) * f; stat_draw += (t2 - t1) * f; stat_present += (t3 - t2) * f;
            }
            if (frame_stats) {
                ++stat_frames;
                const Uint64 now = SDL_GetTicks64();
                if (now - stat_start >= 5000) {
                    std::fprintf(stderr, "frames=%d avg_ms=%.1f ui=%.1f draw=%.1f present=%.1f vtx=%d\n", stat_frames, double(now - stat_start) / stat_frames, stat_ui / stat_frames, stat_draw / stat_frames, stat_present / stat_frames, ImGui::GetDrawData()->TotalVtxCount);
                    stat_ui = stat_draw = stat_present = 0;
                    stat_frames = 0;
                    stat_start = now;
                }
            }
        }
    }

    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
