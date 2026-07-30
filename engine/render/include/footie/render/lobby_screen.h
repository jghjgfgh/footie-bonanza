#pragma once

// The online lobby (DESIGN.md 3.7, Phase 8).
//
// What sat here before was a single centred line of text — "waiting for a
// player" — and then the match began. That is the whole of what an online player
// ever saw of the other machine, which is a strange thing for a game whose base
// content is mods: the two sides had already exchanged their mod lists, agreed
// they matched, and thrown the answer away without showing anybody.
//
// So this is the wait, drawn properly. Who is here, what build and mods they are
// running, how far away they are, and whether the machines agree — before
// kickoff, where it can still be read, rather than only as a refusal after.
//
// It is a view and nothing else: it reads what the session already knows and
// draws it. Everything shown was decided by the handshake, and there is no
// button here that could change any of it.
//
// It takes the peer views rather than the Session, deliberately: the views are
// plain data, so the arrangement can be built and tested without standing up a
// transport, and render's dependency on the net layer stays a header, not a link.

#include <string>
#include <vector>

#include "footie/net/session.h"
#include "footie/render/typography.h"

namespace fb {

// One machine in the lobby, as it is drawn.
struct LobbySide {
    std::string name;
    std::string buildLabel;
    std::vector<ContentEntry> content;
    bool connected = false;
    bool ready = false;        // handshake complete, content known
    int roundTripMs = -1;      // -1 for the local machine, which has no ping to itself
    bool local = false;
};

// Arranges the local machine and the session's peers into drawable sides. The
// local machine is always first — "you are the left card" is a rule worth being
// able to rely on. Split from the drawing so this much can be tested without a
// window: the layout is a matter of taste, but "the joiner is shown the host's
// mods" is a fact.
std::vector<LobbySide> lobbySides(const SessionIdentity& self,
                                  const std::vector<SessionPeerView>& peers);

// Whether every side whose handshake has finished lists identical content. A
// session that connected always agrees — the handshake refuses anything else — so
// today this returns true whenever it is asked; it exists so the lobby's claim of
// agreement is computed from what is on screen rather than assumed from the fact
// of being connected.
bool lobbyAgrees(const std::vector<LobbySide>& sides);

class LobbyScreen {
public:
    // `status` is the session's own account of what it is doing ("waiting for a
    // player on port 7777", "connecting to 192.168.1.4"), which this screen has no
    // other way of knowing.
    void draw(const Typography& type, const std::vector<LobbySide>& sides,
              const std::string& status) const;
};

}  // namespace fb
