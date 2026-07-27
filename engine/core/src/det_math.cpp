#include "footie/core/det_math.h"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace fb {
namespace {

// Everything below is written in terms of +, -, *, / and sqrt on doubles, with the
// result rounded to float exactly once at the end.
//
// sqrt is the one library function allowed in here, because IEEE 754 requires it
// to be correctly rounded — there is exactly one right answer and every conforming
// machine returns it. That is precisely the guarantee sin, cos, atan2 and acos do
// *not* carry, which is why they are approximated here instead of called.

constexpr double kPi = 3.14159265358979323846;
constexpr double kPiOver2 = 1.57079632679489661923;
constexpr double kTwoOverPi = 0.63661977236758134308;

// π/2 in two pieces, so that x - n*(π/2) can be formed without losing the low bits
// to the subtraction. One split is plenty for the angles a football match
// produces; a third piece only starts to matter in the millions of radians.
constexpr double kPiOver2Hi = 1.57079632673412561417;
constexpr double kPiOver2Lo = 6.07710050650619224932e-11;

// Truncation toward zero, without libm. Exact for everything in range.
double truncToward(double v) {
    return static_cast<double>(static_cast<long long>(v));
}

// Taylor series on |r| <= π/4, where the first dropped term is around 1e-11 —
// two orders of magnitude below what a float can represent.
double sinPoly(double r) {
    const double r2 = r * r;
    return r + r * r2 *
                   (-1.6666666666666666e-01 +
                    r2 * (8.3333333333333332e-03 +
                          r2 * (-1.9841269841269841e-04 +
                                r2 * (2.7557319223985893e-06 - r2 * 2.5052108385441719e-08))));
}

double cosPoly(double r) {
    const double r2 = r * r;
    return 1.0 + r2 * (-0.5 + r2 * (4.1666666666666664e-02 +
                                    r2 * (-1.3888888888888889e-03 +
                                          r2 * (2.4801587301587302e-05 -
                                                r2 * 2.7557319223985893e-07))));
}

// Reduces to a quadrant and a remainder in [-π/4, π/4].
void reduceQuadrant(double x, double& r, int& quadrant) {
    const double n = truncToward(x * kTwoOverPi + (x >= 0.0 ? 0.5 : -0.5));
    r = (x - n * kPiOver2Hi) - n * kPiOver2Lo;
    quadrant = static_cast<int>(static_cast<long long>(n) & 3);
    if (quadrant < 0) quadrant += 4;
}

// Cephes' rational approximation for atan on |x| <= tan(π/8), with the two
// standard reductions above it. Accurate to double precision, which is well past
// the point where the float rounding decides the answer.
double atanCore(double x) {
    const bool negative = x < 0.0;
    if (negative) x = -x;

    double y = 0.0;
    if (x > 2.414213562373095) {          // tan(3π/8)
        y = kPiOver2;
        x = -1.0 / x;
    } else if (x > 0.4142135623730950) {  // tan(π/8)
        y = kPi / 4.0;
        x = (x - 1.0) / (x + 1.0);
    }

    const double z = x * x;
    const double p = ((((-8.750608600031904122785e-01 * z - 1.615753718733365076637e+01) * z -
                        7.500855792314704667340e+01) *
                           z -
                       1.228866684490136173410e+02) *
                          z -
                      6.485021904942025371773e+01);
    const double q = (((((z + 2.485846490142306297962e+01) * z + 1.650270098316988542046e+02) * z +
                        4.328810604912902668951e+02) *
                           z +
                       4.853903996359136964868e+02) *
                          z +
                      1.945506571482613964425e+02);
    y += x + x * z * (p / q);
    return negative ? -y : y;
}

bool isNan(float v) { return v != v; }

}  // namespace

void detSinCos(float x, float& sinOut, float& cosOut) {
    if (isNan(x)) {
        sinOut = x;
        cosOut = x;
        return;
    }

    double r = 0.0;
    int quadrant = 0;
    reduceQuadrant(static_cast<double>(x), r, quadrant);

    const double s = sinPoly(r);
    const double c = cosPoly(r);
    switch (quadrant) {
        case 0:  sinOut = static_cast<float>(s);  cosOut = static_cast<float>(c);  break;
        case 1:  sinOut = static_cast<float>(c);  cosOut = static_cast<float>(-s); break;
        case 2:  sinOut = static_cast<float>(-s); cosOut = static_cast<float>(-c); break;
        default: sinOut = static_cast<float>(-c); cosOut = static_cast<float>(s);  break;
    }
}

float detSin(float x) {
    float s = 0.0f;
    float c = 0.0f;
    detSinCos(x, s, c);
    return s;
}

