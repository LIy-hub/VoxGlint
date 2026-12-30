"""Static wood-family PBR maps; preserves original 16-texel geometry.

Only auxiliary maps are authored. Source pixels are read to derive on-grid
material masks, not copied to the generated output. Animated fungal bark is
excluded; static fungal planks and cut faces use the same wood-family model.
"""
import hashlib

import numpy as np

# All 55 names are immutable, static 16x16 targets in the 26.3 client.
NAMES = """
acacia_planks acacia_log acacia_log_top stripped_acacia_log stripped_acacia_log_top
birch_planks birch_log birch_log_top stripped_birch_log stripped_birch_log_top
cherry_planks cherry_log cherry_log_top stripped_cherry_log stripped_cherry_log_top
dark_oak_planks dark_oak_log dark_oak_log_top stripped_dark_oak_log stripped_dark_oak_log_top
jungle_planks jungle_log jungle_log_top stripped_jungle_log stripped_jungle_log_top
mangrove_planks mangrove_log mangrove_log_top stripped_mangrove_log stripped_mangrove_log_top
pale_oak_planks pale_oak_log pale_oak_log_top stripped_pale_oak_log stripped_pale_oak_log_top
poplar_planks poplar_log poplar_log_top stripped_poplar_log stripped_poplar_log_top
spruce_planks spruce_log spruce_log_top stripped_spruce_log stripped_spruce_log_top
stripped_oak_log stripped_oak_log_top
crimson_planks crimson_stem_top stripped_crimson_stem stripped_crimson_stem_top
warped_planks warped_stem_top stripped_warped_stem stripped_warped_stem_top
""".split()


def bake(name, src, *, return_height=False):
    from bake_vanilla_pbr import blur, facets, relief

    if name not in NAMES:
        raise ValueError(f"Unsupported static wood texture: {name}")
    src = np.asarray(src)
    if src.shape != (16, 16, 4) or src.dtype != np.uint8 or np.any(src[..., 3] != 255):
        raise ValueError(f"{name}: expected opaque 16x16 RGBA8")
    lum = src[..., :3].astype(float) @ np.array([.2126, .7152, .0722])
    low, high = np.percentile(lum, [2, 98])
    tone = np.clip((lum - low) / max(1., high - low), 0, 1)
    y, x = np.indices((16, 16))
    expand = lambda a: a.repeat(4, axis=0).repeat(4, axis=1)
    rng = np.random.default_rng(int.from_bytes(hashlib.sha256(name.encode()).digest()[:8], "big"))
    dust = rng.standard_normal((64, 64))
    fine = blur(dust, 2)
    grain = blur(dust, 8, (1,) if name.endswith("_planks") else (0,))

    stripped = name.startswith("stripped_")
    if name.endswith("_planks"):
        # Vanilla's staggered four-row courses, one texel of dark mortar-like
        # long seam; end-joints alternate x=15 and x=7. Only a genuinely dark
        # end texel is recessed: do not engrave a seam independent of the art.
        joint = y % 4 == 3
        end_candidate = ((x + 8*(y//4)) % 16 == 15) & ~joint
        baseline = (np.roll(tone, 1, 1) + np.roll(tone, -1, 1)) * .5
        end = end_candidate & (tone < baseline - .08)
        h = np.where(joint, 0., np.where(end, .34, .50))
        # Board interiors stay planar; color classes affect roughness not
        # broad height. Microfibres follow the grain, fading out in joints.
        detail = .008 * grain * expand(~joint & ~end)
        rough = .63 - .12*tone + .18*joint + .09*end
        pore = .48 + .29*joint + .11*end
        bevel = 1.0
    elif name.endswith("_top"):
        # End-grain growth bands are already drawn as squared rings in the
        # source. Local contrast tracks their actual texel boundaries.
        # Do not synthesize radial sine bands or a new perimeter frame.
        adjacent = sum(np.roll(tone, n, axis=axis)
                       for axis in (0, 1) for n in (-1, 1)) * .25
        rings = np.clip(tone - adjacent, -.65, .65)
        h = .07*rings
        rough = .66 - .11*tone
        pore = np.full((16, 16), .62)
        if not stripped:
            edge = (x == 0) | (x == 15) | (y == 0) | (y == 15)
            # Cut core is distinct from the vanilla one-texel bark perimeter
            # even on light birch. Recess the bark slightly; do not smooth it.
            h -= .13*edge
            rough += .18*edge
            pore += .15*edge
        detail = .004 * fine
        bevel = 1.0
    else:
        # Bark and shaved wood have vertically oriented fibrous valleys.
        # A contrast response relative to horizontal neighbours suppresses
        # broad lighting gradients and follows actual vertical grain.
        shoulder = (np.roll(tone, 1, 1) + np.roll(tone, -1, 1)) * .5
        grooves = np.clip(shoulder - tone, 0, 1)
        h = (-.10 if stripped else -.29) * grooves
        rough = (.59 if stripped else .77) + (.10 if stripped else .13)*grooves - .045*tone
        pore = (.49 if stripped else .70) + .16*grooves
        detail = (.010 if stripped else .019) * grain
        bevel = .88
    if return_height:
        return expand(h)
    dx, dy, cavity = relief(expand(h), detail, bevel)
    normal = np.sqrt(1 + dx*dx + dy*dy)
    channels = [
        .5 + .5*dx/normal,
        .5 + .5*dy/normal,
        expand(np.clip(pore, 0, 1)),
        np.clip(facets(expand(rough)) + .012*fine, .10, .99)**2,
        np.zeros((64, 64)),
        np.maximum(.64, 1-.85*cavity),
    ]
    return np.rint(255*np.stack(channels, axis=-1)).astype(np.uint8)
