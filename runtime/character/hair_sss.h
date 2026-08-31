#ifndef RECREATION_RUNTIME_CHARACTER_HAIR_SSS_H_
#define RECREATION_RUNTIME_CHARACTER_HAIR_SSS_H_

#include "asset/material.h"
#include "core/math.h"
#include "core/types.h"

namespace rx::hair {

// Subsurface scattering for hair: what makes a strand read as a translucent
// fibre instead of a painted ribbon.
//
// A hair strand is a ~0.02-0.09 mm dielectric cylinder with a pigmented cortex.
// Light hitting it splits into the three paths Marschner named: R reflects off
// the cuticle (the white primary highlight), TT refracts in, crosses the fibre
// and leaves the far side (the bright rim you see when someone stands in front
// of a window - it carries the pigment's colour, so it is red through dark hair
// and gold through blonde), and TRT bounces off the far wall and comes back out
// (the coloured secondary highlight). On top of that, light that survives one
// strand hits the next: in a full head, multiple scattering between strands is
// what makes blonde hair glow and gives any groom its depth. Black hair barely
// does it, which is exactly why it reads flat.
//
// This module turns an authored hair colour (Skyrim's HCLF/CLFM, or a chargen
// slider) into the physical quantities those paths need - pigment
// concentrations, per-channel absorption, the transmission tint, a
// multiple-scattering gain - and maps them onto what the renderer consumes
// today: asset::Material's analytic transmit terms for hair cards, brows and
// beards, and the strand groom's tint. It has no renderer or asset dependency
// beyond asset::Material, so it is unit testable without a GPU.
//
// The model follows Chiang et al. 2016 ("A Practical and Controllable Hair and
// Fur Model for Production Path Rendering") for pigment absorption and the
// colour inversion, and Zinke et al. 2008 ("Dual Scattering Approximation for
// Fast Multiple Scattering in Hair") for the multiple-scattering term.

// How much of the scattering model the GPU is asked to evaluate. Each step adds
// a light path, and the top tier also adds strands for that light to scatter
// between, so cost climbs with the tier (see Cost).
enum class Quality : u8 {
  kOff = 0,     // reflection only: the dual-lobe Kajiya-Kay highlight, no transmit
  kLow = 1,     // + TT, light straight through the strand (the backlit rim)
  kMedium = 2,  // + TRT, the pigment-coloured secondary highlight and wrap fill
  kHigh = 3,    // + dual-scattering multiple scattering between strands
  kUltra = 4,   // + a denser groom, so there are strands to scatter between
};

// The two pigments every natural hair colour is made of. Eumelanin is the
// brown/black one and dominates dark hair; pheomelanin is the red/yellow one
// that survives in blondes and gingers. Concentrations are the model's own
// dimensionless units (roughly 0..8; ~0.3 is platinum blonde, ~8 is jet black).
struct Melanin {
  f32 eumelanin = 1.3f;
  f32 pheomelanin = 0.2f;
};

// Everything a hair shading path needs, derived once per character.
struct ScatterProfile {
  // Absorption inside the cortex, per millimetre of travel, per rgb channel.
  // Blue dies first, which is why hair transmits warm.
  Vec3 sigma_a{0.6f, 1.0f, 2.0f};
  Melanin melanin;

  // TT: the colour of light that entered one side of a single strand and left
  // the other, at the profile's own radius. A lone strand is nearly clear.
  Vec3 transmission{0, 0, 0};
  // The same through the lit edge of a lock - `rim_strands` fibres deep, paying
  // both interfaces and the cortex on every one. This is the term you actually
  // see: blue and green die crossing strand after strand and red survives, so a
  // backlit head glows red at the ear and the hair line. Blonde keeps far more
  // of it, and keeps it gold. Hair in bulk is opaque, so this is the thin edge,
  // not a path through the whole head.
  Vec3 volume_transmission{0, 0, 0};
  // R + TRT: the light that came back out the near side, tinted by the one
  // pass through the pigment that TRT makes.
  Vec3 single_scatter{0, 0, 0};
  // Dual-scattering global term: light that has bounced between neighbouring
  // strands before reaching the eye. Near zero for black hair, large for blonde.
  Vec3 multi_scatter{0, 0, 0};
  // The colour a strand should be drawn with once single and multiple
  // scattering are accounted for. Energy bounded to <= 1 per channel so a
  // bright groom cannot bloom past white.
  Vec3 strand_albedo{0, 0, 0};

  // --- Fibre geometry / roughness, in the units the shading model wants ---
  f32 strand_radius_mm = 0.04f;  // 0.04 mm = an average human hair
  // Fibres deep at the lit edge of a lock, where light gets through at all.
  // Drives volume_transmission and so the strength of the transmit terms.
  f32 rim_strands = 6.0f;
  // Fibres a ray meets forward-scattering through the bulk of the groom.
  // Drives the multiple-scattering series.
  f32 shell_strands = 24.0f;
  f32 ior = 1.55f;                    // keratin
  f32 cuticle_tilt = 0.0349f;         // alpha, radians (~2 deg): scale tilt shifts R vs TRT
  f32 longitudinal_roughness = 0.3f;  // beta_m: highlight width along the strand
  f32 azimuthal_roughness = 0.3f;     // beta_n: how smeared TT/TRT are around it

  // --- Mapped onto asset::Material by ApplyToMaterial ---
  f32 subsurface = 0;     // strength of the analytic transmit term
  f32 back_lighting = 0;  // straight-through transmit where N.L < 0
  f32 soft_lighting = 0;  // wrap: key light spilling past the terminator
  f32 rim_lighting = 0;   // backlit-edge falloff exponent (0 = off)
  f32 roughness = 0.45f;  // specular roughness for the card path
  f32 anisotropy = 0;     // stretches the highlight along the strand tangent

