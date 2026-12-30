#!/usr/bin/env python3
"""Check exact historical review witness against a fresh tree-bound lexical audit.
Never alters dependencies.check or certifies structural/native equivalence.
Exit 1: strict dependency gate still fails (including all reviewed additions).
Exit 2: witness malformed, unknown/new/changed context, stale source, or bad binding.
Exit 0: original gate reports zero additions, fully commit-bound audit; no witness needed.
"""
from __future__ import annotations
import argparse,collections,hashlib,json,pathlib,sys
import dependencies as dep

KEYS=('path','role','kind','symbol','context')
DISPOSITIONS=frozenset(('REVIEWED_OWNER_CALL','REVIEWED_LEXICAL_COLLISION','REVIEWED_HOST_ADAPTER','REVIEWED_HOST_CONTEXT','REVIEWED_TEST_ADAPTER','OPEN_MUTABLE_BORROW','OPEN_HOST_WRITE','OPEN_FINAL_WRITER','OPEN_SHOT_WRITE_ADAPTER','OPEN_PROBE_BOUNDARY','OPEN_VIEWER_DEPENDENCY'))

def key(row): return tuple(row[k] for k in KEYS)

def validate(witness, baseline, inventory, report):
    if witness.get('schema')!=1 or witness.get('strict_gate_status')!='fail': raise ValueError('invalid witness schema or attempted approval')
    if witness.get('baseline_revision')!=baseline['revision'] or witness.get('baseline_tree')!=baseline['source_tree']: raise ValueError('wrong pinned A')
    if witness.get('candidate_revision')!=report['candidate_revision'] or witness.get('candidate_tree')!=inventory['source_tree']: raise ValueError('wrong candidate revision/root')
    if witness.get('candidate_commit_bound') is not report['commit_bound']: raise ValueError('binding provenance mismatch')
    if inventory.get('source_tree_verified') is not True or witness.get('source_files')!=inventory['source_files']: raise ValueError('invalid source manifest')
    # Never trust a precomputed list of additions supplied with the witness.
    additions=dep.check(baseline,inventory)
    if report.get('additions')!=additions: raise ValueError('review input does not match fresh strict delta')
    expected={key(x):x['added_count'] for x in additions}
    found={}; rows=collections.defaultdict(list)
    for row in inventory['rows']: rows[key(row)].append(row['line'])
    bkeys={(r['path'],r['line'],r['context']) for r in baseline['rows']}
    for entry in witness['entries']:
        k=key(entry)
        if k in found: raise ValueError('duplicate witness context')
        n=entry.get('added_count'); classification=entry.get('classification')
        if type(n) is not int or n<1 or classification not in DISPOSITIONS or not entry.get('reason'): raise ValueError('malformed witness entry')
        if entry.get('candidate_blob')!=inventory['source_files'].get(entry['path']) or entry.get('candidate_lines')!=rows[k]: raise ValueError('stale candidate blob/line witness')
        for ref in entry['evidence']:
            if ref['role']=='candidate_owner_declaration':
                if ref['blob']!=inventory['source_files'].get(ref['path']):raise ValueError('stale owner declaration')
            elif ref['role']=='baseline_candidate_context':
                if ref['blob']!=baseline['source_files'].get(ref['path']) or (ref['path'],ref['line'],ref['context']) not in bkeys:raise ValueError('invalid baseline context')
            else:raise ValueError('unknown evidence role')
        found[k]=n
    if expected!=found:
        raise ValueError(f'unknown/new/missing or changed contexts: unreviewed={len(set(expected)-set(found))}, stale={len(set(found)-set(expected))}, changed_counts={sum(expected[k]!=found[k] for k in set(expected)&set(found))}')
    classification_counts=dict(collections.Counter(e['classification'] for e in witness['entries']))
    if witness.get('counts')!=classification_counts:raise ValueError('disposition count mismatch')
    return {'witness_complete':True,'strict_gate_status':'fail','candidate_commit_bound':report['commit_bound'],'additions_distinct':len(additions),'additions_counted':sum(expected.values()),'dispositions':classification_counts,'open_distinct':sum(v for k,v in classification_counts.items() if k.startswith('OPEN_')),'meaning':'exact historical lexical review coverage only; original strict gate not waived'}

def main(argv=None):
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--root',type=pathlib.Path,required=True);p.add_argument('--revision',required=True);p.add_argument('--expected-tree',type=pathlib.Path,required=True);p.add_argument('--baseline',type=pathlib.Path,required=True);p.add_argument('--witness',type=pathlib.Path,required=True);p.add_argument('--source-subset',action='store_true');p.add_argument('--output',type=pathlib.Path)
    a=p.parse_args(argv)
    try:
        base=dep.read_frozen_report(a.baseline); tree=json.loads(a.expected_tree.read_text()); inv=dep.inventory(a.root,revision=a.revision,expected_tree=tree)
        if not a.source_subset:dep.check_commit_binding(a.root,a.revision,inv['source_tree'])
        additions=dep.check(base,inv)
        if not additions and not a.source_subset:
            dep.write_json({'strict_gate_status':'pass','candidate_commit_bound':True,'witness_complete':False,'additions_distinct':0},a.output);return 0
        report={'candidate_revision':a.revision,'commit_bound':not a.source_subset,'additions':additions}
        witness=json.loads(a.witness.read_text());result=validate(witness,base,inv,report);dep.write_json(result,a.output);return 1
    except (ValueError,KeyError,TypeError,OSError,UnicodeError) as exc:
        print('dependency witness:',exc,file=sys.stderr);return 2
if __name__=='__main__':raise SystemExit(main())
