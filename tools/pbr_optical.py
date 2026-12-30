"""Static optical-surface auxiliary candidates; do not author transmission or opacity.

The 6-channel VGP contract is normal XY, porosity, linear roughness, metal,
AO. It has no IOR, volume absorption, optical thickness or alpha. Therefore
these maps describe surface response only, preserving native albedo and alpha;
a renderer must separately establish correct blend and transmission semantics.

Glass is deliberately planar. Painted white outlines and pane strips do not
become raised ridges. Fully transparent cells use the same dielectric
auxiliary response as the adjacent visible glass, not a fabricated rough
surface; native alpha still controls whether a fragment contributes. This
avoids adding roughness discontinuities at alpha-filtered edge samples.
"""
import numpy as np

COLORS = """white orange magenta light_blue yellow lime pink gray light_gray
cyan purple blue brown green red black""".split()
STAINED = tuple(color + "_stained_glass" + suffix
                for color in COLORS for suffix in ("", "_pane_top"))
GLASS = ("glass", "glass_pane_top", "tinted_glass") + STAINED
FROSTED = tuple(f"frosted_ice_{stage}" for stage in range(4))
HONEY = ("honey_block_bottom", "honey_block_side", "honey_block_top")
SLIME = ("slime_block",)
NAMES = GLASS + FROSTED + HONEY + SLIME

# Explicit exclusions from the inventory's optical/translucent category. These
# are existing special shader paths, state/sensor semantics or line overlays,
# not static opaque/covered optical surfaces suitable for this candidate.
EXCLUDED = (
    "lava_flow", "lava_still", "water_flow", "water_still", "water_overlay",
    "nether_portal", "powder_snow", "daylight_detector_top",
    "daylight_detector_inverted_top", "daylight_detector_side",
    "redstone_dust_dot", "redstone_dust_line0", "redstone_dust_line1",
    "redstone_dust_overlay", "tripwire",
)


def bake(name, src):
    if name not in NAMES:
        raise ValueError(name)
    src = np.asarray(src)
    if src.shape != (16, 16, 4) or src.dtype != np.uint8:
        raise ValueError(f"{name}: static vanilla RGBA8 16x16 required")
    alpha = src[..., 3]
    if not np.any(alpha) or np.all(alpha == 255):
        raise ValueError(f"{name}: expected optical alpha coverage")

    # Use constant planar normals and AO, including edge/pane borders.
    # Stained/tinted glass pigment absorption belongs to the existing optical
    # transmission shader and must not alter roughness, metal, or color here.
    rough = np.zeros((16, 16), dtype=float)
    if name in GLASS:
        rough.fill(.10 if name == "tinted_glass" else .085)
    elif name in FROSTED:
        stage = int(name.rsplit("_", 1)[-1])
        # Native crack overlays in the supplied original stages have elevated
        # alpha (238 versus the uncracked ice body's 190). This is a texture-
        # specific mask for higher scattering roughness, not alpha-derived
        # height, and it never changes the original alpha or normal.
        frost_crack = alpha >= 230
        rough[:] = .22 + .025 * stage + .23 * frost_crack
    elif name in HONEY:
        # Smooth viscous dielectric; side is slightly rougher than the top.
        rough.fill({"honey_block_bottom": .20, "honey_block_side": .24,
                    "honey_block_top": .17}[name])
    else:
        # Gel-like dielectric rather than glass or porous terrain.
        rough.fill(.29)

    linear = np.rint(255 * rough**2).astype(np.uint8)
    result = np.empty((64, 64, 6), dtype=np.uint8)
    result[:] = (128, 128, 0, 0, 0, 255)
    result[..., 3] = linear.repeat(4, 0).repeat(4, 1)
    return result
