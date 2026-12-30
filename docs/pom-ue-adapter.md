# UE POM adapter design history

> Historical design notes before implementation. See [current runtime integration](pbr-runtime.md) for the live path.

Source inspected at `1afd37c6dc6553f6e651019ae6efd4c052dccb35`.

- `PomHeightReceiver` is the existing independent validated staged plane receiver.
- `PomHeightTexture` builds an independent R8 (`PF_G8`) full mip depth resource and RGBA16 point eligibility map from a ready plane, never touching the three existing base textures. `PomHeightLookup` omits cells crossing the unpadded content boundary and caps lookup dimensions at 2048. The lookup encodes exact content edges; zero is ineligible. `McPomContentRect` loads that map unfiltered, validates bounds again in shader, and returns zero for an invalid cell.
- `PomHeightBaseKey` strictly decodes the 104 hex characters used by existing `AtlasOfferIdentity` (`key32 + checksum20`), returning only the authoritative key. Identity parsing alone is NOT verification.

## Exact live integration contract

`BridgeAtlasCache.cpp::ApplyAtlasUse` first validates the Ready reply and current scene, then builds materials from the verified prepared disk atlas or exact reusable identity. Only after this function has succeeded may a current base expectation be established: scene=`SceneSerial`, generation=1 (one attempt per scene), dimensions and mips from the actual base albedo texture, key parsed from current `AtlasOfferIdentity`. Require `bAtlasUseDisk` and current ready reply; no expectation is established on legacy TCP row fallback, on merely receiving `ATLAS_REFERENCE`, or if material creation failed. Cap optional depth bytes at 32 MiB. Use a SHA-256 provider hashing the exact two segments. Invalidate receiver/resources on world reset, atlas offer reset, reconnect, row fallback, or any replacement of verified base texture identity. Optional malformed packets disable POM for the generation but should not disconnect or mutate the legacy atlas. Dynamic noneligible sprite patches remain unaffected; verify patch intersection with eligible rects or invalidate if uncertain.

`BridgeViewer.cpp::ApplyFrame` handles type before advancing the reader; registered optional messages must dispatch raw payload `Data + 1`, `Size` *after* stripping type. Do not advertise capability until this path, sender and material resources all pass acceptance.

`create_mc_materials.py::build_terrain` uses a shared `sample` helper and `M_McSolid` is clear-coat, not a simple opaque DefaultLit graph. In its existing `build_wet_coat`, normal/PBR inputs feed wet-state and refraction, and `bed_uv` is wired back to albedo/PBR. Replacing all of these with an after-refraction POM UV can create circular graph dependencies; replacing only color causes shading mismatch. A safe next graph step is a dry-only POM branch using original UV/derivatives, explicitly gated before depth sampling, with synchronized albedo/normal/PBR lookup in that branch. Preserve exact legacy sampling for wet/snow, ray-hit, masked/emissive, foliage and translucent paths, and compare feature-off output to baseline. The source’s existing `SAMPLE` has an explicit `#if RAYHITGROUPSHADER` split, and the raster branch must preserve original derivatives rather than taking `ddx` of displaced UV.

Neither engine compile nor runtime shader graph acceptance was possible in this environment. The adapter is deliberately not registered into capability/dispatch or graph generation pending those gates; no claim that POM is live.

Native tests: `g++ -std=c++17 -Wall -Wextra -Werror -pedantic ue-renderer/Tests/test_pom_height_lookup.cpp -o /tmp/test-pom-lookup && /tmp/test-pom-lookup` covers exact lookup, mixed-cell omission at 16K, invalid geometry, and key decoding. Adapter itself requires UE headers/build.
