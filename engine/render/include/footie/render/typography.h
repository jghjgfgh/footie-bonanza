#pragma once

// The game's type (DESIGN.md 5.4).
//
// raylib's built-in font is a 10-pixel bitmap face. It is fine for a debug print
// and wrong for everything else: scaled up it is mush, and at native size it is
// too small to read across a room, which is where a couch game is actually read
// from.
//
// Two faces, because the HUD is doing two jobs. Numbers and banners have to be
// legible in half a second from the sofa — that is Bebas Neue, condensed and loud.
// Menus, labels and the debug overlay have to be *read* — that is Barlow, which is
// a plain grotesque that does not draw attention to itself.
//
// Glyphs are baked at a large size once and scaled down, rather than a separate
// atlas per size: three sizes of two faces is six textures for no benefit when
// bilinear filtering from a 96-pixel atlas looks the same.

#include <string>

#include <raylib.h>

namespace fb {

enum class TypeFace {
    Ui,       // Barlow Regular — body text, overlay, labels
    UiBold,   // Barlow SemiBold — emphasis, menu selection, headings
    Display,  // Bebas Neue — score, clock, banners
};

class Typography {
public:
    // Loads the faces from an assets directory. Falls back to raylib's built-in
    // font for any that are missing, so a stripped install still renders words.
    bool load(const std::string& assetsDirectory);
    void unload();

    const Font& face(TypeFace which) const;

    // Draws text and returns its measured size, since almost every caller needs
    // that to lay out the next thing.
    Vector2 draw(TypeFace which, const char* text, Vector2 at, float size, Color colour) const;

    // The same, with a dark inset behind the glyphs. The pitch is bright green and
    // the surround is nearly black, so HUD text needs to survive both.
    Vector2 drawShadowed(TypeFace which, const char* text, Vector2 at, float size,
                         Color colour) const;

    Vector2 measure(TypeFace which, const char* text, float size) const;

    // Centred horizontally on the viewport, which is what banners and menu rows
    // want often enough to be worth having here.
    Vector2 drawCentred(TypeFace which, const char* text, float y, float size,
                        Color colour) const;

private:
    // Letter spacing scales with size; a fixed pixel value looks tight when large
    // and loose when small.
    static float spacingFor(float size) { return size * 0.05f; }

    Font ui_{};
    Font uiBold_{};
    Font display_{};
    bool loaded_ = false;
};

}  // namespace fb
