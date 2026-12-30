"""Offline vanilla block-atlas texel area budget (not a stitch/GPU measurement).

Reads actual client atlas source declarations + animation metadata. Reports
minimum occupied texels and best-area power-of-two envelope. Does not account
for external packs, dynamic sprites, driver max dimensions, or actual stitcher.
"""
import argparse
from collections import Counter
from io import BytesIO
import json
from pathlib import Path
import sys
from zipfile import ZipFile

from PIL import Image

from pbr_container import parse

ROOT = Path(__file__).resolve().parents[1]
TEXTURES = "assets/minecraft/textures/"

def static_layout(client):
    with ZipFile(client) as jar:
        names = set(jar.namelist())
        paths = set()
        for source in json.loads(jar.read("assets/minecraft/atlases/blocks.json"))["sources"]:
            kind = source["type"].removeprefix("minecraft:")
            if kind == "directory":
                prefix = TEXTURES + source["source"] + "/"
                paths.update(x for x in names if x.startswith(prefix) and x.endswith(".png"))
            elif kind == "single":
                ns, name = source["resource"].split(":", 1)
                if ns != "minecraft":
                    raise ValueError(f"unexpected atlas namespace: {ns}")
                paths.add(TEXTURES + name + ".png")
            else:
                raise ValueError(f"unsupported atlas source: {source}")
        layout = {}
        for path in sorted(paths):
            with Image.open(BytesIO(jar.read(path))) as image:
                w, h = image.size
            animation = None
            if path + ".mcmeta" in names:
                animation = json.loads(jar.read(path + ".mcmeta")).get("animation")
            if animation is not None:
                if "width" in animation or "height" in animation:
                    w, h = animation.get("width", w), animation.get("height", h)
                else:
                    w = h = min(w, h)
            # Only known static 16x16 images are eligible for promotion.
            layout[path] = (w, h, animation is not None)
        return layout

def summarize(layout, entries, mip=4):
    size_grid = 1 << mip
    occupied = 0
    promoted = 0
    histogram = Counter()
    for path, (w, h, animated) in layout.items():
        if (path.startswith(TEXTURES + "block/") and path[len(TEXTURES+"block/"):-4] in entries
            and (w, h) == (16,16) and not animated):
            w = h = 64
            promoted += 1
        w = ((w + size_grid - 1) // size_grid) * size_grid
        h = ((h + size_grid - 1) // size_grid) * size_grid
        occupied += w*h
        histogram[(w,h)] += 1
    # The smallest total area in powers-of-two dimensions (not a guaranteed pack).
    shapes = [(w*h, abs(w-h),w,h) for w in (2**i for i in range(6,15))
              for h in (2**i for i in range(6,15)) if w*h >= occupied]
    _, _, w, h = min(shapes)
    # RGBA8 albedo + normal + PBR, exact sum of level 0..mip; no extra copies.
    plane_bytes = lambda width,height: 4*sum(max(1,width>>m)*max(1,height>>m) for m in range(mip+1))
    return {"promoted":promoted,"occupied_pixels":occupied,"size_envelope":[w,h],
            "min_envelope_3_rgba_mib":round(3*plane_bytes(w,h)/(1024**2),3),
            "sprite_shapes":{f"{x}x{y}":n for (x,y),n in sorted(histogram.items())}}

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--client", type=Path, default=ROOT/"input/client-26.3.jar")
    p.add_argument("--library", type=Path, action="append", default=[])
    p.add_argument("--manifest", action="store_true", help="use current baker manifest, not a generated artifact")
    p.add_argument("--mip", type=int, default=4)
    args=p.parse_args()
    layout=static_layout(args.client)
    results={"vanilla_sprites":len(layout),"mip":args.mip,
             "unpromoted":summarize(layout,set(),args.mip)}
    for lib in args.library:
        results[str(lib)]=summarize(layout,set(parse(lib.read_bytes())),args.mip)
    if args.manifest:
        from bake_vanilla_pbr import NAMES
        results["current_declared_manifest_only"]=summarize(layout,set(NAMES),args.mip)
    print(json.dumps(results,indent=2))

if __name__=="__main__":
    main()
