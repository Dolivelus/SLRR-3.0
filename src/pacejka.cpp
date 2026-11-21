#include "pacejka.h"
#include <cmath>

namespace slrr {

static const float kPi = 3.14159265358979323846f;
static const float kRad2Deg = 180.0f / kPi;

static inline float sgn(float x) { return x < 0.f ? -1.f : 1.f; }

// MF5.2 clamps the curvature factor to 1. Above it the curve is no longer
// monotone in x: it folds back and can show spurious extra peaks, and the
// force is not guaranteed positive as x grows.
static inline float clampE(float E) { return E > 1.f ? 1.f : E; }

// B = BCD/(C*D) divides by the peak, and D goes to zero with load, so a wheel
// that is light or airborne divides by nearly nothing. Published practice is a
// load floor plus an epsilon on the denominator rather than a bare zero test.
static const float kFzFloorKN = 0.05f;    // 50 N
static const float kCDEps     = 1e-4f;

// The shared Magic Formula core: F = D sin(C atan(Bx - E(Bx - atan Bx))) + Sv
static inline float magic(float B, float C, float D, float E, float Sv, float x) {
    const float Bx = B * x;
    const float phi = Bx - clampE(E) * (Bx - std::atan(Bx));
    return D * std::sin(C * std::atan(phi)) + Sv;
}

// Asymptotic force as a fraction of the peak, = sin(C*pi/2). This is the single
// most useful diagnostic on a coefficient set: at C <= 1 it is 1.0 and the
// curve never falls (no breakaway at all), and above C = 2 it goes negative.
// Published practice puts it in roughly 0.75..0.90.
float tailFraction(float C) { return std::sin(C * kPi * 0.5f); }

// ---------------------------------------------------------------- '94 lateral
//
//   C   = a0
//   D   = Fz (a1 Fz + a2) (1 - a15 g^2)
//   BCD = a3 sin(2 atan(Fz / a4)) (1 - a5 |g|)
//   B   = BCD / (C D)
//   Sh  = a8 Fz + a9 + a10 g
//   Sv  = a11 Fz + a12 + (a13 Fz + a14) g Fz
//   E   = (a6 Fz + a7) (1 - (a16 g + a17) sign(alpha + Sh))
float pac94Lateral(const PacA& p, float Fz, float alpha, float gamma) {
    const float* a = p.a;
    if (Fz < kFzFloorKN) return 0.f;                 // airborne or near-airborne
    const float D = Fz * (a[1] * Fz + a[2]) * (1.f - a[15] * gamma * gamma);
    if (D <= 0.f) return 0.f;    // a negative a1 drives D negative past its range
    const float C = a[0];
    const float BCD = a[3] * std::sin(2.f * std::atan(Fz / (a[4] != 0.f ? a[4] : 1e-6f)))
                      * (1.f - a[5] * std::fabs(gamma));
    const float B = BCD / (C * D + kCDEps);
    const float Sh = a[8] * Fz + a[9] + a[10] * gamma;
    const float Sv = a[11] * Fz + a[12] + (a[13] * Fz + a[14]) * gamma * Fz;
    const float E = (a[6] * Fz + a[7])
                    * (1.f - (a[16] * gamma + a[17]) * sgn(alpha + Sh));
    return magic(B, C, D, E, Sv, alpha + Sh);
}

// ----------------------------------------------------------- '94 longitudinal
//
//   C   = b0
//   D   = Fz (b1 Fz + b2)
//   BCD = (b3 Fz^2 + b4 Fz) exp(-b5 Fz)
//   B   = BCD / (C D)
//   Sh  = b9 Fz + b10
//   Sv  = b11 Fz + b12
//   E   = (b6 Fz^2 + b7 Fz + b8) (1 - b13 sign(kappa + Sh))
float pac94Long(const PacB& p, float Fz, float kappa) {
    const float* b = p.b;
    if (Fz < kFzFloorKN) return 0.f;
    const float D = Fz * (b[1] * Fz + b[2]);
    if (D <= 0.f) return 0.f;
    const float C = b[0];
    const float BCD = (b[3] * Fz * Fz + b[4] * Fz) * std::exp(-b[5] * Fz);
    const float B = BCD / (C * D + kCDEps);
    const float Sh = b[9] * Fz + b[10];
    const float Sv = b[11] * Fz + b[12];
    const float E = (b[6] * Fz * Fz + b[7] * Fz + b[8])
                    * (1.f - b[13] * sgn(kappa + Sh));
    return magic(B, C, D, E, Sv, kappa + Sh);
}

// --------------------------------------------------------------- '94 aligning
float pac94Align(const PacC& p, float Fz, float alpha, float gamma) {
    const float* c = p.c;
    if (Fz < kFzFloorKN) return 0.f;
    const float D = c[1] * Fz * Fz + c[2] * Fz;
    if (D == 0.f) return 0.f;
    const float C = c[0];
    const float BCD = (c[3] * Fz * Fz + c[4] * Fz) * (1.f - c[6] * std::fabs(gamma))
                      * std::exp(-c[5] * Fz);
    const float B = BCD / (C * D + kCDEps);
    const float Sh = c[11] * gamma + c[12] * Fz + c[13];
    const float Sv = (c[14] * Fz * Fz + c[15] * Fz) * gamma + c[16] * Fz + c[17];
    const float E = (c[7] * Fz * Fz + c[8] * Fz + c[9]) * (1.f - c[10] * std::fabs(gamma));
    return magic(B, C, D, E, Sv, alpha + Sh);
}

// ----------------------------------------------------------- engine-unit wrappers
float pac94LateralSI(const PacA& p, float Fz_N, float alpha_rad, float gamma_rad) {
    return pac94Lateral(p, Fz_N * 0.001f, alpha_rad * kRad2Deg, gamma_rad * kRad2Deg);
}
float pac94LongSI(const PacB& p, float Fz_N, float kappa) {
    return pac94Long(p, Fz_N * 0.001f, kappa * 100.f);
}

// ------------------------------------------------------------------- legacy
float pacLegacy(const float P[17], float Fz, float slip,
                float slictionMult, float stiffnessMult) {
    const float C  = P[0] * slictionMult;
    const float D0 = P[1] * Fz + P[2];
    const float D  = C * D0;
    if (D == 0.f) return 0.f;
    const float BCD = (P[3] * Fz + P[4] * stiffnessMult) * std::exp(-P[5] * Fz);
    const float B   = BCD / D;
    const float Sh  = P[9] * Fz + P[10];
    const float E   = P[6] * Fz * Fz + P[7] * Fz + P[8];
    const float F   = magic(B, C, D0 * Fz, E, 0.f, slip + Sh);
    return F < 0.f ? 0.f : F;
}

// --------------------------------------------------- legacy -> '94 b-set
//
// Derivation. Cornering stiffness is dF/dslip at zero slip, which for the
// Magic Formula is B*C*D.
//
//   legacy:  B = BCD_leg/(C*D0),  peak D = D0*Fz
//            B*C*D = [BCD_leg/(C*D0)] * C * D0*Fz = Fz * BCD_leg
//                  = Fz * (P3*Fz + P4*stiffMult) * exp(-P5*Fz)
//                  = (P3*Fz^2 + P4*stiffMult*Fz) * exp(-P5*Fz)
//
//   '94:     B*C*D = BCD_94 = (b3*Fz^2 + b4*Fz) * exp(-b5*Fz)
//
// Those are the same expression, so b3 = P3, b4 = P4*stiffMult, b5 = P5, and
// the peak matches with b1 = P1, b2 = P2. The legacy form is therefore not a
// cut-down '94 at all: it is '94 with b11 = b12 = b13 = 0, written with Fz
// factored out of BCD and into B's denominator.
PacB legacyToB(const float P[17], float slictionMult, float stiffnessMult) {
    PacB r;
    r.b[0]  = P[0] * slictionMult;      // C
    r.b[1]  = P[1];                     // peak, load slope
    r.b[2]  = P[2];                     // peak, offset
    r.b[3]  = P[3];                     // BCD, Fz^2 term
    r.b[4]  = P[4] * stiffnessMult;     // BCD, Fz term
    r.b[5]  = P[5];                     // BCD, exponential decay
    r.b[6]  = P[6];                     // E, Fz^2
    r.b[7]  = P[7];                     // E, Fz
    r.b[8]  = P[8];                     // E, offset
    r.b[9]  = P[9];                     // Sh, load slope
    r.b[10] = P[10];                    // Sh, offset
    r.b[11] = 0.f;                      // Sv: legacy has none
    r.b[12] = 0.f;
    r.b[13] = 0.f;                      // E asymmetry: legacy has none
    return r;
}

// ------------------------------------------------- legacy migration recipe
//
// A legacy tyre has b3 = b5 = 0, so its cornering stiffness is exactly linear
// in load and it has no load sensitivity. To give it real load sensitivity
// without changing how it feels at a chosen reference load:
//
//   pick b5 for the falloff rate, then scale b4 so that
//       b4' * exp(-b5 * FzRef) == b4
//   i.e. b4' = b4 * exp(b5 * FzRef)
//
// At FzRef the tyre is unchanged; above it, grip per newton falls; below it,
// it rises. That is the behaviour P15/P16 was bolted on to fake.
void migrateB94LoadSensitivity(PacB& b, float FzRef, float b5) {
    if (FzRef <= 0.f) return;
    b.b[4] = b.b[4] * std::exp(b5 * FzRef);
    b.b[5] = b5;
}

// -------------------------------------------------------------- combined slip
//
// Pacejka '94 has no combined-slip formulation of its own; ADAMS's is an MSC
// in-house addition. Two methods are provided.
//
// The ellipse is kept because it is cheap and sometimes wanted, but it has two
// known failure modes: it favours Fx over Fy rather than treating them
// symmetrically, and it takes no account of slip ratio reshaping the lateral
// curve, which shows up as abrupt snap-oversteer on corner exit.
void combinedSlipEllipse(float& Fx, float& Fy, float FxMax, float FyMax) {
    if (FxMax <= 0.f || FyMax <= 0.f) return;
    const float nx = Fx / FxMax, ny = Fy / FyMax;
    const float r = std::sqrt(nx * nx + ny * ny);
    if (r > 1.f) { Fx /= r; Fy /= r; }
}

// Pacejka's similarity method, which is the recommended approach for a '94
// coefficient set. Slip is normalised by each axis's own peak-slip value, the
// combined slip length drives a single pure-slip evaluation on each axis, and
// the result is projected back along the slip direction. The (1 + kappa)
// division some variants use is deliberately omitted: it blows up as kappa
// approaches -1, i.e. at a locked wheel.
void combinedSlipSimilarity(const PacA& a, const PacB& b,
                            float Fz_kN, float alpha_deg, float kappa_pct,
                            float gamma_deg,
                            float alphaPeak_deg, float kappaPeak_pct,
                            float& Fx, float& Fy) {
    Fx = Fy = 0.f;
    if (Fz_kN < kFzFloorKN) return;
    if (alphaPeak_deg <= 0.f) alphaPeak_deg = 8.f;
    if (kappaPeak_pct <= 0.f) kappaPeak_pct = 10.f;

    // normalised slip on each axis, then the combined slip length
    const float na = alpha_deg / alphaPeak_deg;
    const float nk = kappa_pct / kappaPeak_pct;
    const float sigma = std::sqrt(na * na + nk * nk);
    if (sigma < 1e-6f) return;

    // evaluate each axis at the equivalent pure slip of that length, so a tyre
    // asked for grip in both directions saturates once, not twice
    const float Fx0 = pac94Long   (b, Fz_kN, sigma * kappaPeak_pct);
    const float Fy0 = pac94Lateral(a, Fz_kN, sigma * alphaPeak_deg, gamma_deg);

    // project back along the slip direction
    Fx = Fx0 * (nk / sigma);
    Fy = Fy0 * (na / sigma);
}

} // namespace slrr