  Quality quality = Quality::kOff;
};

// What a tier costs and what it buys. `relative_cost` is an estimate derived
// from the work the tier actually asks for - the shading paths evaluated times
// the strand count drawn - normalised so kOff is 1.0. It is a planning number
// for the settings UI ("this option raises requirements"), not a measurement.
struct Cost {
  u32 lobes = 1;  // scattering paths evaluated per shaded strand
  bool multi_scatter = false;
  f32 guide_scale = 1.0f;     // multiplies GroomParams::guide_count
  f32 children_scale = 1.0f;  // multiplies GroomParams::children_per_guide
  f32 width_scale = 1.0f;     // multiplies GroomParams::strand_width
  f32 relative_cost = 1.0f;   // vs kOff
};

Cost CostOf(Quality q);

// The tier the runtime is currently set to. Three sources, in order: an
// explicit SetCurrentQuality (the settings UI, tests), then the `hair.sss`
// option (RX_HAIR_SSS=off|low|medium|high|ultra, or 0..4), then the machine's
// own tier. The option ships as `auto`, meaning that last one - the host
// resolves what the gpu can afford at startup and calls SetAutoQuality once,
// so a phone is not asked for a flagship's groom and a flagship is not held to
// a phone's. Naming a tier explicitly wins over the hardware, which is what
// makes RX_HAIR_SSS=off a usable A/B on any machine.
Quality CurrentQuality();
void SetAutoQuality(Quality q);     // the hardware's tier, used while `auto`
void SetCurrentQuality(Quality q);  // for the settings UI and tests

// Human-readable tier name ("off", "low", ...) and its inverse. ParseQuality
// returns false and leaves `out` alone on an unknown name.
const char* QualityName(Quality q);
bool ParseQuality(const char* text, Quality* out);

// --- The physical model, exposed piecewise so it can be tested and reused ---

// Absorption (1/mm) from pigment concentrations. Chiang et al. 2016 table 1:
// eumelanin absorbs broadly with a blue bias, pheomelanin much more selectively.
Vec3 AbsorptionFromMelanin(const Melanin& m);

// The inverse: the pigment mix whose absorption best matches `sigma_a`, solved
// as a non-negative least squares over the two coefficient vectors. Used to
// report what an authored colour "is" and to let a slider push a character
// redder or darker in pigment space rather than in rgb.
Melanin MelaninFromAbsorption(const Vec3& sigma_a);

// Absorption (1/mm) that reproduces `color` as the hair's multiple-scattering
// colour at `strand_radius_mm`, via Chiang's closed-form inversion. `color` is
// linear rgb in (0,1); azimuthal_roughness is beta_n, which widens the fibre's
// effective path and so changes how much pigment a given colour implies.
Vec3 AbsorptionFromColor(const Vec3& color, f32 strand_radius_mm, f32 azimuthal_roughness);

// Beer-Lambert through a strand: the fraction of each channel that survives
// `path_mm` of cortex. Thin strands (baby hair, the ends of a groom) transmit
// far more than coarse ones, which is why a backlit head glows at its edge.
Vec3 Transmittance(const Vec3& sigma_a, f32 path_mm);

// The chord an average refracted ray cuts through a strand of this radius: the
// mean over the fibre's width, not the diameter (rays entering near the edge
// barely clip it). pi/4 * diameter is the mean chord of a circle.
f32 MeanChordMm(f32 strand_radius_mm);

// Dual-scattering global term (Zinke et al. 2008): light forward-scatters from
// strand to strand, and only `forward_albedo^k` of it survives k of them, so
// what a shading point receives from its neighbours is the average of that
// geometric series over the shell. Bounded to [0, 1] per channel - 1 only for a
// fibre that absorbs nothing. Blonde (forward_albedo ~0.95) accumulates a large
// glow, black (~0.6) almost none, which is why one has depth and the other
// reads flat. `density` scales the shell depth: the fraction of the
// `shell_strands` neighbours a ray actually meets, 0..1.
Vec3 MultipleScattering(const Vec3& forward_albedo, f32 shell_strands, f32 density);

// Builds the whole profile from an authored hair colour (Skyrim HCLF/CLFM, or
// a chargen swatch) at a given strand radius and tier. The colour is 0..1 rgb
// in the space the engine already renders base colours in, which is where the
// CLFM bytes go today (they reach base_color_factor as value/255 with no
// transfer applied), so the model and the picture agree on what "this colour"
// means. A kOff profile still carries the physical fields - a UI can show what
// pigment a swatch implies - but zeroes every term the renderer would evaluate.
ScatterProfile BuildProfile(const Vec3& hair_color, f32 strand_radius_mm, Quality q);
inline ScatterProfile BuildProfile(const Vec3& hair_color) {
  return BuildProfile(hair_color, 0.04f, CurrentQuality());
}

// The tint a strand groom should be drawn with for this swatch, at whatever
// tier is current - BuildProfile's strand_albedo, for callers that want only
// that. The character creator needs it twice, when it rebuilds the groom and
// when it cycles the colour live, and a preview that skips the scattering shows
// the player a different head than the one they will play. (The actor path
// derives the whole profile instead, since it also sizes the groom by tier.)
Vec3 GroomTint(const Vec3& hair_color);

// Writes the profile onto a material: the hair flag, the analytic transmit
// terms (subsurface + its tint, back/soft/rim fills), the strand roughness and
// the anisotropy that stretches the highlight along the strand. Leaves
// textures, base_color_factor, alpha mode and everything else the caller
// authored alone, so it layers onto an already-built hair material.
void ApplyToMaterial(const ScatterProfile& p, asset::Material* m);

}  // namespace rx::hair

#endif  // RECREATION_RUNTIME_CHARACTER_HAIR_SSS_H_
