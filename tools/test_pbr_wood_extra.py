"""Offline structural checks; no UE or gameplay fidelity claims."""
from io import BytesIO
from pathlib import Path
import unittest
from zipfile import ZipFile

import numpy as np
from PIL import Image

import bake_vanilla_pbr as baker
import pbr_wood_extra as wood


def source(jar, name):
    path=f"assets/minecraft/textures/block/{name}.png"
    return np.asarray(Image.open(BytesIO(jar.read(path))).convert("RGBA"))


class WoodExtraTest(unittest.TestCase):
    def test_scope_and_bad_inputs(self):
        self.assertEqual(len(set(wood.NAMES)),13)
        src=np.full((16,16,4),255,np.uint8)
        with self.assertRaises(ValueError):
            wood.bake("oak_planks",src)
        with self.assertRaises(ValueError):
            wood.bake("bamboo_block",np.ones((80,16,4),np.uint8))
        src[0,0,3]=0
        with self.assertRaises(ValueError):
            wood.bake("bamboo_block",src)

    def test_bamboo_geometry(self):
        src=np.full((16,16,4),180,np.uint8)
        src[...,3]=255
        src[:,3::4,:3]=30
        height=wood.bake("bamboo_block",src,return_height=True)
        self.assertAlmostEqual(height[:,12:16].mean(),-.24)
        self.assertEqual(height[:,:12].max(),0)
        result=wood.bake("bamboo_block",src)
        # Planar columns also hold tangent y nearly neutral.
        self.assertLessEqual(abs(result[:,:,1].astype(int)-128).max(),5)
        self.assertLess(result[6,14,5],result[6,6,5])

    def test_mosaic_orientation(self):
        src=np.full((16,16,4),180,np.uint8)
        src[...,3]=255
        y,x=np.indices((16,16))
        vert=(x//8+y//8)%2==0
        seam=np.where(vert,x%4==3,y%4==3)
        src[seam,:3]=30
        h=wood.bake("bamboo_mosaic",src,return_height=True)
        self.assertTrue(np.all(h[seam.repeat(4,0).repeat(4,1)]==-.32))
        self.assertTrue(np.all(h[~seam.repeat(4,0).repeat(4,1)]==0))

    def test_local_client(self):
        paths=sorted((Path(__file__).resolve().parents[1]/"input").glob("client-*.jar"))
        if not paths:
            self.skipTest("local client not available")
        for path in paths:
            with ZipFile(path) as jar:
                inventory=set(jar.namelist())
                for name in wood.NAMES:
                    with self.subTest(client=path.name,name=name):
                        self.assertNotIn(f"assets/minecraft/textures/block/{name}.png.mcmeta",inventory)
                        src=source(jar,name)
                        a=wood.bake(name,src)
                        self.assertEqual(a.shape,(64,64,6))
                        self.assertEqual(a.dtype,np.uint8)
                        self.assertTrue(np.array_equal(a,wood.bake(name,src)))
                        self.assertTrue(np.all(a[...,4]==0))
                        self.assertGreaterEqual(a[...,5].min(),188)
                        self.assertGreaterEqual(a[...,3].min(),50)
                        h=wood.bake(name,src,return_height=True)
                        self.assertTrue(np.isfinite(h).all())
                        self.assertEqual(h.shape,(64,64))
                        self.assertTrue(np.array_equal(h,h.reshape(16,4,16,4).mean(axis=(1,3)).repeat(4,0).repeat(4,1)) or
                                        np.allclose(h,h.reshape(16,4,16,4).mean(axis=(1,3)).repeat(4,0).repeat(4,1)))
                        self.assertTrue(np.array_equal(a,baker.bake(name,src)))
                        xy=a[...,:2].astype(float)/255*2-1
                        self.assertLessEqual(np.sum(xy*xy,axis=-1).max(),1.01)
                        if name in ("bamboo_planks","bamboo_mosaic"):
                            np.testing.assert_array_equal(h,baker.bake(name,src,return_height=True))
                            self.assertEqual(set(np.unique(np.rint(-h*255).astype(np.uint8))),{0,82})



if __name__=="__main__":
    unittest.main()
