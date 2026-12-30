import hashlib
from io import BytesIO
import json
from pathlib import Path
import unittest
import zipfile
import numpy as np
from PIL import Image
from pbr_potent_sulfur import bake, NAMES

ROOT = Path(__file__).resolve().parents[1]
SOURCE='assets/minecraft/textures/block/potent_sulfur.png'
SHA='e626abe862c4aa27cb706484cbf25edb5776460e60e00791d515b93856e4772e'

class PotentSulfurTest(unittest.TestCase):
    def test_actual_native_state_and_candidates(self):
        for version in ('26.2','26.3','26.4.1'):
            with self.subTest(version=version), zipfile.ZipFile(ROOT/'input'/f'client-{version}.jar') as z:
                src=np.asarray(Image.open(BytesIO(z.read(SOURCE))).convert('RGBA'))
                self.assertEqual(hashlib.sha256(src.tobytes()).hexdigest(),SHA)
                self.assertNotIn(SOURCE+'.mcmeta',z.namelist())
                model=json.loads(z.read('assets/minecraft/models/block/potent_sulfur.json'))
                self.assertEqual(model,{'parent':'minecraft:block/cube_all','textures':{'all':'minecraft:block/potent_sulfur'}})
                states=json.loads(z.read('assets/minecraft/blockstates/potent_sulfur.json'))
                self.assertEqual(states,{'variants':{'':{'model':'minecraft:block/potent_sulfur'}}})
                self.assertEqual(src.shape,(16,16,4));self.assertTrue(np.all(src[...,3]==255))
                out=bake(NAMES[0],src)
                self.assertEqual(out.shape,(64,64,6));self.assertEqual(out.dtype,np.uint8)
                self.assertTrue(np.all(out[...,4]==0))
                self.assertGreater(len(np.unique(out[...,3])),1)
                self.assertGreaterEqual(int(out[...,3].min()),125)
                self.assertGreaterEqual(int(out[...,5].min()),240)
                self.assertTrue(np.array_equal(out,bake(NAMES[0],src)))
                corrupted=src.copy();corrupted[0,0,3]=0
                with self.assertRaises(ValueError):bake(NAMES[0],corrupted)
