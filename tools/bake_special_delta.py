"""Second offline static special stage, disjoint from PBR505 and first 521."""
import argparse,hashlib,json
from pathlib import Path
from bake_special_pbr import build
from join_special_pbr import joined
from pbr_container import parse
ROOT=Path(__file__).resolve().parents[1]
def modules():
    import pbr_special_optical_more,pbr_dynamic_more,pbr_special_machine
    return (pbr_special_optical_more,pbr_dynamic_more,pbr_special_machine)
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('client',type=Path)
    p.add_argument('--output',type=Path,default=ROOT/'candidate/vanilla-special-delta.pbr')
    a=p.parse_args()
    previous=set(parse(joined(sorted((ROOT/'candidate').glob('vanilla-special-??.pbr')))))
    mods=modules()
    names={n for m in mods for n in m.NAMES}
    if names&previous:raise ValueError('delta duplicates the first special library')
    count=build(a.client,a.output,mods)
    print('delta',count,hashlib.sha256(a.output.read_bytes()).hexdigest())
if __name__=='__main__':main()
