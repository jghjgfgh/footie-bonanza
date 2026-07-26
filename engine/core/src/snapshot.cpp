#include "footie/core/snapshot.h"

namespace fb {

void SnapshotBuffer::interpolate(float alpha, std::vector<EntitySnapshot>& out) const {
    const SimSnapshot& curr = current();
    out.clear();
    out.reserve(curr.entities.size());

    if (!canInterpolate()) {
        out = curr.entities;
        return;
    }

    const SimSnapshot& prev = previous();

    // Both snapshots are written in ascending entity-id order (SysSnapshot sorts
    // them, which the determinism charter requires anyway), so pairing is a
    // linear merge rather than a per-entity lookup.
    std::size_t p = 0;
    for (const EntitySnapshot& c : curr.entities) {
        while (p < prev.entities.size() && prev.entities[p].id < c.id) ++p;

        if (p < prev.entities.size() && prev.entities[p].id == c.id) {
            EntitySnapshot blended = c;
            blended.pos = lerp(prev.entities[p].pos, c.pos, alpha);
            blended.rot = slerp(prev.entities[p].rot, c.rot, alpha);
            out.push_back(blended);
        } else {
            // Spawned this tick: draw it where it is rather than sliding it in
            // from wherever the buffer happened to be.
            out.push_back(c);
        }
    }
}

}  // namespace fb
