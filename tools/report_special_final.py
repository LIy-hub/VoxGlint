"""Conserve the 804 baseline special entries across final disposition classes."""
from pathlib import Path
from collections import Counter
import json
ROOT=Path(__file__).resolve().parents[1]
def report(animations,static=(),dedicated=(),unreferenced=()):
    prior=json.loads((ROOT/'docs/pbr-special-progress-stage2.json').read_text())
    rows={r['sprite']:dict(r) for r in prior['records']}
    groups=[('offline_animated_candidate',['block/'+n for n in animations],
             'Exact animation source and frame auxiliary candidate, runtime not yet admitted.'),
            ('offline_static_candidate',['block/'+n for n in static],
             'Verified actual static material candidate, runtime not yet admitted.'),
            ('dedicated_path_audited',list(dedicated),
             'Existing dedicated rendering/effect path identified in source; visual/runtime acceptance not performed.'),
            ('unreferenced',list(unreferenced),
             'No resolved terrain model or particle reference; keep resource unchanged, no invented PBR map.')]
    all_names=[n for _,names,_ in groups for n in names]
    if len(set(all_names))!=len(all_names):raise ValueError('duplicated final disposition')
    for status,names,reason in groups:
        for n in names:
            if rows[n]['status']!='deferred':raise ValueError('not deferred: '+n)
            rows[n].update(status=status,reason=reason)
    counts=Counter(r['status'] for r in rows.values())
    assert len(rows)==804
    return prior|{'records':list(rows.values()),'counts':dict(counts)}

if __name__=='__main__':
    from pbr_animation_final import NAMES as animation
    from pbr_potent_sulfur import NAMES as static
    final=report(animation,static,
        ('block/water_flow','block/water_overlay','block/water_still','block/lava_flow','block/lava_still'),
        ('block/bell_side','block/bell_top'))
    (ROOT/'docs/pbr-special-progress-final.json').write_text(json.dumps(final,indent=2)+'\n')
    print(final['counts'])
