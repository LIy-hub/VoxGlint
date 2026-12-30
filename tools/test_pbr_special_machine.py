"""Static machine face and paired-state offline contracts."""
import unittest
from pathlib import Path
from zipfile import ZipFile
from io import BytesIO
from hashlib import sha256
import numpy as np
from PIL import Image
from pbr_special_machine import NAMES,COMPANIONS,ANCHOR,SCULK,VAULT,TRIAL,TORCHES,PLANTS,bake,bake_from_client
from pbr_cutout import NEUTRAL
from report_pbr_inventory import atlas_members,model_refs
CLIENT=Path(__file__).resolve().parents[1]/'input/client-26.3.jar'
def load(z,n):return np.array(Image.open(BytesIO(z.read(f'assets/minecraft/textures/block/{n}.png'))).convert('RGBA'))

class Machines(unittest.TestCase):
    def test_registration(self):
        from bake_vanilla_pbr import NAMES as ordinary
        self.assertEqual(len(NAMES),len(set(NAMES)))
        self.assertFalse(set(NAMES)&set(ordinary))
        self.assertEqual((len(VAULT),len(TRIAL),len(ANCHOR),len(SCULK),len(TORCHES),len(PLANTS)),(16,11,7,12,5,4))
        self.assertNotIn('respawn_anchor_top',NAMES)
        self.assertNotIn('open_eyeblossom_emissive',NAMES)

    def test_hardware_mask(self):
        src=np.zeros((16,16,4),np.uint8);src[:,:,:3]=(42,68,85);src[:,:,3]=255
        src[4:8,4:8,:3]=(255,193,149)
        src[8:12,8:12,:3]=(108,113,107)
        src[0,0,3]=0
        o=bake('vault_side_off',src)
        self.assertEqual(o[8,8,4],255)
        self.assertEqual(o[20,20,4],0)
        self.assertEqual(o[36,36,4],0)
        self.assertTrue(np.all(o[:4,:4]==NEUTRAL))

    @unittest.skipUnless(CLIENT.exists(),"official client unavailable")
    def test_source_contract(self):
        with ZipFile(CLIENT) as z:
            files=set(z.namelist());atlas,_=atlas_members(z,files)
            refs,_,forced,_=model_refs(z,files)
            for n in NAMES:
                with self.subTest(n=n):
                    k='block/'+n;p='assets/minecraft/textures/'+k+'.png'
                    self.assertIn(k,atlas);self.assertTrue(refs[k])
                    self.assertNotIn(k,forced);self.assertNotIn(p+'.mcmeta',files)
                    src=load(z,n);o=bake_from_client(z,n)
                    self.assertEqual(o.shape,(64,64,6));self.assertEqual(o.dtype,np.uint8)
                    self.assertTrue(np.array_equal(o,bake_from_client(z,n)))
                    a=src[:,:,3]==255;up=a.repeat(4,0).repeat(4,1)
                    self.assertTrue(np.all(o[~up]==NEUTRAL))
                    xy=o[:,:,:2].astype(float)/127.5-1
                    self.assertLessEqual(np.sum(xy**2,2).max(),1.01)
                    if n in ANCHOR or n in SCULK or n in TORCHES or n in PLANTS:
                        self.assertFalse(np.any(o[:,:,4]))

    @unittest.skipUnless(CLIENT.exists(),"official client unavailable")
    def test_state_coherence(self):
        with ZipFile(CLIENT) as z:
            for n,m in COMPANIONS.items():
                a,b=load(z,n),load(z,m)
                self.assertNotEqual(sha256(a.tobytes()).digest(),sha256(b.tobytes()).digest())
                self.assertTrue(np.array_equal(a[:,:,3],b[:,:,3]))
                self.assertTrue(np.array_equal(bake_from_client(z,n),bake_from_client(z,m)))
                bad=a.copy();bad[0,0,3]=255-bad[0,0,3]
                with self.assertRaises(ValueError):bake(n,bad,b)
            # Top ejecting opens a real visible aperture; do not collapse it
            # onto the closed top's intrinsic map.
            for a,b in (('vault_top','vault_top_ejecting'),('vault_top_ominous','vault_top_ejecting_ominous'),
                        ('trial_spawner_top_inactive','trial_spawner_top_ejecting_reward')):
                self.assertFalse(np.array_equal(bake_from_client(z,a),bake_from_client(z,b)))

    @unittest.skipUnless(CLIENT.exists(),"official client unavailable")
    def test_torch_native_shaft_and_cutouts(self):
        with ZipFile(CLIENT) as z:
            base=load(z,'torch');a=base[:,:,:3].astype(int);r,g,b=a.transpose(2,0,1)
            wood=(r>=50)&(r<=160)&(r-g>=10)&(g-b>=10)&(base[:,:,3]==255)&(np.indices((16,16))[0]>=9)
            core=wood.repeat(4,0).repeat(4,1)
            a=bake_from_client(z,'torch')
            for n in TORCHES:
                candidate=load(z,n)
                self.assertTrue(np.array_equal(candidate[wood],base[wood]))
                self.assertTrue(np.array_equal(bake_from_client(z,n)[core,2:],a[core,2:]))
            red=load(z,'redstone_torch')
            off=load(z,'redstone_torch_off')
            self.assertFalse(np.array_equal(red[:,:,3],off[:,:,3]))
            # The larger redstone head replaces exactly two previously
            # brown shaft texels at y=8, x=7..8. Their physical role changes;
            # require new head parameters, not the old wood response.
            self.assertTrue(np.array_equal(off[8,7:9],base[8,7:9]))
            self.assertTrue(np.all(red[8,7:9,0]>=175))
            self.assertTrue(np.all(red[8,7:9,1:3]==0))
            red_map=bake_from_client(z,'redstone_torch')
            off_map=bake_from_client(z,'redstone_torch_off')
            self.assertTrue(np.all(red_map[32:36,28:36,2]<off_map[32:36,28:36,2]))
            self.assertTrue(np.all(red_map[32:36,28:36,3]<off_map[32:36,28:36,3]))

if __name__=='__main__':unittest.main()
