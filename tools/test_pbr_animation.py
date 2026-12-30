"""Offline format/timing and substrate coherence regressions."""
from dataclasses import replace
import hashlib,json,struct,unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
import numpy as np
from PIL import Image
from pbr_animation import NAMES,TILE_BYTES,Entry,bake_maps,load_entry,parse_animation,encode,decode

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
class AnimationTests(unittest.TestCase):
    def test_explicit_order_duration(self):
        meta=b'{"animation":{"frametime":3,"interpolate":true,"frames":[1,{"index":0,"time":7},1]}}'
        self.assertEqual(parse_animation(meta,(32,16,4)),(2,((1,3),(0,7),(1,3)),True))
    def test_reject_wrong_metadata(self):
        bad=[b'{"animation":{"frames":[2]}}', b'{"animation":{"frametime":0}}', b'{"animation":{"frametime":true}}', b'{"animation":{"interpolate":1}}', b'{"animation":{"frames":[]}}', b'{"animation":{"width":8}}', b'{"animation":{"frames":[{"index":0,"time":65536}]}}',b'{"animation":{"frametime":1,"frametime":2}}']
        for meta in bad:
            with self.subTest(meta=meta):
                with self.assertRaises(ValueError):parse_animation(meta,(32,16,4))
    def record(self):return Entry('prismarine',b'a'*32,b'b'*32,16,32,2,((1,5),(0,10)),True,b'\0'*2*TILE_BYTES)
    def test_binary_contract(self):
        e=self.record();data=encode([e]);self.assertEqual(decode(data),[e])
        for corrupt in (data[:-1],data+b'0',b'VGP2'+data[4:],data[:4]+b'\x00\x00'+data[6:]):
            with self.assertRaises(ValueError):decode(corrupt)
        with self.assertRaises(ValueError):encode([e,e])
        with self.assertRaises(ValueError):encode([replace(e,sequence=((2,1),))])
        with self.assertRaises(ValueError):encode([replace(e,maps=b'')])
        # Tamper with first sequence's frame index in the encoded blob.
        offset=6+1+len(e.name)+64+9
        with self.assertRaises(ValueError):decode(data[:offset]+struct.pack('>H',99)+data[offset+2:])
    def test_alpha_rejected(self):
        a=np.full((32,16,4),255,np.uint8);a[0,0,3]=0
        with self.assertRaises(ValueError):bake_maps('prismarine',a)
    @unittest.skipUnless(CLIENT.is_file(),'actual pinned local client not available')
    def test_real_sources(self):
        with ZipFile(CLIENT) as z:
            entries=[load_entry(z,n) for n in NAMES]
            self.assertEqual(decode(encode(entries)),entries)
            for e in entries:
                p=f'assets/minecraft/textures/block/{e.name}.png';source=np.asarray(Image.open(BytesIO(z.read(p))).convert('RGBA'))
                self.assertEqual(e.sheet_sha,hashlib.sha256(source.tobytes()).digest());self.assertEqual(e.meta_sha,hashlib.sha256(z.read(p+'.mcmeta')).digest())
                self.assertTrue(e.interpolate);self.assertEqual(e.width,16)
                maps=np.frombuffer(e.maps,dtype=np.uint8).reshape(e.count,64,64,6)
                self.assertTrue(np.all(maps==maps[0]));self.assertFalse(maps[:,:,:,4].any())
                spans=np.ptp(maps[0],axis=(0,1));self.assertGreaterEqual(max(spans[:2]),5);self.assertGreater(spans[3],0)
            crimson,warped,prismarine=entries
            for e in (crimson,warped):self.assertEqual(e.sequence,tuple((i,10) for i in range(5)))
            self.assertEqual(prismarine.sequence,tuple((i,300) for i in (0,1,0,2,0,3,0,1,2,1,3,1,0,2,1,2,3,2,0,3,1,3)))

if __name__=='__main__':unittest.main()
