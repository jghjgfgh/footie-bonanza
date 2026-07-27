#pragma once

// Super Strike meter scoring (DESIGN.md 4.4).
//
// One place owns the arithmetic because three of them need it and they must
// agree: the character FSM grades each click, the keeper turns the result into a
// save chance, and the HUD has to show the player the same number that decided
// their shot. A HUD that computes "how good was that?" its own way is a HUD that
// eventually lies.

#include <cmath>

#include "footie/core/det_math.h"

#include "footie/core/event_catalog.h"
#include "footie/core/tuning.h"

namespace fb {

// How close one click was, as 0..1 rather than a bucket.
//
// 1.0 anywhere inside the perfect window, falling linearly to 0 at the outer edge
// of the ok window, and 0 outside it. Buckets alone cannot express "nearly
// perfect" — which is exactly what the keeper needs in order to give a nearly
// perfect strike nearly no chance of being saved.
inline float superClickAccuracy(const SuperTuning& t, float cursor) {
    const float offset = std::abs(cursor - 0.5f);
    if (offset <= t.perfectWindow) return 1.0f;
    const float span = t.okWindow - t.perfectWindow;
    if (span <= 0.0f) return 0.0f;
    const float accuracy = (t.okWindow - offset) / span;
    return accuracy < 0.0f ? 0.0f : (accuracy > 1.0f ? 1.0f : accuracy);
}

// The label for one click. Kept alongside the continuous score because words are
// what the player reads; the number is what the simulation uses.
inline SuperMeterResult superClickGrade(const SuperTuning& t, float cursor) {
    const float offset = std::abs(cursor - 0.5f);
    if (offset <= t.perfectWindow) return SuperMeterResult::Perfect;
    if (offset <= t.goodWindow) return SuperMeterResult::Good;
    if (offset <= t.okWindow) return SuperMeterResult::Ok;
    return SuperMeterResult::Fail;
}

// Both clicks combined into one 0..1 quality.
//
// The geometric mean, so it uses both clicks rather than only the worse of them,
// but one whiffed click still drags the whole strike to zero — a Super Strike is
// only as good as its sloppier half. Fewer than two clicks is zero: not clicking
// is the worst thing you can do, not a free pass.
inline float superStrikeQuality(float accuracyA, float accuracyB, int clicks) {
    if (clicks < 2) return 0.0f;
    const float product = accuracyA * accuracyB;
    return product <= 0.0f ? 0.0f : std::sqrt(product);
}

// What the keeper is allowed to do about a strike of this quality, as a
// multiplier on the save chance the rest of the model produced.
//
// A perfect strike is unsavable — the keeper goes into the net with it — and that
// is the entire reward for hitting the meter. Everything below perfect leaves a
// chance that shrinks the closer the strike got, which is what makes the
// difference between "good" and "perfect" worth chasing.
inline float superSaveScale(const SuperTuning& t, float quality) {
    if (quality >= 1.0f) return t.perfectSaveScale;
    const float shortfall = 1.0f - (quality < 0.0f ? 0.0f : quality);
    return detPow(shortfall, t.saveScaleCurve);
}

}  // namespace fb
