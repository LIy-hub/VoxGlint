# /// script
# requires-python = ">=3.11"
# dependencies = ["fonttools==4.69.1", "resvg-py==0.2.6", "pillow==13.0.0"]
# ///
"""Rebuild the VoxGlint wordmark with `uv run branding/render-wordmark.py`."""

import argparse
from io import BytesIO
from pathlib import Path
from urllib.request import urlopen
from xml.etree import ElementTree

from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.ttLib import TTFont
from PIL import Image
from resvg_py import svg_to_bytes


BRANDING = Path(__file__).resolve().parent
TEXTURES = BRANDING.parent / "fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/textures/gui"
FONT_SOURCE = "https://raw.githubusercontent.com/floriankarsten/space-grotesk/7220f5d04813fe83babe76d4fd23e02275021280/fonts/otf"
SVG_NS = "http://www.w3.org/2000/svg"
WIDTH, HEIGHT = 3584, 512
CAP_HEIGHT = 352
ICON_HEIGHT = CAP_HEIGHT * 1.15
ICON_GAP = CAP_HEIGHT * 0.37
TRACKING = CAP_HEIGHT * 0.075
PAIR_ADJUSTMENTS = {"VO": -16, "OX": -8, "XG": 14, "LI": 8, "NT": -8}
BACKGROUND = "#0E1420"


def open_font(weight, directory):
    name = f"SpaceGrotesk-{weight}.otf"
    if directory is not None:
        return TTFont(directory / name)
    with urlopen(f"{FONT_SOURCE}/{name}", timeout=20) as source:
        return TTFont(BytesIO(source.read()))


def wordmark_paths(font_directory):
    paths = []
    left, right = float("inf"), float("-inf")
    cursor = 0.0
    previous = ""
    for text, weight in [("VOX", "Bold"), ("GLINT", "Regular")]:
        with open_font(weight, font_directory) as font:
            glyphs = font.getGlyphSet()
            cmap = font.getBestCmap()
            scale = CAP_HEIGHT / font["OS/2"].sCapHeight
            for letter in text:
                glyph = glyphs[cmap[ord(letter)]]
                bounds = BoundsPen(glyphs)
                glyph.draw(bounds)
                x_min, _, x_max, _ = bounds.bounds
                cursor += PAIR_ADJUSTMENTS.get(previous + letter, 0)
                left = min(left, cursor + x_min * scale)
                right = max(right, cursor + x_max * scale)
                pen = SVGPathPen(glyphs)
                glyph.draw(pen)
                paths.append((letter, cursor, scale, pen.getCommands()))
                cursor += glyph.width * scale + TRACKING
                previous = letter
    return paths, left, right


def make_svg(font_directory):
    icon = ElementTree.parse(BRANDING / "voxglint.svg").getroot()
    # Visible bounds and optical center of the existing two-path icon in its 128 px viewBox.
    icon_left, icon_width, icon_height, icon_optical_y = 14, 105, 88, 65
    icon_scale = ICON_HEIGHT / icon_height
    icon_shift_y = HEIGHT / 2 - icon_optical_y * icon_scale
    glyphs, glyph_left, glyph_right = wordmark_paths(font_directory)
    mark_width = icon_width * icon_scale + ICON_GAP + glyph_right - glyph_left
    edge = (WIDTH - mark_width) / 2
    if edge < 48:
        raise ValueError("The wordmark exceeds the horizontal safe area")
    icon_shift_x = edge - icon_left * icon_scale
    word_shift = edge + icon_width * icon_scale + ICON_GAP - glyph_left
    baseline = (HEIGHT + CAP_HEIGHT) / 2

    lines = [
        f'<svg xmlns="{SVG_NS}" width="{WIDTH}" height="{HEIGHT}" viewBox="0 0 {WIDTH} {HEIGHT}" role="img" aria-labelledby="title">',
        '  <title id="title">VoxGlint horizontal wordmark</title>',
        '  <!-- Space Grotesk 2.0.0 (SIL OFL 1.1), Bold / Regular. All glyphs are outlines. -->',
        f'  <g transform="translate({icon_shift_x:.4f} {icon_shift_y:.4f}) scale({icon_scale:.6f})">',
    ]
    for path in icon.findall(f"{{{SVG_NS}}}path"):
        lines.append(f'    <path fill="{path.get("fill")}" d="{path.get("d")}"/>')
    lines.extend(['  </g>', '  <g fill="#FFFFFF">'])
    for letter, x, scale, path in glyphs:
        lines.append(f'    <path id="{letter.lower()}" transform="translate({word_shift + x:.4f} {baseline:g}) scale({scale:.7f} {-scale:.7f})" d="{path}"/>')
    return "\n".join(lines + ["  </g>", "</svg>", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--font-directory", type=Path, help="Use local Space Grotesk 2.0.0 OTF files")
    args = parser.parse_args()

    svg = make_svg(args.font_directory)
    rgba = Image.open(BytesIO(svg_to_bytes(svg_string=svg, skip_system_fonts=True))).convert("RGBA")
    left, top, right, bottom = rgba.getchannel("A").getbbox()
    if min(left, top, WIDTH - right, HEIGHT - bottom) < 32:
        raise ValueError("The rasterized lockup crosses its transparent safe area")

    (BRANDING / "voxglint-wordmark.svg").write_text(svg, encoding="utf-8", newline="\n")
    TEXTURES.mkdir(parents=True, exist_ok=True)
    rgba.save(TEXTURES / "voxglint_wordmark.png", optimize=True)

    preview = Image.new("RGBA", (1536, 384), BACKGROUND)
    downsampled = rgba.resize((1320, round(1320 * HEIGHT / WIDTH)), Image.Resampling.LANCZOS)
    preview.alpha_composite(downsampled, ((preview.width - downsampled.width) // 2,
                                         (preview.height - downsampled.height) // 2))
    preview.convert("RGB").save(BRANDING / "voxglint-wordmark-preview.png", optimize=True)


if __name__ == "__main__":
    main()
