"""Final special ledger: actual candidates and explicit rendering dispositions."""
from pathlib import Path
import json,unittest
from pbr_animation import decode
from pbr_container import parse
ROOT=Path(__file__).resolve().parents[1]
class FinalInventory(unittest.TestCase):
 def test_final_ledger(self):
  final=ROOT/'docs/pbr-special-progress-final.json'
  if not final.exists():self.skipTest('final audit not generated')
  r=json.loads(final.read_text());d={x['sprite']:x for x in r['records']}
  self.assertEqual(len(d),804);self.assertEqual(sum(r['counts'].values()),804)
  candidates=decode((ROOT/'candidate/animated-final-candidate.vgf').read_bytes())
  for e in candidates:self.assertEqual(d['block/'+e.name]['status'],'offline_animated_candidate')
  if (ROOT/'candidate/potent-sulfur.pbr').exists():
   for n in parse((ROOT/'candidate/potent-sulfur.pbr').read_bytes()):
    self.assertEqual(d['block/'+n]['status'],'offline_static_candidate')
  self.assertEqual(d['block/water_still']['status'],'dedicated_path_audited')
  self.assertEqual(d['block/nether_portal']['status'],'deferred')
if __name__=='__main__':unittest.main()
