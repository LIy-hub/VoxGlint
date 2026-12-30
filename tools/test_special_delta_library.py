from pathlib import Path
import hashlib,json,unittest
from tempfile import TemporaryDirectory
from zipfile import ZipFile
from io import BytesIO
import numpy as np
from PIL import Image
from pbr_container import parse
from pbr_native import decode_native
from bake_special_pbr import build
from bake_special_delta import modules
from report_special_delta import report
ROOT=Path(__file__).resolve().parents[1];CLIENT=ROOT/'input/client-26.3.jar'
class DeltaTest(unittest.TestCase):
 @unittest.skipUnless(CLIENT.exists(),'official local client absent')
 def test_delta_native_fingerprints_and_reproducibility(self):
  p=ROOT/'candidate/vanilla-special-delta.pbr'
  if not p.exists():self.skipTest('delta artifact absent')
  with TemporaryDirectory() as d:
   c=Path(d)/'delta.pbr';build(CLIENT,c,modules());self.assertEqual(c.read_bytes(),p.read_bytes())
  native_paths=sorted((ROOT/'candidate').glob('native-special-*.dyn'))
  records=[r for path in native_paths for r in decode_native(path.read_bytes())]
  with ZipFile(CLIENT) as z:
   for r in records:
    a=np.array(Image.open(BytesIO(z.read('assets/minecraft/textures/'+r.name+'.png'))).convert('RGBA'))
    a[a[...,3]==0]=0
    self.assertEqual(a.shape,(r.height,r.width,4))
    self.assertEqual(hashlib.sha256(a.tobytes()).digest(),r.fingerprint,r.name)
    m=np.frombuffer(r.maps,dtype=np.uint8).reshape(-1,6)
    self.assertLessEqual(float(np.linalg.norm(m[:,:2]/127.5-1,axis=-1).max()),1+np.sqrt(2)/255)
  from pbr_animation_more import NAMES
  result=report(p,native_paths,NAMES,sorted((ROOT/'candidate').glob('special-entity-*.pbr')))
  self.assertEqual(sum(result['counts'].values()),804)
  self.assertEqual(len({r['sprite'] for r in result['records']}),804)
if __name__=='__main__':unittest.main()
