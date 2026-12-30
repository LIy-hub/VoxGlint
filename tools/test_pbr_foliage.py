"""Strict offline contracts for alpha-local foliage candidate baking."""
from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile
import hashlib
import json
import unittest

import numpy as np
from PIL import Image

import pbr_foliage as plant
from pbr_container import parse

ROOT=Path(__file__).resolve().parents[1]
CLIENT=ROOT/"input/client-26.3.jar"
INVENTORY=ROOT/"docs/pbr-inventory-26.3.json"

class FoliageTest(unittest.TestCase):
    def test_inventory(self):
        desired={s.split("/",1)[1] for s in json.loads(INVENTORY.read_text())["categories"]["foliage_plant"]}
        self.assertEqual(set(plant.NAMES),desired)
        self.assertEqual(len(desired),192)
    def test_invalid(self):
        p=np.full((16,16,4),255,np.uint8)
        with self.assertRaises(ValueError):plant.bake("made_up",p)
        with self.assertRaises(ValueError):plant.bake("poppy",p[:8])
        p[0,0,3]=128
        with self.assertRaises(ValueError):plant.bake("poppy",p)
        p[:,:,3]=0
        with self.assertRaises(ValueError):plant.bake("poppy",p)
    def test_silhouette_and_no_wrap(self):
        # Isolated pixels on opposite borders must not bridge a UV seam.
        p=np.zeros((16,16,4),np.uint8)
        for y,x in [(0,0),(0,15),(15,0),(15,15),(6,6),(6,8)]:
            p[y,x]=[20,90,25,255] if x%2 else [120,170,100,255]
        a=plant.bake("poppy",p)
        visible=plant.up(p[...,3]==255)
        self.assertTrue(np.all(a[~visible]==plant.NEUTRAL))
        self.assertTrue(np.all(a[visible,:2]==128))
        self.assertTrue(np.all(a[visible,5]==255))
        # No invented silhouette groove even for two differently sized opaque
        # flat color islands. Color outside alpha has no effect.
        p[:]=0;p[2:5,2:5]=[40,120,70,255];p[9:13,9:14]=[40,120,70,255]
        a=plant.bake("acacia_leaves",p);mask=plant.up(p[...,3]==255)
        self.assertTrue(np.all(a[~mask]==plant.NEUTRAL))
        self.assertLessEqual(np.abs(a[mask,:2].astype(int)-128).max(),2)
        self.assertTrue(np.all(a[mask,5]==255))
    @unittest.skipUnless(CLIENT.exists(),"verified local client not available")
    def test_all_real_sources(self):
        rng=np.random.default_rng(813)
        with ZipFile(CLIENT) as jar:
            files=set(jar.namelist())
            for n in plant.NAMES:
                with self.subTest(name=n):
                    key=f"assets/minecraft/textures/block/{n}.png"
                    p=np.array(Image.open(BytesIO(jar.read(key))).convert("RGBA"))
                    if key+".mcmeta" in files:self.assertNotIn("animation",json.loads(jar.read(key+".mcmeta")))
                    before=p.copy();a=plant.bake(n,p)
                    self.assertEqual(a.shape,(64,64,6));self.assertEqual(a.dtype,np.uint8)
                    np.testing.assert_array_equal(a,plant.bake(n,p))
                    np.testing.assert_array_equal(p,before)
                    mask=plant.up(p[...,3]==255)
                    self.assertTrue(np.all(a[~mask]==plant.NEUTRAL))
                    self.assertTrue(np.all(a[...,4]==0))
                    self.assertGreaterEqual(a[mask,3].min(),8)
                    self.assertGreaterEqual(a[mask,5].min(),220)
                    xy=a[...,0:2].astype(float)*2/255-1
                    self.assertLessEqual(np.sum(xy**2,-1).max(),1.01)
                    hidden=p[...,3]==0
                    p[hidden,:3]=rng.integers(0,256,(hidden.sum(),3),dtype=np.uint8)
                    np.testing.assert_array_equal(a,plant.bake(n,p))
                    # Pixel-local slopes toward transparent cells do not cross alpha.
                    # On non-corner shoulder samples, only microdetail could
                    # contribute but it is disabled on the entire boundary cell.
                    op=p[...,3]==255
                    for dy,dx,channel,where in ((0,1,0,0),(0,-1,0,3),(1,0,1,0),(-1,0,1,3)):
                        boundary=op&~plant._neighbor(op,dy,dx)
                        lattice=plant.up(boundary)
                        yy,xx=np.indices((64,64))
                        shoulder=(xx if dy==0 else yy)%4==where
                        self.assertTrue(np.all(a[...,channel][lattice&shoulder]==128))
    @unittest.skipUnless(CLIENT.exists(),"verified local client not available")
    def test_candidate_entrypoint(self):
        with TemporaryDirectory() as t:
            out=Path(t)/"foliage.pbr"
            self.assertEqual(plant.candidate(CLIENT,out,INVENTORY),192)
            records=parse(out.read_bytes())
            self.assertEqual(set(records),set(plant.NAMES))
            meta=json.loads(out.with_suffix(".pbr.json").read_text())
            self.assertEqual(len(meta["records"]),192)
            self.assertEqual(sum(r["binary_alpha"] for r in meta["records"]),185)
            self.assertEqual(sum(bool(r["texture_metadata"]) for r in meta["records"]),39)
            with ZipFile(CLIENT) as jar:
                for n,(fp,payload,_) in records.items():
                    p=np.array(Image.open(BytesIO(jar.read(f"assets/minecraft/textures/block/{n}.png"))).convert("RGBA"))
                    p[p[...,3]==0]=0
                    self.assertEqual(fp,hashlib.sha256(p.tobytes()).digest())
                    self.assertEqual(payload,plant.bake(n,p).tobytes())
if __name__=="__main__":unittest.main()
