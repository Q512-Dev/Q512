// Dark and gold look for the Q512 wallet, plus a few drawing helpers.
#pragma once

#include "imgui.h"

#include <cstddef>

namespace q512::gui {
struct Fonts;
}

namespace q512::gui::theme {

inline const ImVec4 Bg{0.063f, 0.063f, 0.059f, 1.0f};        // #10100f
inline const ImVec4 Panel{0.078f, 0.075f, 0.071f, 1.0f};     // #141312
inline const ImVec4 Card{0.106f, 0.102f, 0.094f, 1.0f};      // #1b1a18
inline const ImVec4 Inset{0.071f, 0.067f, 0.059f, 1.0f};     // #12110f
inline const ImVec4 Border{0.216f, 0.200f, 0.176f, 1.0f};    // #37332d
inline const ImVec4 Text{0.933f, 0.918f, 0.882f, 1.0f};      // #eeeae1
inline const ImVec4 Cream{0.957f, 0.918f, 0.820f, 1.0f};     // #f4ead1
inline const ImVec4 Muted{0.604f, 0.584f, 0.545f, 1.0f};     // #9a958b
inline const ImVec4 Faint{0.420f, 0.404f, 0.373f, 1.0f};     // #6b675f
inline const ImVec4 Gold{0.831f, 0.663f, 0.310f, 1.0f};      // #d4a94f
inline const ImVec4 GoldBright{0.941f, 0.788f, 0.420f, 1.0f};// #f0c96b
inline const ImVec4 GoldDeep{0.165f, 0.141f, 0.094f, 1.0f};  // #2a2418
inline const ImVec4 GoldBg{0.125f, 0.110f, 0.078f, 1.0f};    // #201c14
inline const ImVec4 Green{0.608f, 0.773f, 0.620f, 1.0f};     // #9bc59e
inline const ImVec4 GreenBg{0.118f, 0.188f, 0.149f, 1.0f};   // #1e3026
inline const ImVec4 Amber{0.835f, 0.710f, 0.431f, 1.0f};     // #d5b56e
inline const ImVec4 AmberBg{0.176f, 0.153f, 0.114f, 1.0f};   // #2d271d
inline const ImVec4 Red{0.875f, 0.608f, 0.608f, 1.0f};       // #df9b9b
inline const ImVec4 RedBg{0.196f, 0.114f, 0.114f, 1.0f};     // #321d1d

void Apply(float scale);
float Scale();

void Pill(const char* text, const ImVec4& fg, const ImVec4& bg);
float PillWidth(const char* text);
bool NavButton(const char* label, bool active);
bool GoldButton(const char* label, const ImVec2& size = ImVec2(0, 0));
bool DangerButton(const char* label, const ImVec2& size = ImVec2(0, 0));
bool Segment(const char* label, bool active, const ImVec2& size);
bool RoundPlus(const char* id, float radius);
void BeginCard(const char* id, const ImVec2& size, const ImVec4& bg = Card);
void EndCard();
void Caption(const Fonts& fonts, const char* text);
void PageTitle(const Fonts& fonts, const char* title, const char* subtitle);
void ProgressBar(float fraction, const ImVec2& size, const ImVec4& color = Gold);

// Input wrappers that add a right-click menu: Paste, Copy, Cut, Select all.
// Password fields disable Copy and Cut. Read-only fields disable Cut and Paste.
bool InputText(const char* label, char* buf, std::size_t buf_size, ImGuiInputTextFlags flags = 0);
bool InputTextWithHint(const char* label, const char* hint, char* buf, std::size_t buf_size,
                       ImGuiInputTextFlags flags = 0, ImGuiInputTextCallback callback = nullptr, void* user_data = nullptr);
bool InputTextMultiline(const char* label, char* buf, std::size_t buf_size, const ImVec2& size = ImVec2(0, 0),
                        ImGuiInputTextFlags flags = 0);
// Right-click menu for the last item, operating on buf (must outlive the popup).
void TextContextMenu(char* buf, std::size_t buf_size, ImGuiInputTextFlags flags = 0);
// Right-click menu for a read-only string shown as the last item (Copy / Select all;
// Cut and Paste are listed but disabled).
void ReadOnlyTextContextMenu(const char* text, const char* menu_id);

} // namespace q512::gui::theme
