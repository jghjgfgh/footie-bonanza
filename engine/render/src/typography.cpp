#include "footie/render/typography.h"

#include <filesystem>

#include "footie/core/log.h"

namespace fb {
namespace {

// Baked once at a size large enough that everything else is a downscale. Upscaling
// a glyph atlas is what made the old bitmap font look chewed.
constexpr int kAtlasSize = 96;

Font loadFace(const std::filesystem::path& path, bool& ok) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        ok = false;
        return GetFontDefault();
    }
    Font font = LoadFontEx(path.string().c_str(), kAtlasSize, nullptr, 0);
    if (font.texture.id == 0) {
        ok = false;
        return GetFontDefault();
    }
    // Bilinear, because every draw is a downscale from the atlas size.
    SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
    ok = true;
    return font;
}

}  // namespace

bool Typography::load(const std::string& assetsDirectory) {
    const std::filesystem::path fonts = std::filesystem::path(assetsDirectory) / "fonts";

    bool a = false;
    bool b = false;
    bool c = false;
    ui_ = loadFace(fonts / "Barlow-Regular.ttf", a);
    uiBold_ = loadFace(fonts / "Barlow-SemiBold.ttf", b);
    display_ = loadFace(fonts / "BebasNeue-Regular.ttf", c);

    loaded_ = a && b && c;
    if (!loaded_) {
        logWarn("typography: falling back to the built-in font for some faces ({})",
                fonts.string());
    }
    return loaded_;
}

void Typography::unload() {
    if (!loaded_) return;
    UnloadFont(ui_);
    UnloadFont(uiBold_);
    UnloadFont(display_);
    loaded_ = false;
}

const Font& Typography::face(TypeFace which) const {
    switch (which) {
        case TypeFace::UiBold:  return uiBold_;
        case TypeFace::Display: return display_;
        case TypeFace::Ui:      break;
    }
    return ui_;
}

Vector2 Typography::measure(TypeFace which, const char* text, float size) const {
    return MeasureTextEx(face(which), text, size, spacingFor(size));
}

Vector2 Typography::draw(TypeFace which, const char* text, Vector2 at, float size,
                         Color colour) const {
    DrawTextEx(face(which), text, at, size, spacingFor(size), colour);
    return measure(which, text, size);
}

Vector2 Typography::drawShadowed(TypeFace which, const char* text, Vector2 at, float size,
                                 Color colour) const {
    const float offset = std::max(1.0f, size * 0.06f);
    DrawTextEx(face(which), text, Vector2{at.x + offset, at.y + offset}, size, spacingFor(size),
               Color{0, 0, 0, 190});
    DrawTextEx(face(which), text, at, size, spacingFor(size), colour);
    return measure(which, text, size);
}

Vector2 Typography::drawCentred(TypeFace which, const char* text, float y, float size,
                                Color colour) const {
    const Vector2 measured = measure(which, text, size);
    const float x = (static_cast<float>(GetScreenWidth()) - measured.x) * 0.5f;
    return drawShadowed(which, text, Vector2{x, y}, size, colour);
}

}  // namespace fb
