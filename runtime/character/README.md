# character

Hides **what a character looks like**.

- `face`: assembles a head from FaceGen `.tri` morphs, head parts and the
  per-NPC facetint bake.
- `chargen` / `chargen_layout`: the character creator UI and the preset format
  it reads and writes.
- `fp_equipment`: the first-person weapon/torch policy, turning the player's
  inventory into a drawn viewmodel.
- `hair_sss`: what a hair colour does to light. Turns an authored swatch into
  melanin, absorption, the transmission tint and a multiple-scattering gain, and
  maps those onto the material terms the renderer reads. `RX_HAIR_SSS` picks how
  much of it the GPU evaluates, defaulting to the machine's own render tier.
