// Pacejka tyre models: the legacy SLRR form, and Pacejka '94 proper.
//
// UNITS. This is the classic source of error, so it is explicit here.
//   * Published a/b/c coefficient tables use Fz in kN, slip angle in DEGREES,
//     slip ratio in PERCENT and camber in DEGREES.
//   * SLRR's own 17-slot block is in engine units: Fz in N, slip in radians.
// Each entry point states which convention it expects. Nothing converts
// silently.
#pragma once
#include <cstdint>

namespace slrr {

struct PacA { float a[18] = {0}; };   // lateral      a0..a17
struct PacB { float b[14] = {0}; };   // longitudinal b0..b13
struct PacC { float c[21] = {0}; };   // aligning     c0..c20

// ---- Pacejka '94, published-table units ------------------------------------
// Fz_kN in kN, alpha_deg in degrees, gamma_deg in degrees, kappa_pct in
// percent. Returns force in N / moment in Nm.
float pac94Lateral(const PacA& p, float Fz_kN, float alpha_deg, float gamma_deg);
float pac94Long   (const PacB& p, float Fz_kN, float kappa_pct);
float pac94Align  (const PacC& p, float Fz_kN, float alpha_deg, float gamma_deg);

// ---- Pacejka '94, engine units --------------------------------------------
// Fz in N, alpha/gamma in radians, kappa as a ratio. Converts at the boundary.
float pac94LateralSI(const PacA& p, float Fz_N, float alpha_rad, float gamma_rad);
float pac94LongSI   (const PacB& p, float Fz_N, float kappa);

// ---- The legacy SLRR form -------------------------------------------------
// Exactly as Slrr_GI.exe evaluates it, including MethanolFuel's patches.
// P is the 17-slot block; Fz in N, slip in engine units.
float pacLegacy(const float P[17], float Fz, float slip,
                float slictionMult, float stiffnessMult);

// Lossless conversion of the legacy block to a Pacejka '94 b-set, in the same
// engine units. The two forms are algebraically identical, so this is exact,
// not a fit: see pacejka.cpp for the derivation.
PacB legacyToB(const float P[17], float slictionMult, float stiffnessMult);

// Give a migrated legacy b-set real load sensitivity while preserving its
// behaviour at FzRef. See pacejka.cpp for the derivation.
void migrateB94LoadSensitivity(PacB& b, float FzRef, float b5);

// ---- Combined slip --------------------------------------------------------
// '94 defines none of its own. The ellipse is cheap but asymmetric and prone
// to snap oversteer; the similarity method is the recommended approach.
void combinedSlipEllipse(float& Fx, float& Fy, float FxMax, float FyMax);
void combinedSlipSimilarity(const PacA& a, const PacB& b,
                            float Fz_kN, float alpha_deg, float kappa_pct,
                            float gamma_deg,
                            float alphaPeak_deg, float kappaPeak_pct,
                            float& Fx, float& Fy);

// Asymptotic force as a fraction of the peak, sin(C*pi/2): 1.0 at C <= 1
// (no breakaway), negative above C = 2. Healthy sets sit near 0.75..0.90.
float tailFraction(float C);

} // namespace slrr
