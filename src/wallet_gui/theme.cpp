#include "wallet_gui/theme.hpp"

#include "wallet_gui/app.hpp"

#include "imgui_internal.h"

#include <algorithm>

namespace q512::gui::theme {

namespace {
float g_scale = 1.0f;
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t)
{
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}
}

float Scale() { return g_scale; }

void Apply(float scale)
{
    g_scale = scale;
    ImGuiStyle& style = ImGui::GetStyle();
    style = ImGuiStyle();
    style.WindowRounding = 10;
    style.ChildRounding = 10;
    style.FrameRounding = 7;
    style.PopupRounding = 9;
    style.GrabRounding = 6;
    style.ScrollbarRounding = 8;
    style.TabRounding = 7;
    style.WindowBorderSize = 1;
    style.ChildBorderSize = 1;
    style.FrameBorderSize = 1;
    style.PopupBorderSize = 1;
    style.WindowPadding = ImVec2(18, 16);
    style.FramePadding = ImVec2(12, 8);
    style.ItemSpacing = ImVec2(10, 9);
    style.ItemInnerSpacing = ImVec2(8, 6);
    style.ScrollbarSize = 12;
    style.GrabMinSize = 14;
    style.CellPadding = ImVec2(8, 6);
    style.SelectableTextAlign = ImVec2(0, 0.5f);
    style.ScaleAllSizes(scale);

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = Text;
    c[ImGuiCol_TextDisabled] = Faint;
    c[ImGuiCol_WindowBg] = Bg;
    c[ImGuiCol_ChildBg] = Card;
    c[ImGuiCol_PopupBg] = ImVec4(0.098f, 0.094f, 0.090f, 1.0f);
    c[ImGuiCol_Border] = Border;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = Inset;
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.098f, 0.090f, 0.078f, 1.0f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.118f, 0.106f, 0.086f, 1.0f);
    c[ImGuiCol_TitleBg] = Panel;
    c[ImGuiCol_TitleBgActive] = GoldDeep;
    c[ImGuiCol_TitleBgCollapsed] = Panel;
    c[ImGuiCol_MenuBarBg] = Panel;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.235f, 0.216f, 0.188f, 1.0f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.420f, 0.341f, 0.184f, 1.0f);
    c[ImGuiCol_ScrollbarGrabActive] = Gold;
    c[ImGuiCol_CheckMark] = GoldBright;
    c[ImGuiCol_SliderGrab] = Gold;
    c[ImGuiCol_SliderGrabActive] = GoldBright;
    c[ImGuiCol_Button] = ImVec4(0.129f, 0.122f, 0.110f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.161f, 0.145f, 0.122f, 1.0f);
    c[ImGuiCol_ButtonActive] = GoldDeep;
    c[ImGuiCol_Header] = GoldDeep;
    c[ImGuiCol_HeaderHovered] = ImVec4(0.180f, 0.157f, 0.110f, 1.0f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.240f, 0.200f, 0.120f, 1.0f);
    c[ImGuiCol_Separator] = Border;
    c[ImGuiCol_SeparatorHovered] = Gold;
    c[ImGuiCol_SeparatorActive] = GoldBright;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = Gold;
    c[ImGuiCol_ResizeGripActive] = GoldBright;
    c[ImGuiCol_Tab] = Card;
    c[ImGuiCol_TabHovered] = GoldDeep;
    c[ImGuiCol_PlotLines] = Gold;
    c[ImGuiCol_PlotHistogram] = Gold;
    c[ImGuiCol_TableHeaderBg] = Panel;
    c[ImGuiCol_TableBorderStrong] = Border;
    c[ImGuiCol_TableBorderLight] = ImVec4(0.161f, 0.149f, 0.133f, 1.0f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.015f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.420f, 0.341f, 0.184f, 0.6f);
    c[ImGuiCol_NavCursor] = Gold;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.62f);
}

float PillWidth(const char* text)
{
    return ImGui::CalcTextSize(text).x + 20 * g_scale;
}

void Pill(const char* text, const ImVec4& fg, const ImVec4& bg)
{
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(PillWidth(text), ImGui::GetFrameHeight() - 4 * g_scale);
    draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), ImGui::GetColorU32(bg), size.y / 2);
    draw->AddRect(pos, ImVec2(pos.x + size.x, pos.y + size.y), ImGui::GetColorU32(Mix(bg, fg, 0.35f)), size.y / 2);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    draw->AddText(ImVec2(pos.x + (size.x - ts.x) / 2, pos.y + (size.y - ts.y) / 2), ImGui::GetColorU32(fg), text);
    ImGui::Dummy(size);
}

