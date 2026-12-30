# Final material/effect disposition — Minecraft 26.3

This is an offline, source-backed audit, not a runtime or rendered-pixel test. Registry presence alone does not establish that an atlas sprite is used as a material. No albedo, live emission, animation or gameplay logic is modified.

| Resource | Disposition | Evidence |
|---|---|---|
| `block/potent_sulfur` | Offline static mineral candidate | Original PNG is opaque 16×16 RGBA, no animation metadata. `blockstates/potent_sulfur.json` uses a single wildcard variant and `models/block/potent_sulfur.json` uses `cube_all` with the same texture on every face. Actual `PotentSulfurBlock` and `PotentSulfurBlockEntity` class constants distinguish state and particle behavior, not an alternate texture. The candidate is shallow dielectric mineral grain, not a light source, effect or POM; runtime state effects are untouched. |
| `block/bell_side`, `block/bell_top` | Unreferenced in audited vanilla source | Both PNGs exist (16×16, alpha 0–255), but no references to either name occur in any `assets/minecraft/*.json` recursively or class constant byte search across Minecraft 26.3 client. No explicit name reference in the available Fabric bridge and UE renderer source. Actual `BellRenderer` and `BellModel` reference `bell/bell_body`, which already has a separate native candidate. No claim about resource packs or future versions. |
| `block/bell_bottom` | Particle-only | Vanilla model `bell` resolves this as a particle texture, not a bell face. Keep the particle art; do not invent a terrain normal map. |
| `entity/conduit/wind`, `entity/conduit/wind_vertical` | Animated renderer effect; no intrinsic PBR candidate | Both 64×704 RGBA with transparent texels and animation metadata. `ConduitRenderer.class` contains `entity/conduit`, `wind`, `wind_vertical`, `windSprite`, and `windRenderType`. The separate renderer assembles the path; these are not a static cage/base surface. |
| `block/fire_0`, `block/fire_1`, `block/soul_fire_0`, `block/soul_fire_1` | Animated flame effect; no intrinsic PBR candidate | All 16×512 RGBA with transparent texels, animation metadata and flame floor/side/up model usage. Flame sprites are emission/opacity effects, not opaque surface microgeometry. |
| `block/nether_portal` | Animated translucent portal effect; no intrinsic PBR candidate | 16×512 RGBA (alpha 155–232), animation metadata, axis-based portal models. Treat as an optical effect path, not a solid mineral or metal. |

The potent-sulfur canonical decoded RGBA8 SHA-256 is `e626abe862c4aa27cb706484cbf25edb5776460e60e00791d515b93856e4772e` for all three audited clients: 26.2, 26.3 and 26.4.1. Its state/model contract and material response are checked by `tools/test_pbr_potent_sulfur.py`.

Classification of an existing animation/particle path is not a new implementation of that path or evidence of equivalent rendering under VoxGlint. Retaining an authored effect's existing semantics is more accurate than filling the atlas with neutral or speculative PBR placeholders.
