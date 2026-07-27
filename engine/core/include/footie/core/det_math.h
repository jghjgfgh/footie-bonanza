#pragma once

// Transcendental functions the simulation can rely on (DESIGN.md 3.5 rule 4).
//
// The C library's are not usable here, and this is not a theoretical objection.
// Between glibc 2.39 (Ubuntu 24.04) and glibc 2.43 (Ubuntu 26.04), `atan2f`
// returns a different answer for 16.5% of inputs and `acosf` for 6% — one bit
// each time. The simulation turns a character to face the way it is moving with
// `atan2`, so two machines running the *same binary* on those two distributions
// disagreed about a rotation on the first tick of the first match, and the desync
// tripwire ended the session fourteen ticks later. Jolt hit this years ago and
// says so at the top of its own Trigonometry.h; we were calling std::atan2.
//
// Everything here is built from +, -, *, / and sqrt, which IEEE 754 requires to be
// correctly rounded — so they give bit-identical results on any conforming machine
// running the same instructions. That last part is why -ffp-contract=off matters
// too: fusing a*b+c into an FMA changes the rounding, and the build already
// forbids it for the simulation targets.
//
// Accuracy is far better than the game needs — around a hundredth of a float ULP,
// because the polynomials are evaluated in double and rounded once. What matters
// is not that they are more accurate than the C library's, but that they are the
// same everywhere.
//
// Presentation is free to keep using std::sin: nothing a renderer computes has to
// match another machine.

namespace fb {

// The angle functions take and return radians, and behave like their std
// counterparts for every input the simulation can produce, including the
// quadrant and sign conventions of atan2.
float detSin(float x);
float detCos(float x);
void detSinCos(float x, float& sinOut, float& cosOut);   // cheaper together

float detAtan(float x);
float detAtan2(float y, float x);

float detAsin(float x);
float detAcos(float x);

// Only for a positive base, which is all the simulation asks for (easing curves
// over a 0..1 fraction). A negative base returns 0 rather than a NaN, because a
// NaN in the simulation is a desync everywhere at once rather than a wrong answer
// in one place.
float detPow(float base, float exponent);

}  // namespace fb
