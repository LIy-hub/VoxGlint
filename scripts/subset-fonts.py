"""Rebuild only when changing heading text or upstream fonts. See README.md."""
from hashlib import sha256
from html.parser import HTMLParser
from pathlib import Path
import json
import sys

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

ROOT = Path(__file__).resolve().parents[1]
DEST = ROOT / "media" / "fonts"


class Headings(HTMLParser):
    def __init__(self):
        super().__init__()
        self.inside = False
        self.chars = set()

    def handle_starttag(self, tag, attrs):
        if tag in ("h1", "h2", "h3"):
            self.inside = True

    def handle_endtag(self, tag):
        if tag in ("h1", "h2", "h3"):
            self.inside = False

    def handle_data(self, data):
        if self.inside:
            self.chars.update(c for c in data if ord(c) >= 0x3000)


def make(source, weight, chars, name):
    font = TTFont(source, recalcTimestamp=False)
    missing = set(map(ord, chars)) - font.getBestCmap().keys()
    if missing:
        raise ValueError(f"{name} lacks characters {sorted(missing)}")
    options = subset.Options()
    options.hinting = False
    options.drop_tables += ["meta"]
    options.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    options.layout_features = ["kern", "liga", "calt", "tnum"] if isinstance(weight, tuple) else []
    job = subset.Subsetter(options=options)
    job.populate(text=chars)
    job.subset(font)
    instantiateVariableFont(font, {"wght": weight}, inplace=True)
    if isinstance(weight, int):
        # A frozen instance would otherwise retain the default Thin name.
        # Keep the copyright and OFL records, and give both sets distinct IDs.
        section = Path(name).stem.split("-")[-1]
        family = f"Noto SC VG {section}"
        ps = f"VGSC-{section}{weight}"
        names = {1: family, 2: "Regular", 3: f"2.004;VG;{ps}", 4: f"{family} {weight}",
                 6: ps, 16: family, 17: "SemiBold"}
        for key, value in names.items():
            font["name"].setName(value, key, 3, 1, 0x409)
    font.flavor = "woff2"
    output = DEST / name
    font.save(output)
    print(name, len(chars), "characters,", output.stat().st_size, "bytes")


def main():
    latin, han = map(Path, sys.argv[1:])
    # google/fonts, ofl/geist/Geist[wght].ttf and ofl/notosanssc/NotoSansSC[wght].ttf
    for path, digest in [
        (latin, "73894e0448cae90a92b6c2f8732b7bb9acb7b94c418bff559dad4a18e1de9659"),
        (han, "a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da"),
    ]:
        if sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unrecognized source {path}. Check the source and license first.")
    groups = {}
    for f in (ROOT / "dist" / "zh").glob("*.html"):
        parser = Headings()
        parser.feed(f.read_text(encoding="utf-8"))
        groups[f.stem] = parser.chars
    if not {"index", "gallery", "download", "docs", "technology"} <= groups.keys():
        raise ValueError("Run npm run build first.")
    first = groups.pop("index")
    other = set.union(*groups.values()) - first
    DEST.mkdir(exist_ok=True)
    latin_set = "".join(map(chr, range(32, 127))) + "\u00a0·×–—’“”‘…©"
    make(latin, (400, 700), latin_set, "Geist-Latin.woff2")
    coverage = {}
    for file, chars in [
        ("NotoSansSC-Headline.woff2", first),
        ("NotoSansSC-Sections.woff2", other),
    ]:
        coverage[file] = "".join(sorted(chars))
        make(han, 635, coverage[file], file)
    (DEST / "headings.json").write_text(
        json.dumps(coverage, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n"
    )


if __name__ == "__main__":
    main()
