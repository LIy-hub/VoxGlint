"""Offline wood/craft material regressions; not an in-game acceptance test."""
from io import BytesIO
from pathlib import Path
from zipfile import ZipFile
import json
import unittest

import numpy as np
from PIL import Image

import pbr_wood_more as wood


CLIENT=Path(__file__).resolve().parents[1]/"input/client-26.3.jar"


def src(jar,name):
    return np.asarray(Image.open(BytesIO(jar.read(
        f"assets/minecraft/textures/block/{name}.png"))).convert("RGBA"))


class WoodMoreTest(unittest.TestCase):
    def test_invalid_source(self):
        p=np.full((16,16,4),255,np.uint8)
        self.assertEqual(len(set(wood.NAMES)),58)
        self.assertEqual(len(wood.OPAQUE_DOOR_NAMES),22)
        with self.assertRaises(ValueError): wood.bake("bamboo_stalk",p)
        with self.assertRaises(ValueError): wood.bake("bookshelf",p[:8])
        p[0,0,3]=0
        with self.assertRaises(ValueError): wood.bake("bookshelf",p)

    @unittest.skipUnless(CLIENT.exists(),"verified local 26.3 client unavailable")
    def test_client_coverage_and_materials(self):
        with ZipFile(CLIENT) as jar:
            files=set(jar.namelist())
            refs=set()
            for path in files:
                if path.startswith("assets/minecraft/models/block/") and path.endswith(".json"):
                    textures=json.loads(jar.read(path)).get("textures",{})
                    refs.update(v.removeprefix("minecraft:").removeprefix("block/")
                                for v in textures.values() if isinstance(v,str) and not v.startswith("#"))
            for name in wood.NAMES:
                with self.subTest(name=name):
                    self.assertIn(name,refs)
                    self.assertNotIn(f"assets/minecraft/textures/block/{name}.png.mcmeta",files)
                    pixels=src(jar,name)
                    orig=pixels.copy()
                    a=wood.bake(name,pixels)
                    self.assertEqual(a.shape,(64,64,6))
                    self.assertEqual(a.dtype,np.uint8)
                    np.testing.assert_array_equal(pixels,orig)
                    np.testing.assert_array_equal(a,wood.bake(name,pixels))
                    xy=a[...,:2].astype(float)*2/255-1
                    self.assertLessEqual(np.sum(xy**2,axis=-1).max(),1.01)
                    self.assertGreaterEqual(a[...,3].min(),25)
                    self.assertGreaterEqual(a[...,5].min(),185)
                    if name not in ("barrel_side","barrel_top","crafting_table_front","crafting_table_side"):
                        self.assertEqual(a[...,4].max(),0)
                    else:
                        self.assertGreater(a[...,4].max(),180)
                        self.assertLess(np.mean(a[...,4]>0),.3)

    @unittest.skipUnless(CLIENT.exists(),"local 26.3 client unavailable")
    def test_spatial_semantics(self):
        with ZipFile(CLIENT) as jar:
            p=src(jar,"barrel_side")
            a=wood.bake("barrel_side",p)
            y=np.indices((64,64))[0]//4
            self.assertFalse(np.any(a[...,4][~np.isin(y,[3,4,11,12])]))
            a=wood.bake("beehive_front_honey",src(jar,"beehive_front_honey"))
            r,g,b=src(jar,"beehive_front_honey")[...,:3].transpose(2,0,1)
            honey=((r>215)&(g>100)&(b<65)).repeat(4,0).repeat(4,1)
            self.assertGreater(honey.sum(),0)
            self.assertLessEqual(a[...,3][honey].max(),35)
            self.assertGreater(a[...,3][~honey].min(),70)
            a=wood.bake("jukebox_top",src(jar,"jukebox_top"))
            self.assertLess(a[16:48,28:36,5].mean(),a[16:48,8:16,5].mean())
            a=wood.bake("muddy_mangrove_roots_side",src(jar,"muddy_mangrove_roots_side"))
            self.assertGreater(a[...,3].max(),200)
            self.assertGreater(a[...,2].max(),200)


if __name__=="__main__":
    unittest.main()
