#pragma once

// The process-wide ENet init refcount, shared between the transport and
// discovery so that whichever closes last is the one that tears ENet down.
// Internal to engine/net: nothing outside the library opens raw sockets.

namespace fb {
bool acquireEnet();
void releaseEnet();
}  // namespace fb
