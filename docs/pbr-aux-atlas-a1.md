# A1 independent auxiliary atlas, offline reference

No production path, capability bit, packet changes, or UE shader binding enabled.

## Implemented

- `AuxAtlasLayout.java`: immutable original source dimensions/rect, separate exact deterministic auxiliary layout; 16 and 64 square tiles; sorted IDs, exact pair-of-RGBA8 constant deduplication; no unknown material may be inferred to be constant. Input without explicit classification is rejected upstream. Non-16/64 pack sidecars require an explicit future variable-size extension or whole-layout fallback to current A0. Source bounds/duplicate/overlap, edge, mip count and sprite count validated.
- `AuxAtlasMipRows.java`: assembles one RGBA row from individually generated tile mip rows, not whole-atlas filtering, preserving authored bytes; constants generated per plane and no duplicate write. The caller must provide existing material-aware mip generation and validated fingerprint/semantic classification. This reference scans sprite mappings per row and isn't production-throughput qualified.
- Convert source normalized UV to local coordinates then independent aux UV. Derivative transformation is diagonal sourceDimension×auxRectExtent/(sourceRectExtent×auxDimension); LOD based on aux pixel footprint, original gradients before POM. Clamp each sampled integer level to half texel within that rect. At mip4 a 16px tile is exactly one texel. No global atlas mip filtering, implicit hardware AF, or unconstrained trilinear permitted without proving fence correctness; manual taps at the two explicit mip levels can interpolate their independently clamped results.
- `AuxAtlasLayoutContract.java` checks stable order, non-overlap/share, rect preservation, signed derivatives, scalar LOD, bounds including coarsest mip, malformed inputs, exact tile mip row copies. Actual 26.3 inventory regression uses `tools/prepare_aux_atlas_inventory.py` to verify canonical transparent-pixel fingerprints; source positions synthetic.

## Inventory estimates (not GL/UE allocation)

Official 26.3 client inventory 1309 declared texture paths. PBR505: 504 static matches, magma excluded (animated). With 521 static special candidates: 1025 static matches. Under one hypothetical exact fallback constant for *all* unrepresented sprites, 5 mip levels:

| scenario | aux dimensions | 2 RGBA8 aux planes |
|---|---:|---:|
| 504 authored + 1 fallback | 1024×2048 | 21.313 MiB |
| 1025 authored + 1 fallback | 2048×4096 | 85.250 MiB |

The 1025th 64 tile crosses the 1024-tile envelope, before fallback. One must not ship the synthetic layout or assume all fallback textures have the same physical semantics. A deliberate per-material 16px decision can avoid crossing the boundary, but must be quality-tested/explicit. Source albedo bytes separate: source area estimate 512×1024 minimum ≈2.66 MiB five RGBA8 mips, actual native stitch unknown. Lookup, CPU copies, dynamic emission and GPU allocation overhead excluded; do not report these sums as live VRAM savings.

## Future native schema and POM boundary

Use one atomic layout generation with exact source key, separate source and auxiliary width/height/mips, count, and stable original rect → aux rect mapping. Source rect is original atlas half-open integer coordinates; auxiliary rect likewise. Both max 16384, 16-bit unsigned coordinates and extents sufficient under current policy. No change to existing normalized geometry UVs. Do not infer lookup rectangle from displaced POM UV. Determine original rect first, then compute one local coordinate and original derivative set; final POM local offset feeds separate source/aux UV transforms, and any optional height rect must map from same original local coordinate. Original ray hit uses explicit LOD0 or existing safe route. CPU emissive sampler must use same rect transform, and not assume full base/PBR dimensions equal.

Packet capability/message IDs must be negotiated with existing protocol and POM reserved bit37/messages59–62; no ID assignment here. Distinct, immutable optional staged atlas identity includes both layouts, all mapping bytes, source/aux hashes, mip settings and semantic revision; reject partial data, stale generation, ambiguous or missing rect, out-of-range indices, bad lengths, overlap (except exact shared identity). Old peers retain three-plane same-size A0 path. Native sender/receiver and cache need explicit extension, including animation/live updates, external packs, texture filtering, ray/clipmap/water paths, and CPU emissive geometry, before activation. Feature remains offline until full Fabric targets and UE platform tests.

Reproduce:
```
python tools/prepare_aux_atlas_inventory.py --client input/client-26.3.jar --library candidate/pbr505-reference.pbr --output /tmp/505.tsv
python tools/prepare_aux_atlas_inventory.py --client input/client-26.3.jar --library candidate/pbr505-reference.pbr --library candidate/vanilla-special.pbr --output /tmp/1026.tsv
javac -d /tmp/aux fabric-bridge/src/main/java/dev/minecraftue/bridge/AuxAtlas{Layout,MipRows}.java fabric-bridge/src/atlasContract/java/dev/minecraftue/bridge/AuxAtlasLayoutContract.java
java -cp /tmp/aux dev.minecraftue.bridge.AuxAtlasLayoutContract /tmp/505.tsv /tmp/1026.tsv
```
