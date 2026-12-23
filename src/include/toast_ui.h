#pragma once

#include <algorithm>
#include <cmath>
#include <imgui.h>

namespace toast_ui {

inline constexpr float DefaultScale = 0.65f;
inline constexpr float MinScale = 0.3f;
inline constexpr float MaxScale = 2.0f;

inline float NormalizeScale(float scale) {
    return std::isfinite(scale) ? std::clamp(scale, MinScale, MaxScale) : DefaultScale;
}

// Keep the original font size at the default slider value. ImGui 1.92
// rasterizes at the requested size, rather than stretching a fixed bitmap.
class FontScope {
public:
    FontScope(ImFont* toastFont, float scale) {
        ImFont* font = toastFont && toastFont->IsLoaded() ? toastFont : ImGui::GetFont();
        const float baseSize = font == toastFont ? font->LegacySize : ImGui::GetStyle().FontSizeBase;
        ImGui::PushFont(font, baseSize * (NormalizeScale(scale) / DefaultScale));
    }

    ~FontScope() { ImGui::PopFont(); }

    FontScope(const FontScope&) = delete;
    FontScope& operator=(const FontScope&) = delete;
};

// Align the complete toast, not a capped width that differs from the drawn box.
inline float OnscreenX(float screenWidth, float toastWidth, float padding) {
    return std::max(padding, screenWidth - toastWidth - padding);
}

} // namespace toast_ui
