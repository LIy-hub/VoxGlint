"""Prepare offline A1 Java layout fixture from actual vanilla client inventory.
Source coordinates intentionally synthetic; do not ship them as native mapping.
Shared fallback for unrepresented sprites is a capacity scenario, not a claim
that all such sprites have identical material semantics in production.
"""
from argparse import ArgumentParser
from pathlib import Path
from zipfile import ZipFile
from hashlib import sha256
from io import BytesIO
from PIL import Image
from estimate_pbr_atlas import static_layout, TEXTURES
from pbr_container import parse

def main():
    p=ArgumentParser(description=__doc__)
    p.add_argument("--client",type=Path,required=True)
    p.add_argument("--library",type=Path,action="append",required=True)
    p.add_argument("--output",type=Path,required=True)
    args=p.parse_args()
    entries={}
    for f in args.library:
        for name, record in parse(f.read_bytes()).items():
            if name in entries: raise ValueError("duplicate library entry: "+name)
            entries[name]=record
    layout=static_layout(args.client)
    x=y=row_h=0
    matched=set()
    excluded=set()
    out=[]
    with ZipFile(args.client) as z:
        for path,(w,h,animated) in sorted(layout.items()):
            if x+w>4096: x=0; y+=row_h; row_h=0
            if y+h>4096: raise ValueError("synthetic fixture overflow")
            name=path.removeprefix(TEXTURES+"block/").removesuffix(".png")
            authored=name in entries
            if authored and (animated or (w,h)!=(16,16)):
                excluded.add(name); authored=False
            if authored:
                with Image.open(BytesIO(z.read(path))) as im:
                    rgba=im.convert("RGBA")
                    rgba.putdata([pixel if pixel[3] else (0,0,0,0) for pixel in rgba.getdata()])
                    digest=sha256(rgba.tobytes()).digest()
                if digest!=entries[name][0]:
                    raise ValueError("nonmatching static library entry: "+name)
                matched.add(name)
            out.append(f"{path}\t{x}\t{y}\t{w}\t{h}\t{64 if authored else 16}\t{'authored' if authored else 'fallback'}")
            x+=w; row_h=max(row_h,h)
    if matched|excluded!=set(entries): raise ValueError("unmatched entries: "+str(set(entries)-matched-excluded))
    print("Excluded non-static or non-16x16 library entries:",sorted(excluded))
    args.output.write_text("\n".join(out)+"\n")
    print(f"{len(layout)} source sprites, {len(matched)} exact authored matches; {len(layout)-len(matched)} hypothetical fallback sprites")

if __name__=="__main__": main()
