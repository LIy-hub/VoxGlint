"""Conservative material and source-contract checks."""
import unittest
import numpy as np
from pbr_building_more import NAMES,bake

class MoreBuildingTest(unittest.TestCase):
    def setUp(self):self.src=np.full((16,16,4),255,dtype=np.uint8)
    def test_contract(self):
        self.assertEqual(len(NAMES),len(set(NAMES)))
        for n in NAMES:
            a=bake(n,self.src);self.assertEqual(a.dtype,np.uint8)
            self.assertEqual(a.shape,(64,64,6));self.assertFalse(a[:,:,4].any())
            self.assertGreaterEqual(max(np.ptp(a[:,:,0]),np.ptp(a[:,:,1])),5,n)
            self.assertGreater(np.ptp(a[:,:,3]),0,n)
            self.assertEqual(a.tobytes(),bake(n,self.src).tobytes())
    def test_target_dye_not_geometry(self):
        red=self.src.copy();red[3:5,3:5,:3]=(180,40,40)
        np.testing.assert_array_equal(bake('target_side',self.src)[:,:,:2],bake('target_side',red)[:,:,:2])
    def test_cavity_semantic(self):
        skin=self.src.copy();skin[:,:,:3]=(200,135,40)
        cavity=skin.copy();cavity[5:8,5:8,:3]=(50,20,3)
        self.assertFalse(np.array_equal(bake('carved_pumpkin',skin)[:,:,:2],bake('carved_pumpkin',cavity)[:,:,:2]))
    def test_reject(self):
        with self.assertRaises(ValueError): bake('powder_snow', self.src)
        self.src[0,0,3]=0
        with self.assertRaises(ValueError): bake('target_top', self.src)

if __name__=='__main__': unittest.main()
