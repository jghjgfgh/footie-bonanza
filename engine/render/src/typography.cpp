#include "footie/render/typography.h"

#include <filesystem>
#include <vector>

#include "footie/core/log.h"

namespace fb {
namespace {

// Baked once at a size large enough that everything else is a downscale. Upscaling
// a glyph atlas is what made the old bitmap font look chewed.
constexpr int kAtlasSize = 96;

// The glyphs to bake. raylib's default is ASCII only, so an em-dash or an ellipsis
// — both of which read better than the alternatives and both of which I had already
// used — came out as "?". Latin-1 covers the accented names a roster will want
// later; the tail is the typography a UI actually uses.
std::vector<int> glyphSet() {
    std::vector<int> codepoints;
    for (int c = 32; c <= 126; ++c) codepoints.push_back(c);       // ASCII
    for (int c = 0xA1; c <= 0xFF; ++c) codepoints.push_back(c);    // Latin-1 supplement
    for (const int c : {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2026, 0x00D7}) {
        codepoints.push_back(c);  // en/em dash, curly quotes, ellipsis, multiply
    }
    return codepoints;
}

Font loadFace(const std::filesystem::path& path, bool& ok) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        ok = false;
        return GetFontDefault();
    }
    std::vector<int> codepoints = glyphSet();
    Font font = LoadFontEx(path.string().c_str(), kAtlasSize, codepoints.data(),
                           static_cast<int>(codepoints.size()));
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
