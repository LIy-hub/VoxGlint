"""DYN1 native-size and atlas face-use contracts, no in-game acceptance."""
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from io import BytesIO
from zipfile import ZipFile

import numpy as np
from PIL import Image

import pbr_dynamic_wood as wood
from pbr_native import decode_native

ROOT=Path(__file__).resolve().parents[1]
CLIENT=ROOT/"input/client-26.3.jar"

def source(z,name):
    return np.array(Image.open(BytesIO(z.read(
        f"assets/minecraft/textures/block/{name}.png"))).convert("RGBA"))

class NativeWoodTest(unittest.TestCase):
    def test_scope(self):
        self.assertEqual(len(wood.NAMES),45)
        self.assertEqual(len(set(wood.NAMES)),45)
        self.assertTrue(set(wood.PARTICLE_ONLY).isdisjoint(wood.NAMES))
        self.assertNotIn("piston_top",wood.NAMES)
        self.assertNotIn("piston_top_sticky",wood.NAMES)
    def test_alpha_neutral_and_island(self):
        src=np.full((32,32,4),[160,120,70,255],np.uint8)
        src[:,16:,:3]=[250,230,110]
        src[15,:,3]=0
        uv=[(0,0,8,16),(8,0,16,16)]
        a=wood.bake("oak_sign",src,uv)
        self.assertTrue(np.all(a[60:64]==wood.NEUTRAL))
        self.assertTrue(np.all(a[:,63,0][wood._up(src[...,3]==255)[:,63]]==128))
        self.assertTrue(np.all(a[:,64,0][wood._up(src[...,3]==255)[:,64]]==128))
        src[15,:,:3]=255
        np.testing.assert_array_equal(a,wood.bake("oak_sign",src,uv))
    @unittest.skipUnless(CLIENT.exists(),"verified client unavailable")
    def test_native_assets_entrypoint(self):
        with TemporaryDirectory() as t:
            out=Path(t)/"maps.dyn"
            self.assertEqual(wood.candidate(CLIENT,out),45)
            records=decode_native(out.read_bytes())
            proof=json.loads(out.with_suffix(".dyn.json").read_text())
            self.assertEqual({e.name for e in records},{"block/"+n for n in wood.NAMES})
            self.assertEqual(set(proof["particle_only"]),set(wood.PARTICLE_ONLY))
            rng=np.random.default_rng(196)
            with ZipFile(CLIENT) as z:
                rect,refs=wood.model_faces(z,(*wood.NAMES,*wood.PARTICLE_ONLY))
                self.assertTrue(all(refs[n] for n in wood.NAMES))
                self.assertTrue(all(not refs[n] for n in wood.PARTICLE_ONLY))
                for e in records:
                    n=e.name.removeprefix("block/")
                    with self.subTest(name=n):
                        src=source(z,n);h,w=src.shape[:2]
                        self.assertEqual((e.width,e.height,e.aux_width,e.aux_height),(w,h,w*4,h*4))
                        self.assertEqual(len(e.maps),w*h*16*6)
                        a=wood.bake(n,src,rect[n])
                        np.testing.assert_array_equal(np.frombuffer(e.maps,np.uint8).reshape(a.shape),a)
                        visible=wood._up(src[...,3]==255)
                        self.assertTrue(np.all(a[~visible]==wood.NEUTRAL))
                        src[src[...,3]==0]=0
                        self.assertEqual(e.fingerprint,hashlib.sha256(src.tobytes()).digest())
                        hidden=src[...,3]==0
                        src[hidden,:3]=rng.integers(0,256,(hidden.sum(),3),dtype=np.uint8)
                        np.testing.assert_array_equal(a,wood.bake(n,src,rect[n]))
                        self.assertLessEqual(np.sum((2*a[...,:2].astype(float)/255-1)**2,axis=-1).max(),1.01)
                        self.assertGreaterEqual(a[visible,3].min(),20)
                        self.assertGreaterEqual(a[...,5].min(),220)
                        if n.endswith("_hanging_sign"):
                            self.assertGreater(a[...,4].max(),200)
                            yy,xx=np.indices(a.shape[:2])
                            self.assertTrue(np.all(a[...,4][~((yy<56)&(xx>=80))]==0))
                        else:self.assertFalse(np.any(a[...,4]))
                        # Adjacent but separately unwrapped face islands never
                        # receive a normal derivative toward each other.
                        islands=wood.island_map(w,h,rect[n])
                        for oy,ox,channel,where in ((0,1,0,0),(0,-1,0,3),(1,0,1,0),(-1,0,1,3)):
                            boundary=(src[...,3]==255)&((islands!=wood._shift(islands,oy,ox))|~wood._shift(src[...,3]==255,oy,ox))
                            Y,X=np.indices(a.shape[:2])
                            shoulder=(X if channel==0 else Y)%4==where
                            self.assertTrue(np.all(a[...,channel][wood._up(boundary)&shoulder]==128))

if __name__=="__main__":unittest.main()
