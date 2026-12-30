"""Offline-only special material candidate library. Never overwrite runtime PBR.

The records deliberately reuse VGP framing but are *not* a drop-in runtime
library: binary alpha mips, optical semantics, animation and state contracts
must be qualified before admitting each family to the renderer. Only auxiliary
maps are exported, not source images.
"""
import argparse
import hashlib
import json
import os
import tempfile
from pathlib import Path
from io import BytesIO
from zipfile import ZipFile
import numpy as np
from PIL import Image

from pbr_container import header,parse
import pbr_cutout

ROOT=Path(__file__).resolve().parents[1]
PIN="e877b6a07acd633fb3bb475002175cec036e7b87"

def families():
    # Each module is a deliberate authored family. No automatic generic fallback.
    import pbr_emissive, pbr_foliage, pbr_stateful, pbr_optical
    return (pbr_cutout,pbr_emissive,pbr_foliage,pbr_stateful,pbr_optical)

def source(jar,name):
    path="assets/minecraft/textures/block/"+name+".png"
    if path+".mcmeta" in jar.namelist() and "animation" in json.loads(jar.read(path+".mcmeta")):
        raise ValueError(f"{name}: animated sources require a different runtime contract")
    pixels=np.array(Image.open(BytesIO(jar.read(path))).convert("RGBA"))
    if pixels.shape!=(16,16,4):
        raise ValueError(f"{name}: invalid frame size")
    pixels[pixels[...,3]==0]=0
    return pixels

def build(client,output,modules=None):
    if hashlib.sha1(client.read_bytes()).hexdigest()!=PIN: raise ValueError("official 26.3 client required")
    modules=tuple(families() if modules is None else modules)
    manifest=json.loads((ROOT/'docs/pbr-inventory-26.3.json').read_text())
    records={r['sprite'][6:]:r for r in manifest['records'] if r['sprite'].startswith('block/')}
    runtime=ROOT/'fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr'
    if output.resolve()==runtime.resolve():
        raise ValueError("special candidates must not replace the runtime asset")
    names=[n for module in modules for n in module.NAMES]
    if len(names)!=len(set(names)):raise ValueError("overlapping special recipes")
    for n in names:
        r=records.get(n)
        if r is None or r['in_pbr_manifest'] or not r['face_blocks'] or r['animated'] or r['size']!=[16,16]:
            raise ValueError(f"{n}: not an eligible new static face candidate")
    output.parent.mkdir(parents=True,exist_ok=True)
    temp=None
    try:
        with ZipFile(client) as jar, tempfile.NamedTemporaryFile(mode='wb',dir=output.parent,prefix=output.name+'.',delete=False) as out:
            temp=Path(out.name);out.write(header(len(names)))
            for module in modules:
                for n in module.NAMES:
                    src=source(jar,n)
                    if hasattr(module,'bake_from_client'):
                        result=module.bake_from_client(jar,n)
                    else:result=module.bake(n,src)
                    if result.shape!=(64,64,6) or result.dtype!=np.uint8:
                        raise ValueError(f"{n}: invalid output")
                    name=n.encode('ascii')
                    out.write(bytes([len(name)])+name+hashlib.sha256(src.tobytes()).digest()+result.tobytes())
            out.flush();os.fsync(out.fileno())
        os.replace(temp,output)
    finally:
        if temp is not None:temp.unlink(missing_ok=True)
    return len(names)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('client',type=Path)
    p.add_argument('--output',type=Path,default=ROOT/'candidate/vanilla-special.pbr')
    a=p.parse_args()
    runtime=ROOT/'fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr'
    if a.output.resolve()==runtime.resolve():p.error("special candidates must not replace the runtime asset")
    n=build(a.client,a.output)
    print(n,'offline candidates',hashlib.sha256(a.output.read_bytes()).hexdigest())
