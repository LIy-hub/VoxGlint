"""Static-state family invariants; alpha-safe filters; no runtime claim."""
import unittest
import numpy as np
from pbr_stateful import NAMES, CRAFTER,HUE_ONLY,BEDS,SNIFFER,TURTLE,NEUTRAL,masked_relief,bake

class StatefulTest(unittest.TestCase):
    def setUp(self):
        self.src=np.full((16,16,4),255,dtype=np.uint8)
        self.src[0:2,:,:]=0
    def test_family_sizes(self):
        self.assertEqual((len(CRAFTER),len(BEDS),len(SNIFFER),len(TURTLE)),(8,81,18,3))
        self.assertEqual(len(NAMES),len(set(NAMES)))
    def test_alpha_and_rough_variation(self):
        valid=self.src[:,:,3].repeat(4,0).repeat(4,1)==255
        for n in BEDS+SNIFFER+TURTLE:
            a=bake(n,self.src)
            self.assertEqual(a.dtype,np.uint8);self.assertEqual(a.shape,(64,64,6))
            self.assertEqual(a.tobytes(),bake(n,self.src).tobytes())
            self.assertTrue((a[~valid]==NEUTRAL).all())
            span=np.ptp(a[valid],axis=0);self.assertGreaterEqual(max(span[:2]),5,n);self.assertGreater(span[3],0,n)
    def test_invisible_samples_not_derived(self):
        valid=np.ones((64,64),bool);valid[:8]=False
        h=np.zeros((64,64));d=np.zeros((64,64))
        a=masked_relief(h,d,valid,.25)
        h[:8]=100;d[:8]=100
        b=masked_relief(h,d,valid,.25)
        for v1,v2 in zip(a,b):np.testing.assert_array_equal(v1[valid],v2[valid]); np.testing.assert_array_equal(v2[~valid],0)
    def test_bed_dye_not_relief(self):
        b=self.src.copy();b[:,:,:3]=(10,70,120)
        a=bake('red_bed_foot_east',self.src);c=bake('blue_bed_foot_east',b)
        np.testing.assert_array_equal(a,c)
    def test_hue_only_state_requires_baseline_and_reuses_recipe(self):
        from pbr_metal_more import bake as machine
        base=np.full((16,16,4),255,dtype=np.uint8)
        base[0,0,:3]=(85,20,20)
        active=base.copy();active[0,0,:3]=(200,32,26)
        n='crafter_east_triggered'
        self.assertIn(n,HUE_ONLY)
        with self.assertRaises(ValueError):bake(n,active)
        np.testing.assert_array_equal(machine('crafter_east',base),bake(n,active,base_src=base))
        active[0,1,:3]=(30,30,30)
        with self.assertRaises(ValueError):bake(n,active,base_src=base)
    def test_reject_alpha(self):
        for alpha in (24,127):
            self.src[2,2,3]=alpha
            with self.assertRaises(ValueError):bake('turtle_egg',self.src)
        self.src[:,:,3]=0
        with self.assertRaises(ValueError):bake('bed_head_north',self.src)

if __name__=='__main__':unittest.main()
