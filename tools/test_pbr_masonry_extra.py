import io
import unittest
from pathlib import Path
from zipfile import ZipFile
import numpy as np
from PIL import Image

from pbr_masonry_extra import NAMES, GLAZED, POM_NAMES, bake
from bake_vanilla_pbr import BASE_NAMES, FAMILIES

ROOT=Path(__file__).resolve().parents[1]

class ExtraMasonryTest(unittest.TestCase):
    def test_inventory_unique(self):
        self.assertEqual(len(NAMES), len(set(NAMES)))
        original=set(BASE_NAMES)
        for names,baker in FAMILIES:
            if baker is not bake:
                original.update(names)
        self.assertFalse(set(NAMES)&original)
        self.assertTrue(set(POM_NAMES)<=set(NAMES))

    def test_all_real_sources(self):
        client=ROOT/"input/client-26.3.jar"
        if not client.exists(): self.skipTest("Local client absent")
        with ZipFile(client) as jar:
            files=set(jar.namelist())
            for n in NAMES:
                path=f"assets/minecraft/textures/block/{n}.png"
                self.assertIn(path,files,n)
                self.assertNotIn(path+".mcmeta",files,n)
                with Image.open(io.BytesIO(jar.read(path))) as im:
                    src=np.asarray(im.convert("RGBA"))
                with self.subTest(n=n):
                    out=bake(n,src)
                    self.assertEqual(out.shape,(64,64,6))
                    self.assertEqual(out.dtype,np.uint8)
                    np.testing.assert_array_equal(out,bake(n,src))
                    self.assertEqual(int(out[:,:,4].max()),0)
                    self.assertGreaterEqual(int(out[:,:,5].min()),170)
                    span=np.ptp(out.reshape(-1,6).astype(int),axis=0)
                    self.assertGreaterEqual(int(span[3]), 3, "collapsed linear roughness")
                    if n in GLAZED:
                        # Pigment is not relief. The intentionally flat glaze
                        # has minimal normal variation (1..2 code steps),
                        # varying gloss and entirely unoccluded surface.
                        self.assertGreaterEqual(int(span[:2].max()),1)
                        self.assertLessEqual(int(span[:2].max()),2)
                        self.assertLessEqual(int(np.abs(out[:,:,:2].astype(int)-128).max()),1)
                        self.assertTrue(np.all(out[:,:,5]==255))
                    else:
                        self.assertGreaterEqual(int(span[:2].max()),5)
                    if n in POM_NAMES:
                        h=bake(n,src,return_height=True)
                        self.assertEqual(h.shape,(64,64))
                        np.testing.assert_array_equal(h,h[::4,::4].repeat(4,0).repeat(4,1))
                        self.assertGreater(float(np.ptp(h)),.1)
                        self.assertLessEqual(float(h.max()), .34 if n.endswith("_bricks") and n in ("cinnabar_bricks","sulfur_bricks","resin_bricks") else 0.)
                        # Main relief gradients must have the exact same
                        # signs/axes as the encoded RGB tangent-normal input.
                        normal=out[...,:2].astype(float)/127.5-1
                        for component,axis in enumerate((1,0)):
                            field=np.roll(h,1,axis)-np.roll(h,-1,axis)
                            edge=np.abs(field)>.03
                            self.assertTrue(np.any(edge),n)
                            self.assertTrue(np.all(normal[...,component][edge]*field[edge]>0),n)
                        # AO reflects the same recessed-side structural
                        # mask, with no lumen or unrelated pigment input.
                        cavity=np.maximum(0,np.maximum.reduce([np.roll(h,d,a)-h for a in (0,1) for d in (-1,1)]))
                        expected=np.rint(255*np.maximum(.67,1-.9*cavity)).astype(np.uint8)
                        np.testing.assert_array_equal(out[...,5],expected)

    def test_nonopaque_rejected(self):
        src=np.zeros((16,16,4),dtype=np.uint8)
        for n in NAMES:
            with self.assertRaises(ValueError): bake(n,src)
        src[:,:,3]=255
        with self.assertRaises(ValueError): bake(GLAZED[0],src,return_height=True)
        with self.assertRaises(ValueError): bake("unknown",src)

if __name__=="__main__": unittest.main()
