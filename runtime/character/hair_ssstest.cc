// hair_ssstest: deterministic checks for the hair subsurface scattering model
// (runtime/character/hair_sss.h). It pins the behaviour the shading depends on -
// transmission that is red shifted the way melanin makes it, thin fibres passing
// more light than coarse ones at the same pigment, multiple scattering that
// lifts blonde and leaves black alone, and tiers that order by cost with kOff
// changing nothing. Pure math over a hair colour, so it needs no game data and
// no GPU and runs in the ctest gate (mirrors chargen_presettest).

#include <cmath>
#include <cstdio>

#include "runtime/character/hair_sss.h"

namespace {

int g_failures = 0;

void Check(const char* what, bool ok) {
  std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what);
  if (!ok)
    ++g_failures;
}

bool Finite(const rx::Vec3& v) {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Red survives the pigment, blue does not. Every natural hair colour must come
// out of the model this way round; it is the whole reason backlit hair glows
// warm instead of grey.
bool RedShifted(const rx::Vec3& v) {
  return v.x > v.y && v.y > v.z;
}

rx::f32 Luma(const rx::Vec3& v) {
  return 0.2126f * v.x + 0.7152f * v.y + 0.0722f * v.z;
}

constexpr rx::Vec3 kBlack{0.06f, 0.05f, 0.05f};
constexpr rx::Vec3 kBrown{0.32f, 0.24f, 0.18f};
constexpr rx::Vec3 kAuburn{0.45f, 0.20f, 0.12f};
constexpr rx::Vec3 kBlonde{0.85f, 0.72f, 0.45f};

}  // namespace

