"""Full per-sprite status ledger. Candidate is not runtime PBR coverage."""
import argparse,json
from pathlib import Path
from pbr_container import parse
from pbr_animation import NAMES as ANIMATED
ROOT=Path(__file__).resolve().parents[1]
REASONS={
 'animated':'Dedicated frame sequence, interpolation and runtime patch transport require qualification.',
 'translucent':'Dedicated optical/flow/overlay semantics not proven by a PBR auxiliary map.',
 'dynamic_entity':'Needs full state/model or dynamic/entity renderer contract, not static sprite substitution.',
 'emissive_state':'Requires paired material/emission mask and state-specific live energy verification.',
 'cutout_structure':'Requires visible-surface alpha/topology and mip qualification.',
 'foliage_plant':'Requires two-sided, tint, wind and alpha-mip validation.',
 'overlay_debug':'Diagnostic/destruction overlay; preserve existing semantic rendering, no physical PBR map required.',
 'particle_only':'Particle-only texture; texture atlas membership is not terrain material rendering.',
}
def report():
    source=json.loads((ROOT/'docs/pbr-inventory-26.3.json').read_text())
    from join_special_pbr import joined
    path=ROOT/'candidate/vanilla-special.pbr'
    candidate=path.read_bytes() if path.exists() else joined(sorted((ROOT/'candidate').glob('vanilla-special-??.pbr')))
    static=set(parse(candidate))
    animation=set(ANIMATED)
    rows=[]
    for r in source['records']:
        if r['in_pbr_manifest']:continue
        n=r['sprite'].removeprefix('block/')
        if r['sprite'].startswith('block/') and n in static:
            state='offline_static_candidate';reason='Authored fingerprint-bound auxiliary maps; runtime path not admitted.'
        elif r['sprite'].startswith('block/') and n in animation:
            state='offline_animated_candidate';reason='Frame sequence and auxiliary maps verified offline; animation runtime not admitted.'
        else:
            reason=REASONS.get(r['category'],'No verified terrain surface path.')
            state='intentionally_not_physical' if r['category'] in ('overlay_debug','particle_only') else 'deferred'
            if n=='frogspawn':reason='Semi-aquatic surface and transparent egg silhouette require independent water-compatible rendering.'
        rows.append({'sprite':r['sprite'],'category':r['category'],'status':state,'reason':reason})
    from collections import Counter
    groups=Counter(x['status'] for x in rows)
    assert len(rows)==804 and groups['offline_static_candidate']==len(static) and groups['offline_animated_candidate']==len(animation)
    return {'original_runtime_entries':505,'remaining_special_at_baseline':804,'counts':dict(groups),'records':rows,
            'limitations':'Offline-only; no candidate is counted in runtime acceptance or packaged PBR library.'}
if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--output',type=Path,default=ROOT/'docs/pbr-special-progress.json');a=p.parse_args()
    result=report();a.output.write_text(json.dumps(result,indent=2)+'\n');print(result['counts'])
