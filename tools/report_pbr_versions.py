"""Read-only fingerprint comparison for explicitly supplied, verified client jars."""
import argparse,hashlib,json
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
from PIL import Image
import numpy as np
from bake_vanilla_pbr import NAMES

PINNED_SHA1 = {'26.2':'2dc72797acbc1b63fc16a11c4ac393605f453754','26.3':'e877b6a07acd633fb3bb475002175cec036e7b87','26.4.1':'c51ee711a01fe08367403248f57ab6be85b372ac','1.20.1':'0c3ec587af28e5a785c0b4a7b8a30f9a8f78f838','1.21.1':'30c73b1c5da787909b2f73340419fdf13b9def88'}

def fingerprints(library):
    from test_pbr_expansion import parse_library
    records = parse_library(library.read_bytes())
    if set(records) != set(NAMES): raise ValueError('bad inventory')
    return {name: record[0] for name, record in records.items()}

def report(library, version, client, sha1):
    digest=hashlib.sha1(client.read_bytes()).hexdigest()
    if digest!=sha1: raise ValueError(f'{version}: client digest mismatch')
    records=fingerprints(library); matched=[];missing=[];mismatch=[]
    with ZipFile(client) as z:
        for name,fp in records.items():
            try: raw=z.read('assets/minecraft/textures/block/'+name+'.png')
            except KeyError: missing.append(name);continue
            src=np.array(Image.open(BytesIO(raw)).convert('RGBA'));src[src[:,:,3]==0]=0
            if hashlib.sha256(src.tobytes()).digest()==fp: matched.append(name)
            else:mismatch.append(name)
    return {'client_sha1':digest,'matched':matched,'missing':missing,'mismatched':mismatch}

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('client_dir',type=Path);p.add_argument('--library',type=Path,default=Path(__file__).resolve().parents[1]/'fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr');args=p.parse_args();pins=dict(PINNED_SHA1)
    output={}
    for version,sha in pins.items():
        client=args.client_dir/f'client-{version}.jar'
        if not client.exists():raise FileNotFoundError(client)
        output[version]=report(args.library,version,client,sha)
    print(json.dumps(output,indent=2))