int main() {
  using namespace rx;
  using rx::hair::Quality;

  std::printf("hair subsurface scattering\n");

  // Three sources feed the tier: an explicit set, the `hair.sss` option, and the
  // machine's own tier for when the option is left on auto. Nothing here calls
  // base::InitOptionsFromEnv, so the option holds its compiled-in `auto` and
  // RX_HAIR_SSS in the ambient environment cannot reach it - which is what
  // keeps this hermetic. That leaves the two ends of the chain to check, and
  // the option's own parsing is covered further down.
  hair::SetAutoQuality(Quality::kLow);
  Check("auto follows the hardware tier", hair::CurrentQuality() == Quality::kLow);
  hair::SetAutoQuality(Quality::kUltra);
  Check("a different machine gets a different tier", hair::CurrentQuality() == Quality::kUltra);
  // An explicit set wins over the rest, which is what a settings UI needs. It
  // also pins the tier for everything below.
  hair::SetCurrentQuality(Quality::kHigh);
  Check("SetCurrentQuality wins over the hardware tier", hair::CurrentQuality() == Quality::kHigh);

  // --- Pigment ---------------------------------------------------------------
  // Absorption from melanin and back again: the fit has to recover the
  // concentrations it was handed, or an authored colour would drift every time
  // it round trips through pigment space.
  {
    const hair::Melanin in{2.4f, 0.9f};
    const Vec3 sigma = hair::AbsorptionFromMelanin(in);
    const hair::Melanin out = hair::MelaninFromAbsorption(sigma);
    Check("melanin round trips through absorption",
          std::fabs(out.eumelanin - in.eumelanin) < 1e-3f &&
              std::fabs(out.pheomelanin - in.pheomelanin) < 1e-3f);
    Check("melanin absorbs blue harder than red", sigma.z > sigma.y && sigma.y > sigma.x);
  }
  // There is no anti-pigment: an absorption spectrum no melanin mix can make
  // must still fit to non-negative concentrations rather than a better-looking
  // negative one.
  {
    const hair::Melanin m = hair::MelaninFromAbsorption({4.0f, 0.5f, 0.1f});
    Check("melanin fit stays non-negative", m.eumelanin >= 0.0f && m.pheomelanin >= 0.0f);
  }
  // More pigment, less light.
  {
    const Vec3 light = hair::AbsorptionFromMelanin({0.4f, 0.2f});
    const Vec3 heavy = hair::AbsorptionFromMelanin({6.0f, 0.2f});
    Check("absorption rises with concentration", heavy.x > light.x && heavy.z > light.z);
  }

  // --- A strand's geometry ---------------------------------------------------
  // Mean chord of a circle over a uniform entry offset is pi*r/2, well short of
  // the diameter: most rays clip the fibre rather than crossing it centrally.
  {
    const f32 chord = hair::MeanChordMm(0.04f);
    Check("mean chord is pi*r/2", std::fabs(chord - 0.04f * 1.5707963f) < 1e-6f);
    Check("mean chord is under the diameter", chord < 0.08f);
    Check("a zero-radius fibre has no chord", hair::MeanChordMm(0.0f) == 0.0f);
  }
  // At the same pigment, a thinner fibre passes more light. This is the
  // physical statement behind baby hair and strand tips lighting up: the
  // absorption is a property of the cortex, the path length is not.
  {
    const Vec3 sigma = hair::AbsorptionFromMelanin({2.0f, 0.5f});
    const Vec3 fine = hair::Transmittance(sigma, hair::MeanChordMm(0.015f));
    const Vec3 coarse = hair::Transmittance(sigma, hair::MeanChordMm(0.09f));
    Check("a thin fibre transmits more than a coarse one at the same pigment",
          fine.x > coarse.x && fine.y > coarse.y && fine.z > coarse.z);
    Check("single-fibre transmission is red shifted", RedShifted(fine));
    Check("no path means no absorption", hair::Transmittance(sigma, 0.0f).x == 1.0f);
  }

  // --- Multiple scattering ---------------------------------------------------
  {
    const Vec3 blonde = hair::MultipleScattering({0.95f, 0.93f, 0.88f}, 24.0f, 1.0f);
    const Vec3 black = hair::MultipleScattering({0.60f, 0.52f, 0.40f}, 24.0f, 1.0f);
    Check("blonde scatters between strands far more than black",
          blonde.x > black.x * 2.0f && Luma(blonde) > Luma(black));
    Check("multiple scattering stays energy bounded",
          blonde.x <= 1.0f && blonde.y <= 1.0f && blonde.z <= 1.0f && black.x >= 0.0f);
    Check("multiple scattering is red shifted", RedShifted(blonde) && RedShifted(black));
    // A fibre that absorbs nothing passes everything on, however deep the shell.
    Check("a lossless fibre passes everything on",
          hair::MultipleScattering({1.0f, 1.0f, 1.0f}, 24.0f, 1.0f).x == 1.0f);
    // A fibre that absorbs everything gives its neighbours nothing.
    Check("a fully absorbing fibre gives nothing",
          hair::MultipleScattering({0.0f, 0.0f, 0.0f}, 24.0f, 1.0f).x == 0.0f);
    // A sparser groom means fewer neighbours to pick light up from, so a
    // shallower shell keeps more of it per strand crossed.
    const Vec3 sparse = hair::MultipleScattering({0.9f, 0.9f, 0.9f}, 24.0f, 0.1f);
    const Vec3 dense = hair::MultipleScattering({0.9f, 0.9f, 0.9f}, 24.0f, 1.0f);
    Check("a deeper shell averages further down the series", sparse.x > dense.x);
  }

  // --- The whole profile -----------------------------------------------------
  const hair::ScatterProfile black = hair::BuildProfile(kBlack, 0.04f, Quality::kHigh);
  const hair::ScatterProfile brown = hair::BuildProfile(kBrown, 0.04f, Quality::kHigh);
  const hair::ScatterProfile auburn = hair::BuildProfile(kAuburn, 0.04f, Quality::kHigh);
  const hair::ScatterProfile blonde = hair::BuildProfile(kBlonde, 0.04f, Quality::kHigh);

  Check("every profile is finite", Finite(black.sigma_a) && Finite(brown.volume_transmission) &&
                                       Finite(auburn.multi_scatter) &&
                                       Finite(blonde.strand_albedo));

  // The headline behaviour: light through the lit edge of a lock comes out red,
  // whatever the hair colour, because the only pigments hair has absorb blue
  // hardest. A near-neutral dark swatch has to do this too - that is what the
  // melanin snap in BuildProfile is for.
  Check("black hair transmits red", RedShifted(black.volume_transmission));
  Check("brown hair transmits red", RedShifted(brown.volume_transmission));
  Check("auburn hair transmits red", RedShifted(auburn.volume_transmission));
  Check("blonde hair transmits red", RedShifted(blonde.volume_transmission));
  // Dark hair's edge is faint but deeply saturated; blonde's is bright and
  // nearly neutral. Blue surviving relative to red is the measure of that.
  Check("darker hair transmits a more saturated red",
        black.volume_transmission.z / black.volume_transmission.x <
            blonde.volume_transmission.z / blonde.volume_transmission.x);

  // Pigment ordering: more of it, less through it, all the way down the range.
  Check("transmission orders by pigment",
        Luma(black.volume_transmission) < Luma(brown.volume_transmission) &&
            Luma(brown.volume_transmission) < Luma(blonde.volume_transmission));
  Check("a lock passes less than a single fibre",
        Luma(black.volume_transmission) < Luma(black.transmission) &&
            Luma(blonde.volume_transmission) < Luma(blonde.transmission));

  // A fibre cannot return more light than it received: the reflected paths plus
  // the transmitted one have to fit inside 1.
  {
    const Vec3 r = black.single_scatter, t = black.transmission;
    Check("the fibre's lobes conserve energy",
          r.x + t.x <= 1.0f && r.y + t.y <= 1.0f && r.z + t.z <= 1.0f);
  }

  // Multiple scattering brightens and warms, but only within the headroom the
  // swatch leaves. Black has almost none of either, which is exactly why it
  // reads flat beside blonde.
  Check("multiple scattering barely moves black hair",
        black.strand_albedo.x < kBlack.x * 1.2f && black.strand_albedo.x >= kBlack.x);
  Check("multiple scattering lifts blonde hair", blonde.strand_albedo.x > kBlonde.x * 1.05f);
  Check("the strand albedo never passes white", blonde.strand_albedo.x <= 1.0f &&
                                                    blonde.strand_albedo.y <= 1.0f &&
                                                    blonde.strand_albedo.z <= 1.0f);
  Check("the strand albedo keeps the swatch's hue",
        std::fabs(blonde.strand_albedo.y / blonde.strand_albedo.x - kBlonde.y / kBlonde.x) < 0.02f);

  // The transmit terms the renderer reads follow how much the lock passes.
  Check("the transmit terms order by pigment", black.subsurface < brown.subsurface &&
                                                   brown.subsurface < blonde.subsurface &&
                                                   black.back_lighting < blonde.back_lighting);
  Check("even black hair keeps a transmit term", black.subsurface > 0.0f);

  // Degenerate swatches: pure black and pure white are both authorable and
  // neither may divide by zero or take the log of one.
  {
    const hair::ScatterProfile ink = hair::BuildProfile({0, 0, 0}, 0.04f, Quality::kHigh);
    const hair::ScatterProfile snow = hair::BuildProfile({1, 1, 1}, 0.04f, Quality::kHigh);
    Check("a pure black swatch stays finite",
          Finite(ink.sigma_a) && Finite(ink.volume_transmission) && Finite(ink.strand_albedo));
    Check("a pure white swatch stays finite",
          Finite(snow.sigma_a) && Finite(snow.volume_transmission) && Finite(snow.strand_albedo));
    // Unpigmented hair passes far more than any coloured hair, but not
    // everything: each fibre it crosses still reflects at both of its
    // interfaces, so about half the straight-through path is gone by the sixth.
    // What is left is neutral, because there is no pigment to shift it.
    Check("white hair transmits more than the fairest pigmented hair",
          Luma(snow.volume_transmission) > Luma(blonde.volume_transmission) &&
              Luma(snow.volume_transmission) > 4.0f * Luma(black.volume_transmission));
    Check("white hair transmits neutrally",
          snow.volume_transmission.x / snow.volume_transmission.z < 1.05f);
  }

  // --- Tiers -----------------------------------------------------------------
  {
    const hair::ScatterProfile off = hair::BuildProfile(kBrown, 0.04f, Quality::kOff);
    Check("kOff evaluates no transmit path", off.subsurface == 0.0f && off.back_lighting == 0.0f &&
                                                 off.soft_lighting == 0.0f &&
                                                 off.rim_lighting == 0.0f);
    Check("kOff does no multiple scattering", off.multi_scatter.x == 0.0f &&
                                                  off.multi_scatter.y == 0.0f &&
                                                  off.multi_scatter.z == 0.0f);
    Check("kOff renders exactly the authored colour", off.strand_albedo.x == kBrown.x &&
                                                          off.strand_albedo.y == kBrown.y &&
                                                          off.strand_albedo.z == kBrown.z);
    // The physical fields survive: a settings UI can show what a swatch implies
    // without the renderer being asked to shade any of it.
    Check("kOff still derives the pigment", off.sigma_a.z > off.sigma_a.x);

    const hair::ScatterProfile low = hair::BuildProfile(kBrown, 0.04f, Quality::kLow);
    const hair::ScatterProfile medium = hair::BuildProfile(kBrown, 0.04f, Quality::kMedium);
    Check("the transmit strength climbs with the tier", low.subsurface > 0.0f &&
                                                            low.subsurface < medium.subsurface &&
                                                            medium.subsurface < brown.subsurface);
    Check("multiple scattering starts at kHigh",
          medium.multi_scatter.x == 0.0f && brown.multi_scatter.x > 0.0f);
    Check("rim lighting starts at kMedium", low.rim_lighting == 0.0f && medium.rim_lighting > 0.0f);
  }

  // Cost is the point of the tiers: each one asks the GPU for strictly more.
  {
    f32 previous = 0.0f;
    bool climbs = true;
    for (int q = 0; q <= 4; ++q) {
      const hair::Cost c = hair::CostOf(static_cast<Quality>(q));
      if (c.relative_cost <= previous)
        climbs = false;
      previous = c.relative_cost;
    }
    Check("cost climbs strictly with the tier", climbs);
    Check("kOff costs the baseline", hair::CostOf(Quality::kOff).relative_cost == 1.0f);
    const hair::Cost ultra = hair::CostOf(Quality::kUltra);
    Check("only kUltra changes the groom's strand count",
          hair::CostOf(Quality::kHigh).guide_scale == 1.0f && ultra.guide_scale > 1.0f &&
              ultra.children_scale > 1.0f);
    Check("more strands means thinner ribbons", ultra.width_scale < 1.0f);
  }

  // --- Names, and the material the renderer actually reads -------------------
  {
    bool round_trips = true;
    for (int q = 0; q <= 4; ++q) {
      Quality parsed = Quality::kOff;
      if (!hair::ParseQuality(hair::QualityName(static_cast<Quality>(q)), &parsed) ||
          parsed != static_cast<Quality>(q))
        round_trips = false;
    }
    Check("every tier name round trips", round_trips);
    Quality kept = Quality::kMedium;
    Check("an unknown tier name is rejected and changes nothing",
          !hair::ParseQuality("shiny", &kept) && kept == Quality::kMedium);
    Check("a tier number parses too", hair::ParseQuality("4", &kept) && kept == Quality::kUltra);
    // `auto` is the option's way of saying "no tier named", not a tier itself,
    // so it has to fall through to the hardware rather than parse as one.
    Check("auto is not a tier", !hair::ParseQuality("auto", &kept));
    Check("a null tier name is rejected", !hair::ParseQuality(nullptr, &kept));
  }
  {
    asset::Material m;
    hair::ApplyToMaterial(brown, &m);
    Check("the material is flagged hair", m.hair);
    Check("the material carries the transmit terms", m.subsurface == brown.subsurface &&
                                                         m.back_lighting == brown.back_lighting &&
                                                         m.soft_lighting == brown.soft_lighting);
    // subsurface_color is a hue: the shader multiplies it by `subsurface` and
    // the fill terms, which carry the magnitude. Peaking it at 1 keeps those
    // scalars meaning what they say.
    const f32 peak = m.subsurface_color[0] > m.subsurface_color[1] ? m.subsurface_color[0]
                                                                   : m.subsurface_color[1];
    Check("the transmit tint is normalised to a peak of 1", std::fabs(peak - 1.0f) < 1e-4f);
    Check("the transmit tint is the red one", m.subsurface_color[0] > m.subsurface_color[1] &&
                                                  m.subsurface_color[1] > m.subsurface_color[2]);
    Check("the material keeps the strand roughness and anisotropy",
          m.roughness_factor == brown.roughness && m.anisotropy == brown.anisotropy);

    // kOff must leave a material shading exactly as it did before the tier
    // existed: no transmit, and the default tint untouched.
    asset::Material off_mat;
    const f32 default_tint = off_mat.subsurface_color[0];
    hair::ApplyToMaterial(hair::BuildProfile(kBrown, 0.04f, Quality::kOff), &off_mat);
    Check("kOff leaves the material with no transmit",
          off_mat.subsurface == 0.0f && off_mat.subsurface_color[0] == default_tint);
    Check("kOff still marks the material as hair", off_mat.hair);

    // A null material is a caller bug, not a crash.
    hair::ApplyToMaterial(brown, nullptr);
    Check("a null material is ignored", true);
  }
  {
    // The groom tint every caller asks for is the profile's own strand albedo,
    // so a character creator's preview cannot drift from the actor it previews.
    const Vec3 tint = hair::GroomTint(kBrown);
    Check("the groom tint is the scattered albedo", tint.x == brown.strand_albedo.x &&
                                                        tint.y == brown.strand_albedo.y &&
                                                        tint.z == brown.strand_albedo.z);
    hair::SetCurrentQuality(Quality::kOff);
    const Vec3 off_tint = hair::GroomTint(kBrown);
    Check("kOff tints a groom with the authored swatch",
          off_tint.x == kBrown.x && off_tint.y == kBrown.y && off_tint.z == kBrown.z);
    hair::SetCurrentQuality(Quality::kHigh);
  }

  std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "passed", g_failures);
  return g_failures ? 1 : 0;
}
