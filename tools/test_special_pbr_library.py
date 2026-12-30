"""End-to-end reproducibility and strict partition of offline special maps."""
from pathlib import Path
from tempfile import TemporaryDirectory
import hashlib,json,unittest
from zipfile import ZipFile
import numpy as np
from bake_special_pbr import build,source,families
from pbr_container import parse
ROOT=Path(__file__).resolve().parents[1]
CLIENT=ROOT/'input/client-26.3.jar'
LIBRARY=ROOT/'candidate/vanilla-special.pbr'
RUNTIME=ROOT/'fabric-bridge/src/main/resources/assets/minecraft_ue_bridge/vanilla.pbr'
class SpecialLibrary(unittest.TestCase):
    @unittest.skipUnless(CLIENT.exists(),'official client not available')
    def test_exact_reproducible_separate_candidate(self):
        baseline=RUNTIME.read_bytes()
        pins=json.loads((ROOT/'tools/pbr505_record_hashes.json').read_text())
        self.assertEqual(len(pins),505)
        old=parse(baseline)
        for name,expected in pins.items():
            self.assertEqual(hashlib.sha256(old[name][2]).hexdigest(),expected,name)
        from join_special_pbr import joined
        shard_paths=sorted((ROOT/'candidate').glob('vanilla-special-??.pbr'))
        if not shard_paths and not LIBRARY.exists():self.skipTest('candidate not available')
        candidate=joined(shard_paths) if shard_paths else LIBRARY.read_bytes()
        if LIBRARY.exists():self.assertEqual(candidate,LIBRARY.read_bytes())
        with TemporaryDirectory() as temp:
            p=Path(temp)/'candidate.pbr'
            n=build(CLIENT,p)
            self.assertEqual(p.read_bytes(),candidate)
        r=parse(candidate); base=parse(baseline)
        self.assertEqual(n,len(r))
        self.assertFalse(set(r)&set(base))
        self.assertEqual(set(r),{x for m in families() for x in m.NAMES})
        with ZipFile(CLIENT) as jar:
            for name,(fingerprint,pixels,_) in r.items():
                self.assertEqual(fingerprint,hashlib.sha256(source(jar,name).tobytes()).digest(),name)
                a=np.frombuffer(pixels,dtype=np.uint8).reshape(-1,6)
                self.assertLessEqual(float(np.linalg.norm(a[:,:2]/127.5-1,axis=-1).max()),1+np.sqrt(2)/255)
                self.assertGreaterEqual(int(a[:,3].min()),2)
                self.assertGreaterEqual(int(a[:,5].min()),132)
        self.assertEqual(RUNTIME.read_bytes(),baseline)
if __name__=='__main__':unittest.main()
