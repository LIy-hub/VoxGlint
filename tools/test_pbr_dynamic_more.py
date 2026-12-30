"""Tests for static-state family coherence and independent native container."""
import hashlib, unittest
from dataclasses import replace
from pathlib import Path
from zipfile import ZipFile
import numpy as np
import pbr_dynamic_more as d
from pbr_native import NativeRecord,encode_native,decode_native

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
class DynamicMore(unittest.TestCase):
    def test_family_counts(self):
        self.assertEqual((len(d.GHAST),len(d.HEART),len(d.TOPS),len(d.TABLE),len(d.PORTAL),len(d.NATIVE_NAMES)),(24,6,2,2,3,4))
        self.assertEqual(len(d.NAMES),len(set(d.NAMES)))
    def test_ghost_hydration_material_only(self):
        src=np.full((16,16,4),255,np.uint8)
        a=d.bake('dried_ghast_hydration_0_north',src);b=d.bake('dried_ghast_hydration_3_north',src)
        np.testing.assert_array_equal(a[:,:,:2],b[:,:,:2]);self.assertGreater(a[:,:,3].mean(),b[:,:,3].mean());self.assertGreater(a[:,:,2].mean(),b[:,:,2].mean())
    def test_heart_reuses_state_geometry(self):
        src=np.full((16,16,4),255,np.uint8);base=src.copy();base[:,:,:3]=(90,65,50);awake=src.copy();awake[:,:,:3]=(222,130,55)
        with self.assertRaises(ValueError):d.bake('creaking_heart_awake',awake)
        np.testing.assert_array_equal(d.bake('creaking_heart',base,base_src=base),d.bake('creaking_heart_awake',awake,base_src=base))
    def test_hidden_rgb_no_impact(self):
        a=np.full((16,16,4),255,np.uint8);a[0:4,:,3]=0;b=a.copy();b[:4,:,:3]=0
        for name in ('enchanting_table_side','end_portal_frame_eye','end_portal_frame_side'):
            x=d.bake(name,a);y=d.bake(name,b);np.testing.assert_array_equal(x,y);self.assertTrue((x[:16]==d.NEUTRAL).all())
    def test_native_mixed_format_and_rejections(self):
        a=NativeRecord('block/a',b'a'*32,32,32,128,128,bytes(128*128*6));b=NativeRecord('entity/sub/b',b'b'*32,64,32,256,128,bytes(256*128*6));data=encode_native([a,b]);self.assertEqual(decode_native(data),[a,b])
        for bad in (data[:-1],data+b'a',b'VGP2'+data[4:],data[:4]+b'\0\0'+data[6:]):
            with self.assertRaises(ValueError):decode_native(bad)
        for bad in (replace(a,name='block/../a'),replace(a,aux_width=64),replace(a,maps=b'a'),replace(a,width=128)):
            with self.assertRaises(ValueError):encode_native([bad])
        with self.assertRaises(ValueError):encode_native([a,a])
    @unittest.skipUnless(CLIENT.is_file(),'local pinned client unavailable')
    def test_actual_client(self):
        with ZipFile(CLIENT) as z:
            for n in d.NAMES:
                src=d._read(z,n);v=src[:,:,3].repeat(4,0).repeat(4,1)>0;a=d.bake_from_client(z,n);sp=np.ptp(a[v],axis=0)
                self.assertEqual(a.shape,(64,64,6));self.assertTrue((a[~v]==d.NEUTRAL).all());self.assertGreaterEqual(max(sp[:2]),5,n);self.assertGreater(sp[3],0,n)
            records=d.native_from_client(z);self.assertEqual(decode_native(encode_native(records)),records)
            for e in records:
                src=d._read(z,e.name.removeprefix('block/'));a=np.frombuffer(e.maps,dtype=np.uint8).reshape(128,128,6)
                self.assertEqual(src.shape,(32,32,4));self.assertEqual(e.fingerprint,hashlib.sha256(src.tobytes()).digest());sp=np.ptp(a,axis=(0,1));self.assertGreaterEqual(max(sp[:2]),5);self.assertGreater(sp[3],0)
            # Exact base recipe shared across all real source states.
            for prefix in ('creaking_heart','creaking_heart_top'):
                a=d.bake_from_client(z,prefix)
                for state in ('awake','dormant'):np.testing.assert_array_equal(a,d.bake_from_client(z,prefix+'_'+state))

if __name__=='__main__':unittest.main()
