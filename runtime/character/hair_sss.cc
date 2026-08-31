#include "runtime/character/hair_sss.h"

#include <base/algorithm.h>
#include <base/option.h>

#include <cmath>
#include <cstring>

namespace rx::hair {
namespace {

// RX_HAIR_SSS=off|low|medium|high|ultra (or 0..4), or `auto` to follow whatever
// tier the host resolved for this machine. Auto is the default: the transmit
// terms are a handful of extra instructions and worth having on anything with a
// discrete gpu, but kUltra multiplies the strand count, which is where the real
// cost lives, so only a machine that has asked for everything should get it.
static base::Option<const char*> HairSss{"hair.sss", "auto", "RX_HAIR_SSS",
                                         "hair subsurface scattering tier"};

// The hardware's tier, from SetAutoQuality. kHigh until the host says
// otherwise, so a headless run or a test sees the full analytic model.
Quality g_auto = Quality::kHigh;
Quality g_override = Quality::kHigh;
bool g_has_override = false;

inline f32 Sqr(f32 x) {
  return x * x;
}

inline Vec3 Mul(const Vec3& a, const Vec3& b) {
  return {a.x * b.x, a.y * b.y, a.z * b.z};
}

inline Vec3 Splat(f32 v) {
  return {v, v, v};
}

// Rec. 709 luminance; the scattering terms are linear rgb.
inline f32 Luma(const Vec3& c) {
  return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
}

inline f32 MaxComponent(const Vec3& c) {
  return base::Max(c.x, base::Max(c.y, c.z));
}

inline Vec3 Saturate(const Vec3& c) {
  return {base::Clamp(c.x, 0.0f, 1.0f), base::Clamp(c.y, 0.0f, 1.0f), base::Clamp(c.z, 0.0f, 1.0f)};
}

// Chiang et al. 2016, table 1: absorption per millimetre per unit pigment
// concentration. Both rise toward blue, eumelanin far more evenly - which is
// why heavily pigmented hair goes neutral-dark while lightly pigmented hair
// keeps a warm cast.
constexpr f32 kEumelanin[3] = {0.419f, 0.697f, 1.37f};
constexpr f32 kPheomelanin[3] = {0.187f, 0.4f, 1.05f};

// Dielectric reflectance at normal incidence, the strength of the R lobe (the
// white primary highlight bouncing straight off the cuticle).
inline f32 SchlickF0(f32 ior) {
  return Sqr((ior - 1.0f) / (ior + 1.0f));
}

// Per-tier weight on the analytic transmit terms. kLow shows the straight
// through path only, so it is dimmer by construction; kHigh and kUltra run the
// model as derived.
f32 TransmitWeight(Quality q) {
  switch (q) {
    case Quality::kOff:
      return 0.0f;
    case Quality::kLow:
      return 0.6f;
    case Quality::kMedium:
      return 0.85f;
    case Quality::kHigh:
    case Quality::kUltra:
      return 1.0f;
  }
  return 0.0f;
}

}  // namespace

Cost CostOf(Quality q) {
  Cost c;
  switch (q) {
    case Quality::kOff:
      c.lobes = 1;  // R only
      break;
    case Quality::kLow:
      c.lobes = 2;  // R + TT
      break;
    case Quality::kMedium:
      c.lobes = 3;  // R + TT + TRT
      break;
    case Quality::kHigh:
      c.lobes = 3;
      c.multi_scatter = true;
      break;
    case Quality::kUltra:
      c.lobes = 3;
      c.multi_scatter = true;
      // Multiple scattering needs strands to scatter between: at stock density
      // the guides are far enough apart that the term is doing more work than
      // the geometry supports. Twice the guides, half again the children, and
      // thinner ribbons so the extra strands read as hair rather than as a
      // thicker helmet.
      c.guide_scale = 2.0f;
      c.children_scale = 1.5f;
      c.width_scale = 0.75f;
      break;
  }
  // An estimate, not a measurement: the strands drawn times the paths shaded
  // per strand. Multiple scattering is charged one more path's worth of work,
  // which is roughly what the dual-scattering global term costs beside the
  // local lobes. kOff is one strand's worth of one lobe, so this already reads
  // as a multiple of it.
  const f32 strands = c.guide_scale * c.children_scale;
  const f32 shading = static_cast<f32>(c.lobes) + (c.multi_scatter ? 1.0f : 0.0f);
  c.relative_cost = strands * shading;
  return c;
}

const char* QualityName(Quality q) {
  switch (q) {
    case Quality::kOff:
      return "off";
    case Quality::kLow:
      return "low";
    case Quality::kMedium:
      return "medium";
    case Quality::kHigh:
      return "high";
    case Quality::kUltra:
      return "ultra";
  }
  return "off";
}

bool ParseQuality(const char* text, Quality* out) {
  if (!text || !*text || !out)
    return false;
  struct Named {
    const char* name;
    Quality q;
  };
  static constexpr Named kNames[] = {
      {"off", Quality::kOff},   {"low", Quality::kLow},     {"medium", Quality::kMedium},
      {"high", Quality::kHigh}, {"ultra", Quality::kUltra}, {"0", Quality::kOff},
      {"1", Quality::kLow},     {"2", Quality::kMedium},    {"3", Quality::kHigh},
      {"4", Quality::kUltra},
  };
  for (const Named& n : kNames) {
    if (!std::strcmp(text, n.name)) {
      *out = n.q;
      return true;
    }
  }
  return false;
}

Quality CurrentQuality() {
  if (g_has_override)
    return g_override;
  Quality q = g_auto;
  ParseQuality(HairSss.get(), &q);  // `auto` and anything unparsable fall through
  return q;
}

void SetAutoQuality(Quality q) {
  g_auto = q;
}

void SetCurrentQuality(Quality q) {
  g_override = q;
  g_has_override = true;
}

Vec3 AbsorptionFromMelanin(const Melanin& m) {
  const f32 e = base::Max(m.eumelanin, 0.0f);
  const f32 p = base::Max(m.pheomelanin, 0.0f);
  return {e * kEumelanin[0] + p * kPheomelanin[0], e * kEumelanin[1] + p * kPheomelanin[1],
          e * kEumelanin[2] + p * kPheomelanin[2]};
}

Melanin MelaninFromAbsorption(const Vec3& sigma_a) {
  // Two pigment vectors, three channels: the best fit is the least-squares
  // solution of the 2x2 normal equations. Concentrations cannot go negative
  // (there is no anti-pigment), so a negative solution is re-solved with that
  // pigment held at zero - a two-variable non-negative least squares, which is
  // small enough to write out.
  const Vec3 e{kEumelanin[0], kEumelanin[1], kEumelanin[2]};
  const Vec3 p{kPheomelanin[0], kPheomelanin[1], kPheomelanin[2]};
  const f32 ee = Dot(e, e), ep = Dot(e, p), pp = Dot(p, p);
  const f32 es = Dot(e, sigma_a), ps = Dot(p, sigma_a);
  const f32 det = ee * pp - ep * ep;

  Melanin out;
  if (std::fabs(det) > 1e-9f) {
    out.eumelanin = (es * pp - ps * ep) / det;
    out.pheomelanin = (ee * ps - ep * es) / det;
  } else {
    out.eumelanin = ee > 0 ? es / ee : 0.0f;
    out.pheomelanin = 0.0f;
  }
  if (out.eumelanin < 0.0f) {
    out.eumelanin = 0.0f;
    out.pheomelanin = pp > 0 ? base::Max(ps / pp, 0.0f) : 0.0f;
  } else if (out.pheomelanin < 0.0f) {
    out.pheomelanin = 0.0f;
    out.eumelanin = ee > 0 ? base::Max(es / ee, 0.0f) : 0.0f;
  }
  return out;
}

Vec3 AbsorptionFromColor(const Vec3& color, f32 strand_radius_mm, f32 azimuthal_roughness) {
  // Chiang et al. 2016 section 4.2: a polynomial fit that inverts "what
  // absorption makes a fibre of this roughness look like this colour once
  // multiple scattering has run its course". Solving it the honest way means
  // path tracing a groom per swatch; the fit is why an artist can pick a colour
  // and get pigment out of it at load time.
  const f32 b = base::Clamp(azimuthal_roughness, 0.05f, 1.0f);
  const f32 denom = 5.969f - 0.215f * b + 2.532f * Sqr(b) - 10.73f * b * Sqr(b) +
                    5.574f * Sqr(Sqr(b)) + 0.245f * Sqr(Sqr(b)) * b;
  const f32 radius = base::Max(strand_radius_mm, 1e-4f);
  Vec3 out;
  f32* dst = &out.x;
  const f32* src = &color.x;
  for (int k = 0; k < 3; ++k) {
    // Clamped away from both ends: a channel at 1 absorbs nothing (log 0) and a
    // channel at 0 absorbs infinitely, and neither survives being divided by.
    const f32 c = base::Clamp(src[k], 1e-3f, 0.999f);
    // The fit is stated for a fibre of unit radius, where a path length is
    // measured in radii. Dividing by the real radius puts it in 1/mm, so a
    // thinner strand of the same pigment transmits more - the physical
    // behaviour, and the reason baby hair and strand tips glow.
    dst[k] = Sqr(std::log(c) / denom) / radius;
  }
  return out;
}

Vec3 Transmittance(const Vec3& sigma_a, f32 path_mm) {
  const f32 t = base::Max(path_mm, 0.0f);
  return {std::exp(-base::Max(sigma_a.x, 0.0f) * t), std::exp(-base::Max(sigma_a.y, 0.0f) * t),
          std::exp(-base::Max(sigma_a.z, 0.0f) * t)};
}

f32 MeanChordMm(f32 strand_radius_mm) {
  // Mean chord of a circle over a uniformly distributed entry offset:
  // (1/2r) * integral of 2*sqrt(r^2 - h^2) dh = pi*r/2. Rays entering near the
  // edge barely clip the fibre, so the average is well short of the diameter.
  constexpr f32 kHalfPi = 1.57079633f;
  return base::Max(strand_radius_mm, 0.0f) * kHalfPi;
}

Vec3 MultipleScattering(const Vec3& forward_albedo, f32 shell_strands, f32 density) {
  const f32 n = base::Max(shell_strands * base::Clamp(density, 0.0f, 1.0f), 1.0f);
  Vec3 out;
  f32* dst = &out.x;
  const f32* src = &forward_albedo.x;
  for (int k = 0; k < 3; ++k) {
    const f32 a = base::Clamp(src[k], 0.0f, 1.0f);
    if (a >= 0.9999f) {
      dst[k] = 1.0f;  // a fibre that absorbs nothing: every neighbour passes it on
      continue;
    }
    // mean over k = 1..n of a^k, the average survival across the shell.
    dst[k] = a * (1.0f - std::pow(a, n)) / (n * (1.0f - a));
  }
  return Saturate(out);
}

ScatterProfile BuildProfile(const Vec3& hair_color, f32 strand_radius_mm, Quality q) {
  ScatterProfile p;
  p.quality = q;
  p.strand_radius_mm = base::Clamp(strand_radius_mm, 0.005f, 0.5f);

  const Vec3 color = Saturate(hair_color);
  // Two readings of the swatch. The direct inversion reproduces exactly the
  // colour the artist picked, but a swatch is a guess at hair, not a spectrum:
  // a near-neutral dark brown inverts to near-neutral absorption, which would
  // transmit grey. Real hair cannot: its only pigments are the two melanins,
  // and both absorb blue far harder than red, so every natural colour transmits
  // warm. Snapping the absorption onto the melanin pair restores that, and
  // blending back toward the direct fit keeps a deliberately unnatural colour
  // (a dyed or fantasy swatch) mostly itself.
  const Vec3 matched = AbsorptionFromColor(color, p.strand_radius_mm, p.azimuthal_roughness);
  p.melanin = MelaninFromAbsorption(matched);
  const Vec3 pigment = AbsorptionFromMelanin(p.melanin);
  constexpr f32 kPigmentFit = 0.8f;
  p.sigma_a = pigment * kPigmentFit + matched * (1.0f - kPigmentFit);

  // --- Single fibre: split the incident light along Marschner's three paths ---
  const f32 f0 = SchlickF0(p.ior);
  const f32 chord = MeanChordMm(p.strand_radius_mm);
  const Vec3 t1 = Transmittance(p.sigma_a, chord);         // one crossing
  const Vec3 t2 = Transmittance(p.sigma_a, 2.0f * chord);  // in, off the far wall, out
  const f32 refracted = Sqr(1.0f - f0);                    // survives both interfaces

  const Vec3 a_r = Splat(f0);                // R: off the cuticle, uncoloured
  const Vec3 a_tt = t1 * refracted;          // TT: straight through
  const Vec3 a_trt = t2 * (refracted * f0);  // TRT: one internal bounce back

  p.transmission = a_tt;
  p.single_scatter = a_r + a_trt;

  // --- The lock: hair in bulk is opaque, so what reads as translucency is the
  // thin lit edge. Crossing rim_strands fibres costs the same two interfaces
  // and one cortex every time, so the forward path is a_tt to that power: the
  // short wavelengths are gone by the far side and the red is not.
  p.volume_transmission =
      Transmittance(p.sigma_a, chord * p.rim_strands) * std::pow(refracted, p.rim_strands);

  p.roughness = 0.30f + 0.5f * p.longitudinal_roughness;
  p.strand_albedo = color;

  // Multiple scattering is the kHigh step: below it the groom renders the
  // authored colour and nothing else.
  if (q >= Quality::kHigh) {
    p.multi_scatter = MultipleScattering(a_tt, p.shell_strands, 1.0f);
    // Light that came back after bouncing between strands has been filtered by
    // the pigment on every crossing, so it arrives as more of the hair's own
    // colour - a gain on the strand, not a wash toward white. Blonde picks up a
    // large warm one and black almost none, which is the whole reason one has
    // depth and the other reads flat. If the gain pushes a channel past 1 the
    // whole colour is scaled down to fit rather than clipped, so a bright groom
    // keeps its hue instead of going pink at the top end.
    Vec3 lifted = color + Mul(color, p.multi_scatter);
    const f32 peak = MaxComponent(lifted);
    if (peak > 1.0f)
      lifted = lifted * (1.0f / peak);
    p.strand_albedo = Saturate(lifted);
  }

  // --- What the renderer consumes ---
  const f32 w = TransmitWeight(q);
  if (w <= 0.0f)
    return p;  // kOff: the authored colour, the reflection lobe, nothing else

  // The transmit terms scale with how much light the lit edge actually passes,
  // so they order themselves: black hair gets a faint deep-red edge, blonde a
  // broad gold one. The ceilings keep this a fill on top of the strand
  // response rather than a replacement for it - the lock never passes much more
  // than half of what hits it, so the headline term lands near 0.1 for black
  // and 0.45 for blonde.
  const f32 through = base::Clamp(Luma(p.volume_transmission), 0.0f, 1.0f);
  p.subsurface = w * 0.85f * through;
  p.back_lighting = w * (0.10f + 0.45f * through);
  p.soft_lighting = w * (0.15f + 0.3f * through);
  // Rim lighting is the backlit edge; a low exponent is a wide halo. Only from
  // kMedium, where TRT joins and the edge has a coloured lobe to ride on.
  p.rim_lighting = q >= Quality::kMedium ? 2.0f : 0.0f;
  // Hair is the anisotropic case: the highlight stretches along the strand.
  // The card path's Kajiya-Kay response already assumes this; the value is here
  // for the paths that read the material's own anisotropy.
  p.anisotropy = 0.6f;
  return p;
}

Vec3 GroomTint(const Vec3& hair_color) {
  return BuildProfile(hair_color).strand_albedo;
}

void ApplyToMaterial(const ScatterProfile& p, asset::Material* m) {
  if (!m)
    return;
  m->hair = true;
  m->roughness_factor = p.roughness;
  m->anisotropy = p.anisotropy;
  m->ior = p.ior;
  m->subsurface = p.subsurface;
  m->soft_lighting = p.soft_lighting;
  m->back_lighting = p.back_lighting;
  m->rim_lighting = p.rim_lighting;
  // subsurface_color is a hue: the shader multiplies it by `subsurface` and by
  // the fill terms, which already carry the magnitude. Normalising to a peak of
  // 1 keeps those scalars meaning what they say, and keeps dark hair's rim a
  // saturated red instead of a near-black smear.
  const f32 peak = MaxComponent(p.volume_transmission);
  if (p.subsurface > 0.0f && peak > 1e-4f) {
    m->subsurface_color[0] = base::Clamp(p.volume_transmission.x / peak, 0.0f, 1.0f);
    m->subsurface_color[1] = base::Clamp(p.volume_transmission.y / peak, 0.0f, 1.0f);
    m->subsurface_color[2] = base::Clamp(p.volume_transmission.z / peak, 0.0f, 1.0f);
  }
}

}  // namespace rx::hair
