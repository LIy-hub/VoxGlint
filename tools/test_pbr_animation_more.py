"""VGF1 animation-delta evidence; actual pinned client when available."""
import hashlib,json,unittest
from pathlib import Path
from io import BytesIO
from zipfile import ZipFile
from PIL import Image
import numpy as np
from pbr_animation import decode,encode,NAMES as PREVIOUS
from pbr_animation_more import NAMES,COMMAND,LANTERNS,FOLIAGE,load_entry,bake_maps
from pbr_stateful import NEUTRAL
CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
class AnimationMore(unittest.TestCase):
    def test_distinct_scope(self):
        self.assertEqual(len(NAMES),28);self.assertEqual(len(set(NAMES)),28);self.assertFalse(set(NAMES)&set(PREVIOUS));self.assertEqual(len(COMMAND),12);self.assertEqual(len(LANTERNS),6)
    def test_wrong_alpha(self):
        src=np.full((32,16,4),255,dtype=np.uint8);src[1,1,3]=128
        with self.assertRaises(ValueError):bake_maps('kelp',src)
        src[1,1,3]=0
        with self.assertRaises(ValueError):bake_maps('lantern',src)
    def test_hidden_rgb_and_moving_masks(self):
        src=np.full((32,16,4),255,dtype=np.uint8);src[0:16,:8,3]=0;src[16:,:4,3]=0
        b=src.copy();b[src[:,:,3]==0,:3]=0
        a=np.frombuffer(bake_maps('kelp',src),dtype=np.uint8).reshape(2,64,64,6)
        np.testing.assert_array_equal(a,np.frombuffer(bake_maps('kelp',b),dtype=np.uint8).reshape(a.shape))
        visible=(src[:,:,3]>0).reshape(2,16,16).repeat(4,1).repeat(4,2);self.assertTrue(np.all(a[~visible]==NEUTRAL))
    @unittest.skipUnless(CLIENT.is_file(),'local pinned client unavailable')
    def test_actual_source_state_and_metadata(self):
        expected={'sea_lantern':(5,5,False),'campfire_log_lit':(4,20,True),'soul_campfire_log_lit':(4,20,True),'blast_furnace_front_on':(2,10,True),'smoker_front_on':(3,4,False),'kelp':(20,2,False),'kelp_plant':(20,2,False),'seagrass':(18,2,False),'tall_seagrass_bottom':(19,2,False),'tall_seagrass_top':(19,2,False)}
        expected.update({n:(4,10,True) for n in COMMAND});expected.update({n:(3,8,False) for n in LANTERNS})
        with ZipFile(CLIENT) as z:
            entries=[load_entry(z,n) for n in NAMES];self.assertEqual(decode(encode(entries)),entries)
            for e in entries:
                p=f'assets/minecraft/textures/block/{e.name}.png';src=np.array(Image.open(BytesIO(z.read(p))).convert('RGBA'));self.assertEqual(e.sheet_sha,hashlib.sha256(src.tobytes()).digest());self.assertEqual(e.meta_sha,hashlib.sha256(z.read(p+'.mcmeta')).digest())
                count,ticks,interp=expected[e.name];self.assertEqual((e.count,e.sequence,e.interpolate),(count,tuple((i,ticks) for i in range(count)),interp))
                a=np.frombuffer(e.maps,dtype=np.uint8).reshape(count,64,64,6);m=(src[:,:,3]>0).reshape(count,16,16).repeat(4,1).repeat(4,2)
                self.assertTrue(np.all(a[~m]==NEUTRAL),e.name)
                for f in range(count):
                    span=np.ptp(a[f][m[f]],axis=0);self.assertGreaterEqual(max(span[:2]),5,(e.name,f,span));self.assertGreater(span[3],0,(e.name,f))
                if e.name not in FOLIAGE:self.assertTrue(np.all(a==a[0]),e.name)
                else:self.assertTrue(np.any(m!=m[0]),e.name);self.assertTrue(np.any(a!=a[0]),e.name)
if __name__=='__main__':unittest.main()
