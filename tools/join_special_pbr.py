"""Join independently validated portable offline VGP shards, not runtime asset."""
from pathlib import Path
from pbr_container import header,parse
import hashlib,argparse
ROOT=Path(__file__).resolve().parents[1]
PIN='b24577388ca01d7d1f55be3825e34e33fe566efe24fb933c87170ab059ea8f0e'
def joined(paths):
    all_records={}
    for p in paths:
        records=parse(p.read_bytes())
        if set(records)&set(all_records):raise ValueError('duplicate shard record')
        all_records.update(records)
    out=header(len(all_records))+b''.join(v[2] for v in all_records.values())
    if hashlib.sha256(out).hexdigest()!=PIN:raise ValueError('wrong candidate bytes or shard order')
    return out
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output',type=Path,default=ROOT/'candidate/vanilla-special.pbr')
    a=p.parse_args()
    if a.output.resolve()==(ROOT/'fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr').resolve():p.error('offline candidate only')
    paths=sorted((ROOT/'candidate').glob('vanilla-special-??.pbr'))
    a.output.write_bytes(joined(paths))
    print('521-map candidate SHA256',PIN)