bool NavButton(const char* label, bool active)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = 38 * g_scale;
    ImGui::PushID(label);
    const bool clicked = ImGui::InvisibleButton("nav", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (active || hovered) {
        draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height), ImGui::GetColorU32(active ? GoldDeep : ImVec4(1, 1, 1, 0.03f)), 7 * g_scale);
    }
    if (active) {
        draw->AddRectFilled(ImVec2(pos.x, pos.y + 8 * g_scale), ImVec2(pos.x + 3 * g_scale, pos.y + height - 8 * g_scale), ImGui::GetColorU32(Gold), 2 * g_scale);
    }
    const ImVec2 ts = ImGui::CalcTextSize(label);
    draw->AddText(ImVec2(pos.x + 16 * g_scale, pos.y + (height - ts.y) / 2), ImGui::GetColorU32(active ? GoldBright : (hovered ? Text : Muted)), label);
    return clicked;
}

bool GoldButton(const char* label, const ImVec2& size)
{
    ImGui::PushStyleColor(ImGuiCol_Button, Gold);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GoldBright);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.706f, 0.553f, 0.247f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.086f, 0.071f, 0.039f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, GoldBright);
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return clicked;
}

bool DangerButton(const char* label, const ImVec2& size)
{
    ImGui::PushStyleColor(ImGuiCol_Button, RedBg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.260f, 0.140f, 0.140f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.330f, 0.170f, 0.170f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, Red);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.388f, 0.208f, 0.208f, 1.0f));
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return clicked;
}

bool Segment(const char* label, bool active, const ImVec2& size)
{
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, GoldDeep);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, GoldDeep);
        ImGui::PushStyleColor(ImGuiCol_Text, GoldBright);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.725f, 0.584f, 0.310f, 1.0f));
    }
    const bool clicked = ImGui::Button(label, size);
    if (active) ImGui::PopStyleColor(4);
    return clicked;
}

bool RoundPlus(const char* id, float radius)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(radius * 2, radius * 2));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 c(pos.x + radius, pos.y + radius);
    draw->AddCircleFilled(c, radius, ImGui::GetColorU32(hovered ? GoldBright : Gold), 40);
    const float arm = radius * 0.45f, thick = 2.6f * g_scale;
    const ImU32 ink = ImGui::GetColorU32(ImVec4(0.086f, 0.071f, 0.039f, 1.0f));
    draw->AddLine(ImVec2(c.x - arm, c.y), ImVec2(c.x + arm, c.y), ink, thick);
    draw->AddLine(ImVec2(c.x, c.y - arm), ImVec2(c.x, c.y + arm), ink, thick);
    if (hovered) ImGui::SetTooltip("Add files to cargo");
    return clicked;
}

void BeginCard(const char* id, const ImVec2& size, const ImVec4& bg)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleColor(ImGuiCol_Border, bg.x == GoldBg.x ? ImVec4(0.333f, 0.278f, 0.176f, 1.0f) : Border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18 * g_scale, 16 * g_scale));
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
}

void EndCard()
{
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(2);
}

void Caption(const Fonts& fonts, const char* text)
{
    ImGui::PushFont(fonts.small);
    ImGui::TextColored(Gold, "%s", text);
    ImGui::PopFont();
}

void PageTitle(const Fonts& fonts, const char* title, const char* subtitle)
{
    ImGui::PushFont(fonts.title);
    ImGui::TextColored(Cream, "%s", title);
    ImGui::PopFont();
    ImGui::TextColored(Muted, "%s", subtitle);
    ImGui::Dummy(ImVec2(0, 6 * g_scale));
}

void ProgressBar(float fraction, const ImVec2& size_arg, const ImVec4& color)
{
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = size_arg.x < 0 ? ImGui::GetContentRegionAvail().x : size_arg.x;
    const ImVec2 size(width, size_arg.y);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), ImGui::GetColorU32(Inset), size.y / 2);
    const float f = std::clamp(fraction, 0.0f, 1.0f);
    if (f > 0) draw->AddRectFilled(pos, ImVec2(pos.x + std::max(size.y, size.x * f), pos.y + size.y), ImGui::GetColorU32(color), size.y / 2);
    ImGui::Dummy(size);
}

} // namespace q512::gui::theme
