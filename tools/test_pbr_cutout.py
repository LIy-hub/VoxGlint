import hashlib,json,sys,unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
import numpy as np
from PIL import Image
from pbr_cutout import NAMES,bake,NEUTRAL,WOOD,WAX,CRYSTAL,masked_delta
ROOT=Path(__file__).resolve().parents[1]
CLIENT=ROOT/'input/client-26.3.jar'
class Cutout(unittest.TestCase):
    def test_holes_do_not_generate_derivatives(self):
        mask=np.ones((64,64),bool);mask[:,24:40]=False
        h=np.full((64,64),.3);h[~mask]=0
        np.testing.assert_array_equal(masked_delta(h,mask,1,1)[mask],0)

    def test_hidden_colour_and_neutral(self):
        a=np.full((16,16,4),[100,70,30,255],np.uint8);a[:,4:12,3]=0
        b=a.copy();b[a[...,3]==0,:3]=200
        for n in ('acacia_door_top','copper_grate','red_candle','cobweb'):
            x=bake(n,a)
            np.testing.assert_array_equal(x,bake(n,b))
            self.assertTrue(np.all(x[:,16:48]==NEUTRAL))

    @unittest.skipUnless(CLIENT.exists(),'official client absent')
    def test_actual_client(self):
        d=json.loads((ROOT/'docs/pbr-inventory-26.3.json').read_text())
        records={r['sprite'][6:]:r for r in d['records'] if r['sprite'].startswith('block/')}
        self.assertEqual(len(NAMES),len(set(NAMES)))
        with ZipFile(CLIENT) as z:
            for n in NAMES:
                with self.subTest(n=n):
                    r=records[n]
                    self.assertEqual(r['intrinsic_category'],'cutout_structure')
                    self.assertFalse(r['animated']);self.assertTrue(r['face_blocks'])
                    a=np.array(Image.open(BytesIO(z.read(r['source']))).convert('RGBA'))
                    self.assertEqual(a.shape,(16,16,4))
                    b=bake(n,a);self.assertEqual(b.shape,(64,64,6));self.assertEqual(b.dtype,np.uint8)
                    np.testing.assert_array_equal(b,bake(n,a))
                    m=(a[...,3]==255).repeat(4,0).repeat(4,1)
                    self.assertTrue(np.all(b[~m]==NEUTRAL))
                    xy=b[m,:2]/127.5-1
                    self.assertLessEqual(np.linalg.norm(xy,axis=1).max(),1+np.sqrt(2)/255)
                    if n in WOOD+WAX+CRYSTAL:self.assertTrue(np.all(b[m,4]==0))
if __name__=='__main__':unittest.main()
