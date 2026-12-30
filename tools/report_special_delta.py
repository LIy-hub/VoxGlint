"""Incremental inventory reconciliation. All 804 baseline records conserved."""
import argparse,json
from collections import Counter
from pathlib import Path
from pbr_container import parse
from pbr_native import decode_native
ROOT=Path(__file__).resolve().parents[1]
def report(static_path,native_paths,animation_names=(),extra_static_paths=()):
    baseline=json.loads((ROOT/'docs/pbr-special-progress.json').read_text())
    records={r['sprite']:r for r in baseline['records']}
    static=['block/'+n for p in (static_path,*extra_static_paths) for n in parse(p.read_bytes())]
    native=[n.name for p in native_paths for n in decode_native(p.read_bytes())]
    animation=['block/'+n for n in animation_names]
    added=static+native+animation
    if len(added)!=len(set(added)):raise ValueError('delta duplicates')
    # Semantic overlays and particle placeholders are audited as satisfied
    # by existing role-specific paths, rather than given fictional physical maps.
    nonphysical={'block/redstone_dust_overlay','block/lightning_rod_on','block/open_eyeblossom_emissive',
                 'block/firefly_bush_emissive','block/shelf_mushroom_particle','block/straw_bed_particle',
                 'entity/conduit/break_particle','block/bell_bottom','block/conduit'}
    # The 17 shulker color tiles are exclusively particle model references in
    # the actual atlas. True shulker entity skins are outside this 1309 scope.
    inventory=json.loads((ROOT/'docs/pbr-inventory-26.3.json').read_text())
    for r in inventory['records']:
        if 'shulker_box' in r['sprite'] and not r['face_blocks'] and r['particle_blocks']:
            nonphysical.add(r['sprite'])
    for n in nonphysical:
        if n in records and records[n]['status']=='deferred':
            records[n]['status']='intentionally_not_physical'
            records[n]['reason']='Particle/model placeholder or explicit colour/emission overlay; keep semantic rendering, not a physical auxiliary texture.'
    for n in added:
        if n not in records or records[n]['status']!='deferred':raise ValueError('invalid advancement '+n)
        records[n]['status']='offline_static_candidate' if n in static else ('offline_native_candidate' if n in native else 'offline_animated_candidate')
        records[n]['reason']='Independent fingerprint-matched auxiliary candidate, runtime not yet admitted.'
    next_counts=Counter(r['status'] for r in records.values())
    assert len(records)==804
    return baseline|{'records':list(records.values()),'counts':dict(next_counts)}
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',type=Path,default=ROOT/'docs/pbr-special-progress-stage2.json')
    a=p.parse_args()
    from pbr_animation_more import NAMES as animation
    r=report(ROOT/'candidate/vanilla-special-delta.pbr',sorted((ROOT/'candidate').glob('native-special-*.dyn')),animation,sorted((ROOT/'candidate').glob('special-entity-*.pbr')))
    a.output.write_text(json.dumps(r,indent=2)+'\n');print(r['counts'])
