"""Check the extra building family contracts without needing a client jar."""
import unittest
import numpy as np
from pbr_building_extra import NAMES, POWDER, BEDS, bake

class ExtraBuildingTest(unittest.TestCase):
    def setUp(self):
        self.src=np.full((16,16,4),255,dtype=np.uint8)
    def test_contracts(self):
        self.assertEqual(len(NAMES),97)
        self.assertEqual(len(set(NAMES)),len(NAMES))
        for n in NAMES:
            a=bake(n,self.src)
            self.assertEqual(a.shape,(64,64,6),n)
            self.assertEqual(a.dtype,np.uint8,n)
            self.assertTrue((a[:,:,4]==0).all(),n)
            self.assertEqual(a.tobytes(),bake(n,self.src).tobytes(),n)
    def test_color_family_shared_normals(self):
        red=self.src.copy(); red[:,:,:3]=(160,0,0)
        for a,b in [('white_concrete_powder','red_concrete_powder'),('white_bed_head_up','red_bed_head_up'),('white_bed_foot_up','red_bed_foot_up')]:
            np.testing.assert_array_equal(bake(a,self.src)[:,:,:2],bake(b,red)[:,:,:2])
        self.assertEqual(len(POWDER),16)
        self.assertEqual(len(BEDS),32)
    def test_separate_material_responses(self):
        dry=bake('sponge',self.src); wet=bake('wet_sponge',self.src)
        self.assertGreater(dry[:,:,3].mean(),wet[:,:,3].mean())
        dry=bake('farmland',self.src); wet=bake('farmland_moist',self.src)
        self.assertGreater(dry[:,:,3].mean(),wet[:,:,3].mean())
        concrete=bake('white_concrete_powder',self.src); ice=bake('blue_ice',self.src)
        self.assertGreater(concrete[:,:,3].mean(),ice[:,:,3].mean())
    def test_wrong_input(self):
        for src in [self.src[:8], self.src.astype(float)]:
            with self.assertRaises(ValueError): bake('blue_ice',src)
        self.src[0,0,3]=0
        with self.assertRaises(ValueError): bake('blue_ice', self.src)
        with self.assertRaises(ValueError): bake('red_shulker_box', np.full((16,16,4),255,np.uint8))

if __name__=='__main__': unittest.main()
