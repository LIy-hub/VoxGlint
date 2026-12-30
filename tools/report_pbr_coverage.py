"""Conservative static block model texture-reference coverage, not rendered coverage."""
import argparse
import json
from functools import lru_cache
from pathlib import Path
from zipfile import ZipFile
from bake_vanilla_pbr import NAMES


def report(client):
    known = set(NAMES)
    with ZipFile(client) as jar:
        names = set(jar.namelist())
        @lru_cache(None)
        def model(key):
            if not isinstance(key, str): return {}, False
            key = key.removeprefix('minecraft:')
            path = 'assets/minecraft/models/' + key + '.json'
            if path not in names: return {}, False
            data = json.loads(jar.read(path))
            inherited, complete = model(data['parent']) if 'parent' in data else ({}, True)
            return inherited | data.get('textures', {}), complete
        def refs(node):
            if isinstance(node, dict):
                if isinstance(node.get('model'), str): yield node['model']
                for k, v in node.items():
                    if k != 'model': yield from refs(v)
            elif isinstance(node, list):
                for v in node: yield from refs(v)
        def vals(key):
            textures, complete = model(key)
            out = set()
            for value in textures.values():
                seen = set()
                while isinstance(value, str) and value.startswith('#') and value not in seen:
                    seen.add(value); value = textures.get(value[1:])
                if not isinstance(value, str):
                    complete = False; continue
                path = value.removeprefix('minecraft:')
                if path.startswith('block/'): out.add(path[6:])
                else: complete = False
            return out, complete
        full, partial = [], []
        allrefs = set()
        for path in sorted(names):
            if not path.startswith('assets/minecraft/blockstates/') or not path.endswith('.json'): continue
            models = set(refs(json.loads(jar.read(path))))
            resolved = [vals(m) for m in models]
            coverage = set().union(*(v for v,c in resolved))
            allrefs |= coverage
            ident = path.rsplit('/', 1)[1][:-5]
            if coverage and coverage <= known and all(c and v for v,c in resolved): full.append(ident)
            elif coverage & known: partial.append(ident)
        return {'texture_entries': len(known), 'full_static_model_reference_count': len(full),
                'partial_or_unresolved_reference_count': len(partial),
                'full_static_model_reference_ids': full, 'partial_or_unresolved_reference_ids': partial,
                'entries_not_referenced_by_models': sorted(known-allrefs),
                'limitations': 'Static JSON blockstate/model reference check only; no custom renderers, texture binding at runtime, variants not declared in JSON, or UE/gameplay verification. Counts include slabs, stairs, fences and similar blocks reusing the same texture.'}

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('client', type=Path)
    args = parser.parse_args()
    print(json.dumps(report(args.client), indent=2))
