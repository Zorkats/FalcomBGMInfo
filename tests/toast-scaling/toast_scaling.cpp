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
    Check(EffectiveScale(DefaultScale, false, 2160.0f) == DefaultScale, "automatic scaling is opt-in");
    Check(EffectiveScale(DefaultScale, true, 1080.0f) == DefaultScale, "1080p must retain default size");
    Check(EffectiveScale(DefaultScale, true, 2160.0f) == 1.3f, "4K must double the default scale");
    Check(std::abs(ResolutionMultiplier(true, 720.0f) - 2.0f / 3.0f) < 0.0001f, "720p multiplier");
    Check(std::abs(ResolutionMultiplier(true, 1440.0f) - 4.0f / 3.0f) < 0.0001f, "1440p multiplier");
    Check(EffectiveScale(1.0f, true, 2160.0f) == 2.0f, "manual adjustment must combine with automatic scaling");
    Check(EffectiveScale(MaxScale, true, 2160.0f) == 4.0f, "effective scale can exceed the manual slider maximum");
    Check(ResolutionMultiplier(true, 0.0f) == 1.0f, "missing output dimensions must use neutral scale");
    Check(ResolutionMultiplier(true, std::numeric_limits<float>::infinity()) == 1.0f, "invalid output dimensions must use neutral scale");
    Check(ResolutionMultiplier(true, 1.0f) == 0.25f, "minimum resolution multiplier");
    Check(ResolutionMultiplier(true, 100000.0f) == 4.0f, "maximum resolution multiplier");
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

    // A resolution change between frames must resize the actual toast font,
    // while leaving the menu font unchanged. Also exercise >2 effective scale.
    for (float height : {720.0f, 1080.0f, 1440.0f, 2160.0f, 1080.0f}) {
        io.DisplaySize = ImVec2(height * 16.0f / 9.0f, height);
        ImGui::NewFrame();
        {
            FontScope scoped(toast, EffectiveScale(DefaultScale, true, io.DisplaySize.y));
            const float expected = 28.0f * height / 1080.0f;
            Check(std::abs(ImGui::GetFontSize() - expected) <= 1.0f, "actual font must follow output height");
        }
        {
            FontScope scoped(toast, EffectiveScale(MaxScale, true, io.DisplaySize.y));
            const float expected = 28.0f * MaxScale / DefaultScale * height / 1080.0f;
            Check(std::abs(ImGui::GetFontSize() - expected) <= 1.0f, "font must not clamp effective scale to manual maximum");
        }
        Check(ImGui::GetFontSize() == menuSize, "auto scale must not alter menu font");
        ImGui::Render();
    }
    ImGui::DestroyContext();
}
