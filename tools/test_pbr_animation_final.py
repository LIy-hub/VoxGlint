"""VGF1 final independent delta; actual official-source coherence tests."""
import hashlib,unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
from PIL import Image
import numpy as np
from pbr_stateful import NEUTRAL
from pbr_animation import encode,decode,NAMES as INITIAL
from pbr_animation_more import NAMES as DELTA
from pbr_animation_final import NAMES,SCULK,TENDRILS,load_entry,bake_maps
CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
EXPECTED={'sculk':(4,20,True),'sculk_catalyst_side_bloom':(8,1,False),'sculk_catalyst_top_bloom':(8,1,False),'sculk_sensor_tendril_active':(16,1,False),'sculk_sensor_tendril_inactive':(16,2,False),'sculk_shrieker_can_summon_inner_top':(10,3,True),'sculk_shrieker_inner_top':(10,6,True),'sculk_vein':(4,20,True),'respawn_anchor_top':(32,1,False),'stonecutter_saw':(3,1,False)}
class FinalAnimation(unittest.TestCase):
    def test_no_overlaps(self):
        self.assertEqual(len(NAMES),10);self.assertEqual(len(SCULK),8);self.assertFalse(set(NAMES)&(set(INITIAL)|set(DELTA)))
    def test_invalid_alpha(self):
        src=np.full((32,16,4),255,np.uint8);src[0,0,3]=128
        with self.assertRaises(ValueError):bake_maps(TENDRILS[0],src)
        src[0,0,3]=0
        with self.assertRaises(ValueError):bake_maps('sculk_vein',src)
    def test_hidden_rgb(self):
        src=np.full((32,16,4),255,np.uint8);src[:,:4,3]=0;b=src.copy();b[src[:,:,3]==0,:3]=0
        for name in (*TENDRILS,'stonecutter_saw','sculk_vein'):
            self.assertEqual(bake_maps(name,src),bake_maps(name,b),name)
    @unittest.skipUnless(CLIENT.is_file(),'pinned local client unavailable')
    def test_actual_source_and_states(self):
        with ZipFile(CLIENT) as z:
            entries=[load_entry(z,n) for n in NAMES];self.assertEqual(decode(encode(entries)),entries)
            allmaps={}
            for e in entries:
                path=f'assets/minecraft/textures/block/{e.name}.png';src=np.array(Image.open(BytesIO(z.read(path))).convert('RGBA'));self.assertEqual(e.sheet_sha,hashlib.sha256(src.tobytes()).digest());self.assertEqual(e.meta_sha,hashlib.sha256(z.read(path+'.mcmeta')).digest())
                count,ticks,interp=EXPECTED[e.name];self.assertEqual((e.count,e.sequence,e.interpolate),(count,tuple((i,ticks) for i in range(count)),interp))
                maps=np.frombuffer(e.maps,dtype=np.uint8).reshape(count,64,64,6);mask=(src[:,:,3]==255).reshape(count,16,16).repeat(4,1).repeat(4,2);allmaps[e.name]=maps
                self.assertTrue(np.all(maps[~mask]==NEUTRAL),e.name)
                for i in range(count):
                    span=np.ptp(maps[i][mask[i]],axis=0);self.assertGreaterEqual(max(span[:2]),5,(e.name,i,span));self.assertGreater(span[3],0,(e.name,i,span))
                if e.name in (*TENDRILS,'stonecutter_saw'):self.assertTrue(np.any(maps!=maps[0]),e.name)
                else:self.assertTrue(np.all(maps==maps[0]),e.name)
            np.testing.assert_array_equal(allmaps[TENDRILS[0]],allmaps[TENDRILS[1]])
            np.testing.assert_array_equal(allmaps['sculk_shrieker_inner_top'],allmaps['sculk_shrieker_can_summon_inner_top'])
            self.assertTrue(np.all(allmaps['respawn_anchor_top'][:,8:56,8:56]==NEUTRAL))
if __name__=='__main__':unittest.main()
