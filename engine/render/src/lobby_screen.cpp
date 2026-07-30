#include "footie/render/lobby_screen.h"

#include <algorithm>
#include <cstddef>

#include "raylib.h"

namespace fb {

std::vector<LobbySide> lobbySides(const SessionIdentity& self,
                                  const std::vector<SessionPeerView>& peers) {
    std::vector<LobbySide> sides;
    sides.reserve(peers.size() + 1);

    LobbySide mine;
    mine.name = self.displayName.empty() ? "you" : self.displayName;
    mine.buildLabel = self.buildLabel;
    mine.content = self.content;
    mine.connected = true;
    mine.ready = true;
    mine.local = true;
    sides.push_back(std::move(mine));

    for (const SessionPeerView& peer : peers) {
        LobbySide side;
        side.name = peer.name.empty() ? "opponent" : peer.name;
        side.buildLabel = peer.buildLabel;
        side.content = peer.content;
        side.connected = peer.connected;
        side.ready = peer.ready;
        side.roundTripMs = peer.roundTripMs;
        sides.push_back(std::move(side));
    }
    return sides;
}

bool lobbyAgrees(const std::vector<LobbySide>& sides) {
    // Sorted by id before comparing, so two machines that loaded the same mods in
    // a different order still agree — load order matters to the simulation, and
    // the handshake hashes it, but a *list* in a different order is the same list.
    const auto canonical = [](std::vector<ContentEntry> list) {
        std::sort(list.begin(), list.end(),
                  [](const ContentEntry& a, const ContentEntry& b) { return a.id < b.id; });
        return list;
    };

    bool haveReference = false;
    std::vector<ContentEntry> reference;
    for (const LobbySide& side : sides) {
        // A side mid-handshake has not said what it is running yet, and an empty
        // answer is not a disagreement.
        if (!side.ready) continue;

        std::vector<ContentEntry> theirs = canonical(side.content);
        if (!haveReference) {
            reference = std::move(theirs);
            haveReference = true;
            continue;
        }
        if (theirs.size() != reference.size()) return false;
        for (std::size_t i = 0; i < theirs.size(); ++i) {
            if (theirs[i].id != reference[i].id || theirs[i].version != reference[i].version ||
                theirs[i].sourceHash != reference[i].sourceHash) {
                return false;
            }
        }
    }
    return true;
}

void LobbyScreen::draw(const Typography& type, const std::vector<LobbySide>& sides,
                       const std::string& status) const {
    const float width = static_cast<float>(GetScreenWidth());
    const float height = static_cast<float>(GetScreenHeight());
    const float scale = height >= 1300 ? 1.4f : (height >= 760 ? 1.0f : 0.75f);

    ClearBackground(Color{9, 12, 18, 255});

    type.drawCentred(TypeFace::Display, "ONLINE LOBBY", height * 0.06f, 64.0f * scale,
                     Color{255, 225, 140, 255});
    type.drawCentred(TypeFace::Ui, status.c_str(), height * 0.17f, 20.0f * scale,
                     Color{170, 185, 210, 255});

    // One card per machine, and always at least two: an empty outline is how the
    // host knows the screen is waiting for somebody rather than finished.
    const int cards = std::max(2, static_cast<int>(sides.size()));
    const float cardWidth = width * 0.28f;
    const float cardHeight = height * 0.46f;
    const float gap = width * 0.03f;
    const float totalWidth = cardWidth * static_cast<float>(cards) +
                             gap * static_cast<float>(cards - 1);
    const float left = (width - totalWidth) * 0.5f;
    const float top = height * 0.24f;

    for (int i = 0; i < cards; ++i) {
        const float x = left + static_cast<float>(i) * (cardWidth + gap);
        const bool present = i < static_cast<int>(sides.size());

        const Color border = present ? Color{90, 130, 190, 255} : Color{60, 72, 92, 255};
        DrawRectangleRounded(Rectangle{x, top, cardWidth, cardHeight}, 0.05f, 8,
                             present ? Color{18, 22, 32, 235} : Color{13, 16, 24, 180});
        DrawRectangleRoundedLines(Rectangle{x, top, cardWidth, cardHeight}, 0.05f, 8, border);

        const float pad = 16.0f * scale;
        float y = top + pad;

        if (!present) {
            const float labelSize = 19.0f * scale;
            const Vector2 measured = type.measure(TypeFace::Ui, "waiting...", labelSize);
            type.draw(TypeFace::Ui, "waiting...",
                      Vector2{x + (cardWidth - measured.x) * 0.5f, top + cardHeight * 0.47f},
                      labelSize, Color{80, 95, 120, 255});
            continue;
        }

        const LobbySide& side = sides[static_cast<std::size_t>(i)];

        const float nameSize = 24.0f * scale;
        type.draw(TypeFace::UiBold,
                  side.local ? TextFormat("%s (you)", side.name.c_str()) : side.name.c_str(),
                  Vector2{x + pad, y}, nameSize, Color{235, 240, 250, 255});
        y += nameSize * 1.35f;

        const float smallSize = 16.0f * scale;
        if (!side.buildLabel.empty()) {
            type.draw(TypeFace::Ui, TextFormat("build %s", side.buildLabel.c_str()),
                      Vector2{x + pad, y}, smallSize, Color{140, 155, 180, 255});
            y += smallSize * 1.3f;
        }
        if (side.roundTripMs >= 0) {
            type.draw(TypeFace::Ui, TextFormat("%d ms", side.roundTripMs), Vector2{x + pad, y},
                      smallSize, Color{140, 155, 180, 255});
            y += smallSize * 1.3f;
        }
        if (!side.ready) {
            type.draw(TypeFace::Ui, side.connected ? "checking content..." : "connecting...",
                      Vector2{x + pad, y}, smallSize, Color{220, 180, 90, 255});
            continue;
        }

        y += smallSize * 0.8f;
        type.draw(TypeFace::UiBold, TextFormat("mods (%d)", static_cast<int>(side.content.size())),
                  Vector2{x + pad, y}, smallSize, Color{170, 185, 210, 255});
        y += smallSize * 1.5f;

        // The list itself, capped to what fits: a machine with fifty mods gets a
        // count, not a scrollbar.
        const int fits = static_cast<int>((top + cardHeight - pad - y) / (smallSize * 1.3f));
        const int shown = std::min(static_cast<int>(side.content.size()), std::max(0, fits - 1));
        for (int m = 0; m < shown; ++m) {
            const ContentEntry& entry = side.content[static_cast<std::size_t>(m)];
            type.draw(TypeFace::Ui, TextFormat("%s %s", entry.id.c_str(), entry.version.c_str()),
                      Vector2{x + pad, y}, smallSize, Color{200, 215, 235, 255});
            y += smallSize * 1.3f;
        }
        if (shown < static_cast<int>(side.content.size())) {
            type.draw(TypeFace::Ui,
                      TextFormat("+%d more", static_cast<int>(side.content.size()) - shown),
                      Vector2{x + pad, y}, smallSize, Color{140, 155, 180, 255});
        }
    }

    // The parity line. Only claimed once there are two finished handshakes to
    // compare — "matches" with nobody to match against is just noise.
    int readySides = 0;
    for (const LobbySide& side : sides) {
        if (side.ready) ++readySides;
    }
    if (readySides >= 2) {
        const bool agrees = lobbyAgrees(sides);
        type.drawCentred(TypeFace::UiBold,
                         agrees ? "both machines are running the same content"
                                : "content differs - this session cannot start",
                         top + cardHeight + 24.0f * scale, 18.0f * scale,
                         agrees ? Color{120, 220, 140, 255} : Color{235, 160, 80, 255});
    }

    type.drawCentred(TypeFace::Ui, "escape to cancel", height * 0.93f, 16.0f * scale,
                     Color{110, 125, 150, 255});
}

}  // namespace fb
