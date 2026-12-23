#include "toast_ui.h"

#include <cstdlib>
#include <iostream>
#include <limits>

void Check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

int main() {
    using namespace toast_ui;

    Check(NormalizeScale(std::numeric_limits<float>::quiet_NaN()) == DefaultScale, "invalid scale must use default");
    Check(NormalizeScale(-1.0f) == MinScale, "scale below slider range");
    Check(NormalizeScale(10.0f) == MaxScale, "scale above slider range");
    Check(OnscreenX(3840.0f, 3100.0f, 10.0f) == 730.0f, "wide toast must align its actual right edge");

    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(3840, 2160);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImFont* menu = io.Fonts->AddFontFromFileTTF("assets/mod_font.otf", 18.0f);
    ImFont* toast = io.Fonts->AddFontFromFileTTF("assets/mod_font.otf", 28.0f);
    Check(menu && toast, "test fonts must load");
    ImFontConfig japaneseConfig;
    japaneseConfig.MergeMode = true;
    Check(io.Fonts->AddFontFromFileTTF("assets/mod_font_japanese.ttf", 28.0f, &japaneseConfig) != nullptr,
          "Japanese font must load");

    ImGui::NewFrame();
    const float menuSize = ImGui::GetFontSize();
    ImFont* menuFont = ImGui::GetFont();
    float previousSize = 0.0f, previousWidth = 0.0f, previousGlyphHeight = 0.0f;
    for (float scale : {MinScale, DefaultScale, 1.3f, MaxScale}) {
        {
            FontScope scoped(toast, scale);
            const float size = ImGui::GetFontSize();
            const char* track = "Shine of Aidios";
            ImVec2 measured = ImGui::CalcTextSize(track);
            ImDrawList* draw = ImGui::GetForegroundDrawList();
            int start = draw->VtxBuffer.Size;
            draw->AddText(ImVec2(10, 10), IM_COL32_WHITE, track);
            Check(draw->VtxBuffer.Size > start, "text must produce vertices");
            float lowest = draw->VtxBuffer[start].pos.y;
            float highest = lowest;
            for (int i = start; i < draw->VtxBuffer.Size; ++i) {
                lowest = std::min(lowest, draw->VtxBuffer[i].pos.y);
                highest = std::max(highest, draw->VtxBuffer[i].pos.y);
            }
            const float glyphHeight = highest - lowest;
            Check(size > previousSize && measured.x > previousWidth && glyphHeight > previousGlyphHeight,
                  "increasing toast scale must enlarge font, measurements and drawn glyphs");
            if (scale == DefaultScale) Check(size == 28.0f, "default toast must retain old size");
            if (scale == 1.3f) Check(size == 56.0f, "twice default scale must double font size");
            Check(ImGui::CalcTextSize(u8"\u7a7a\u306e\u8ecc\u8de1").x > 0.0f, "Japanese text must measure at the scaled size");
            previousSize = size;
            previousWidth = measured.x;
            previousGlyphHeight = glyphHeight;
            std::cout << "Scale " << scale << ": font " << size << "px, text width " << measured.x
                      << "px, drawn glyph height " << glyphHeight << "px\n";
        }
        Check(ImGui::GetFont() == menuFont && ImGui::GetFontSize() == menuSize, "menu font must be restored");
    }
    {
        FontScope scoped(nullptr, 1.3f);
        Check(ImGui::GetFontSize() == menuSize * 2.0f, "missing toast font must still scale");
    }
    Check(ImGui::GetFontSize() == menuSize, "fallback must restore menu size");
    ImGui::Render();
    ImGui::DestroyContext();
}
