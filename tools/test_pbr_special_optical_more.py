from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
import json,unittest
from PIL import Image
import numpy as np
from pbr_special_optical_more import NAMES,bake,NEUTRAL
ROOT=Path(__file__).resolve().parents[1]
CLIENT=ROOT/'input/client-26.3.jar'
class OpticalMore(unittest.TestCase):
 @unittest.skipUnless(CLIENT.exists(),'official client absent')
 def test_actual_sources(self):
  d=json.loads((ROOT/'docs/pbr-inventory-26.3.json').read_text())
  records={r['sprite'][6:]:r for r in d['records'] if r['sprite'].startswith('block/')}
  with ZipFile(CLIENT) as z:
   for n in NAMES:
    with self.subTest(n=n):
     r=records[n];self.assertEqual(r['category'],'translucent');self.assertTrue(r['face_blocks']);self.assertFalse(r['animated'])
     a=np.array(Image.open(BytesIO(z.read(r['source']))).convert('RGBA'))
     v=(a[...,3]>0).repeat(4,0).repeat(4,1)
     b=bake(n,a);self.assertTrue(np.all(b[~v]==NEUTRAL))
     self.assertTrue(np.all(b[v,:2]==128));self.assertTrue(np.all(b[v,4]==0));self.assertTrue(np.all(b[v,5]==255))
     x=a.copy();x[a[...,3]==0,:3]=255
     np.testing.assert_array_equal(b,bake(n,x))
if __name__=='__main__':unittest.main()
