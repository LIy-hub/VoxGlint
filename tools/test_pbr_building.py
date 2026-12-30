"""Family reuse tests independent of client archive."""
import unittest
import numpy as np
from pbr_building import NAMES,bake,family_profile
from bake_vanilla_pbr import BASE_NAMES

class BuildingTest(unittest.TestCase):
 def setUp(self):
  self.src=np.full((16,16,4),255,dtype=np.uint8)
 def test_distinct_and_static_contract(self):
  self.assertEqual(len(NAMES),54)
  self.assertEqual(len(set(NAMES)),len(NAMES))
  self.assertFalse(set(NAMES)&set(BASE_NAMES))
  for name in NAMES:
   a=bake(name,self.src)
   self.assertEqual(a.shape,(64,64,6),name)
   self.assertEqual(a.dtype,np.uint8,name)
   self.assertTrue(np.all(a[:,:,4]==0),name)
   self.assertEqual(a.tobytes(),bake(name,self.src).tobytes(),name)
 def test_wool_shared_fibers_and_independent_params(self):
  white=bake('white_wool',self.src)
  black_src=self.src.copy(); black_src[:,:,:3]=12
  black=bake('black_wool',black_src)
  np.testing.assert_array_equal(white[:,:,:2],black[:,:,:2])
  self.assertGreater(np.std(white[:,:,:2]),0)
  self.assertGreater(family_profile('black_wool').rough,family_profile('white_wool').rough)
  self.assertNotEqual(white[:,:,3].tobytes(),black[:,:,3].tobytes())
  self.assertNotEqual(white[:,:,2].tobytes(),black[:,:,2].tobytes())
 def test_concrete_and_terracotta_share_family_geometry(self):
  for a,b in [('red_concrete','black_concrete'),('white_terracotta','black_terracotta')]:
   map_a,map_b=bake(a,self.src),bake(b,self.src)
   np.testing.assert_array_equal(map_a[:,:,:2],map_b[:,:,:2])
   self.assertFalse(np.array_equal(map_a[:,:,3],map_b[:,:,3]))
 def test_bad_shape_and_alpha(self):
  with self.assertRaises(ValueError): bake('red_concrete',self.src[:8])
  self.src[0,0,3]=0
  with self.assertRaises(ValueError): bake('red_concrete',self.src)

if __name__=='__main__': unittest.main()