float detCos(float x) {
    float s = 0.0f;
    float c = 0.0f;
    detSinCos(x, s, c);
    return c;
}

float detAtan(float x) {
    if (isNan(x)) return x;
    return static_cast<float>(atanCore(static_cast<double>(x)));
}

float detAtan2(float y, float x) {
    if (isNan(y) || isNan(x)) return y + x;

    // Same conventions as std::atan2, including the sign of zero, because the
    // simulation asks for a yaw from a velocity that is very often exactly zero.
    if (x == 0.0f) {
        if (y > 0.0f) return static_cast<float>(kPiOver2);
        if (y < 0.0f) return static_cast<float>(-kPiOver2);
        return 0.0f;
    }

    const double dy = static_cast<double>(y);
    const double dx = static_cast<double>(x);
    const double a = atanCore(dy / dx);

    if (x > 0.0f) return static_cast<float>(a);
    return static_cast<float>(y >= 0.0f ? a + kPi : a - kPi);
}

float detAsin(float x) {
    if (isNan(x)) return x;
    if (x >= 1.0f) return static_cast<float>(kPiOver2);
    if (x <= -1.0f) return static_cast<float>(-kPiOver2);

    // Through atan2 rather than a series of its own: sqrt is exact, so this is
    // exactly as reproducible and there is one approximation to be right about
    // instead of two.
    const double d = static_cast<double>(x);
    const double root = std::sqrt(1.0 - d * d);
    return static_cast<float>(atanCore(d / root));
}

float detAcos(float x) {
    if (isNan(x)) return x;
    if (x >= 1.0f) return 0.0f;
    if (x <= -1.0f) return static_cast<float>(kPi);

    const double d = static_cast<double>(x);
    const double root = std::sqrt(1.0 - d * d);
    if (d == 0.0) return static_cast<float>(kPiOver2);
    const double a = atanCore(root / d);
    return static_cast<float>(d > 0.0 ? a : a + kPi);
}

namespace {

// log2 and exp2 by hand, for pow. Both split off the exponent with bit twiddling —
// exact, and no library call — and approximate only the small remaining part.
double log2Det(double x) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));

    int exponent = static_cast<int>((bits >> 52) & 0x7FF) - 1023;
    bits = (bits & 0x800FFFFFFFFFFFFFULL) | (1023ULL << 52);   // mantissa into [1, 2)
    double m = 0.0;
    std::memcpy(&m, &bits, sizeof(m));

    // Centre the mantissa on 1 so the series below converges quickly.
    if (m > 1.4142135623730951) {
        m *= 0.5;
        ++exponent;
    }

    // ln m = 2 * atanh((m-1)/(m+1)), which on this range needs only a handful of
    // odd powers: the argument never exceeds about 0.172.
    const double t = (m - 1.0) / (m + 1.0);
    const double t2 = t * t;
    const double ln =
        2.0 * t *
        (1.0 + t2 * (1.0 / 3.0 +
                     t2 * (0.2 + t2 * (1.0 / 7.0 + t2 * (1.0 / 9.0 + t2 * (1.0 / 11.0))))));
    return static_cast<double>(exponent) + ln * 1.4426950408889634;   // 1/ln 2
}

double exp2Det(double y) {
    if (y > 1000.0) y = 1000.0;
    if (y < -1000.0) y = -1000.0;

    const double k = truncToward(y + (y >= 0.0 ? 0.5 : -0.5));
    const double f = y - k;                    // |f| <= 0.5

    // exp(f * ln2) by Taylor; the argument is at most 0.347, so ten terms are
    // several orders of magnitude past double precision.
    const double z = f * 0.6931471805599453;
    double term = 1.0;
    double sum = 1.0;
    for (int i = 1; i <= 12; ++i) {
        term *= z / static_cast<double>(i);
        sum += term;
    }

    // Scale by 2^k by building the double directly.
    const int scale = static_cast<int>(k);
    const std::uint64_t bits = static_cast<std::uint64_t>(scale + 1023) << 52;
    double power = 0.0;
    std::memcpy(&power, &bits, sizeof(power));
    return sum * power;
}

}  // namespace

float detPow(float base, float exponent) {
    if (isNan(base) || isNan(exponent)) return base + exponent;
    if (exponent == 0.0f) return 1.0f;
    if (base <= 0.0f) return 0.0f;
    if (base == 1.0f) return 1.0f;

    return static_cast<float>(exp2Det(static_cast<double>(exponent) *
                                      log2Det(static_cast<double>(base))));
}

}  // namespace fb
