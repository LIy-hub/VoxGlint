"""Atlas and material contracts for the final bounded static/native subset."""
import unittest
from pathlib import Path
from zipfile import ZipFile
from hashlib import sha256
from io import BytesIO
from PIL import Image
import numpy as np
from pbr_special_final import NAMES,bake
from pbr_native_final import NATIVE_NAMES,EXCLUSIONS,bake as native,build
from pbr_native import decode_native
from pbr_cutout import NEUTRAL
from report_pbr_inventory import atlas_members,model_refs

CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
def load(z,n):return np.array(Image.open(BytesIO(z.read('assets/minecraft/textures/'+n+'.png'))).convert('RGBA'))

class FinalCandidates(unittest.TestCase):
    @unittest.skipUnless(CLIENT.exists(),'official client missing')
    def test_static(self):
        with ZipFile(CLIENT) as z:
            files=set(z.namelist());atlas,_=atlas_members(z,files)
            refs,_,forced,_=model_refs(z,files)
            for n in NAMES:
                k='block/'+n;a=load(z,k);o=bake(n,a)
                self.assertIn(k,atlas);self.assertTrue(refs[k])
                self.assertNotIn(k,forced)
                self.assertNotIn('assets/minecraft/textures/'+k+'.png.mcmeta',files)
                self.assertEqual(o.shape,(64,64,6));self.assertEqual(o.dtype,np.uint8)
                self.assertFalse(np.any(o[:,:,4]))
                self.assertTrue(np.array_equal(o,bake(n,a)))
                mask=(a[:,:,3]>0).repeat(4,0).repeat(4,1)
                self.assertTrue(np.all(o[~mask]==NEUTRAL))
                xy=o[:,:,:2].astype(float)/127.5-1
                self.assertLessEqual(np.sum(xy**2,2).max(),1.01)

    @unittest.skipUnless(CLIENT.exists(),'official client missing')
    def test_native_container_and_fingerprints(self):
        records=decode_native(build(CLIENT))
        self.assertEqual(len(records),6)
        with ZipFile(CLIENT) as z:
            files=set(z.namelist());atlas,_=atlas_members(z,files)
            for r in records:
                self.assertIn(r.name,atlas);self.assertIn(r.name,NATIVE_NAMES)
                self.assertEqual((r.width,r.height),NATIVE_NAMES[r.name])
                a=load(z,r.name);a[a[:,:,3]==0]=0
                self.assertEqual(r.fingerprint,sha256(a.tobytes()).digest())
                o=np.frombuffer(r.maps,np.uint8).reshape(4*r.height,4*r.width,6)
                self.assertTrue(np.array_equal(o,native(r.name,a)))
                mask=(a[:,:,3]>0).repeat(4,0).repeat(4,1)
                self.assertTrue(np.all(o[~mask]==NEUTRAL))
                xy=o[:,:,:2].astype(float)/127.5-1
                self.assertLessEqual(np.sum(xy**2,2).max(),1.01)
                if '/bell/' in r.name:
                    self.assertTrue(np.all(o[:,:,4][mask]==255))
                else:self.assertFalse(np.any(o[:,:,4]))
                # Hidden RGB changes must never alter aux maps.
                hidden=a.copy();hidden[hidden[:,:,3]==0,:3]=255
                self.assertTrue(np.array_equal(o,native(r.name,hidden)))

    @unittest.skipUnless(CLIENT.exists(),'official client missing')
    def test_eye_and_book(self):
        with ZipFile(CLIENT) as z:
            a,b=(load(z,'entity/conduit/'+n+'_eye') for n in ('closed','open'))
            self.assertTrue(np.array_equal(a[:,:,3],b[:,:,3]))
            self.assertFalse(np.array_equal(a,b))
            self.assertTrue(np.array_equal(native('entity/conduit/closed_eye',a),native('entity/conduit/open_eye',b)))
            name='entity/enchantment/enchanting_table_book'
            a=load(z,name);o=native(name,a)
            blank=np.all(a[:,:,:3]==0,2).repeat(4,0).repeat(4,1)
            self.assertTrue(np.all(o[blank]==NEUTRAL))

    @unittest.skipUnless(CLIENT.exists(),'official client missing')
    def test_excluded_atlas_placeholders(self):
        with ZipFile(CLIENT) as z:
            files=set(z.namelist());atlas,_=atlas_members(z,files);refs,particles,_,_=model_refs(z,files)
            for n in ['block/bell_bottom','block/bell_side','block/bell_top','block/conduit']:
                self.assertIn(n,EXCLUSIONS);self.assertFalse(refs[n])
            self.assertTrue(particles['block/bell_bottom']);self.assertTrue(particles['block/conduit'])
            self.assertFalse(particles['block/bell_side']);self.assertFalse(particles['block/bell_top'])
            self.assertEqual(len([n for n in atlas if n.startswith('block/') and n.endswith('shulker_box')]),17)
            self.assertFalse(any(n.startswith('entity/shulker/') for n in atlas))
            for n in atlas:
                if n.startswith('block/') and n.endswith('shulker_box'):
                    self.assertTrue(particles[n]);self.assertFalse(refs[n])
if __name__=='__main__':unittest.main()
