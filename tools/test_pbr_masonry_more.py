import io
import json
import unittest
from pathlib import Path
from zipfile import ZipFile
import numpy as np
from PIL import Image
from pbr_masonry_more import NAMES,GRAVEL,SAND,STONE,FURNACE,POM_NAMES,bake
ROOT=Path(__file__).resolve().parents[1]

class MoreMasonryTest(unittest.TestCase):
    def test_sources_model_and_determinism(self):
        client=ROOT/'input/client-26.3.jar'
        if not client.exists(): self.skipTest("client missing")
        self.assertEqual(len(NAMES), len(set(NAMES)))
        self.assertEqual(POM_NAMES,())
        with ZipFile(client) as z:
            files=set(z.namelist())
            maps={}
            for n in NAMES:
                with self.subTest(n=n):
                    path=f'assets/minecraft/textures/block/{n}.png'
                    self.assertIn(path,files)
                    self.assertNotIn(path+'.mcmeta',files)
                    with Image.open(io.BytesIO(z.read(path))) as im: src=np.asarray(im.convert('RGBA'))
                    out=bake(n,src);maps[n]=(src,out)
                    self.assertEqual(out.shape,(64,64,6));self.assertEqual(out.dtype,np.uint8)
                    np.testing.assert_array_equal(out,bake(n,src))
                    span=np.ptp(out.reshape(-1,6).astype(int),axis=0)
                    self.assertGreaterEqual(span[:2].max(),5)
                    self.assertGreaterEqual(span[3],3)
                    self.assertEqual(out[...,4].max(),0)
                    self.assertGreaterEqual(out[...,5].min(),199)
                    model='furnace' if n in FURNACE else n if n not in STONE else n.removesuffix('_bottom')
                    data=json.loads(z.read(f'assets/minecraft/models/block/{model}.json'))
                    self.assertTrue(set(data['textures'].values()) & {f'block/{n}',f'minecraft:block/{n}'})
                    with self.assertRaises(ValueError): bake(n,src,return_height=True)
            # Exact unchanged cells preserve roughness and pore across stages.
            for group in (GRAVEL,SAND):
                start,first=maps[group[0]]
                for n in group[1:]:
                    now,other=maps[n]
                    same=np.all(start==now,axis=-1).repeat(4,0).repeat(4,1)
                    np.testing.assert_array_equal(first[same,2:4],other[same,2:4])
    def test_invalid(self):
        for n in NAMES:
            with self.assertRaises(ValueError): bake(n,np.zeros((16,16,4),dtype=np.uint8))
        bad=np.zeros((16,16,4),dtype=np.uint8);bad[...,3]=255
        with self.assertRaises(ValueError): bake('unknown',bad)

if __name__=='__main__': unittest.main()
