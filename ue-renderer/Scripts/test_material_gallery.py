"""Synthetic packet/manifest tests: exercise capture layout without a UE runtime."""
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

from material_gallery import BASE_NAMES, camera_plan, frame, layout, tile_layer_tint, wall_geometry


def atlas(width=1024):
    height = width//2
    return b"".join(frame(kind, struct.pack(">6H",0,1,width,height,0,height)
                          + bytes(width*height*4)) for kind in (6,27,28))


def manifest(names, batch=2):
    return dict(schema=1, batch=batch, atlas_sha256=hashlib.sha256(atlas()).hexdigest(), width=1024, height=512, pitch=128,
                tiles=[dict(name=n, edge=16 if n == "magma" else 64) for n in names],
                floor=dict(index=24, name="stone_bricks", edge=64))


def quads(sections):
    for buckets, _, _ in sections.values():
        for layer, bucket in enumerate(buckets):
            assert len(bucket)%101 == 0
            for pos in range(0,len(bucket),101):
                yield layer, bucket[pos], struct.unpack_from(">5f5B",bucket,pos+1)


class GalleryLayout(unittest.TestCase):
    def test_default_legacy_poses(self):
        plan, _ = layout(atlas(256))
        self.assertEqual(plan["batch"], -1)
        self.assertEqual(plan["floor"],4)
        self.assertEqual(len(camera_plan(plan)),14)
        self.assertEqual([t["name"] for t in plan["tiles"]], BASE_NAMES)

    def test_full_batch_unique_slots_and_cameras(self):
        names = ["stone", "magma", "oak_leaves", "ice"] + [f"test_{i}" for i in range(20)]
        plan, _ = layout(atlas(),manifest(names),2)
        self.assertEqual(len(plan["rows"]),6)
        self.assertEqual(plan["rows"][-1],list(range(20,24)))
        sections, columns = wall_geometry(plan)
        self.assertEqual(columns,{(0,z):70 for z in range(-2,2)})
        front = [r for layer, face, r in quads(sections) if face == 4]
        self.assertEqual(len(front),24)
        self.assertCountEqual([(int(r[3]*8),int(r[4]*4)) for r in front],
                              [(i%8,i//8) for i in range(24)])
        # Neutral floor uses a reserved tile, never an arbitrary sampled material.
        self.assertGreater(sum(1 for layer, face, r in quads(sections) if int(r[4]*4)==3),100)
        shots = camera_plan(plan)
        self.assertEqual(len(shots),28)
        self.assertEqual(shots[-1][1:],shots[-2][1:])
        self.assertEqual(len([s for s in shots if s[0].startswith("tile-")]),24)

    def test_partial_batch_and_tints(self):
        plan, _ = layout(atlas(), manifest(["grass_block_side_overlay","oak_leaves","magma"]),2)
        self.assertEqual(plan["rows"], [[0,1,2]])
        self.assertEqual(plan["wall_top"],64)
        sections, _ = wall_geometry(plan)
        layers = {layer for layer,_,_ in quads(sections)}
        self.assertTrue({0,1,3}.issubset(layers))
        self.assertEqual(len(camera_plan(plan)),7)
        self.assertEqual(tile_layer_tint("mossy_cobblestone"),(0,(255,)*4))

    def test_manifest_and_atlas_rejections(self):
        with self.assertRaises(ValueError):
            layout(atlas(),None,3)
        m=manifest(["stone"])
        with self.assertRaises(ValueError):
            layout(atlas(),m,3)
        m["floor"]["index"]=4
        with self.assertRaises(ValueError):
            layout(atlas(),m,2)
        with self.assertRaises(ValueError):
            layout(atlas()[:-1],None,-1)

    def test_manifest_hash_required_and_bound(self):
        data = atlas()
        m = manifest(["stone"])
        del m["atlas_sha256"]
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            layout(data, m, 2)
        m = manifest(["stone"])
        changed = bytearray(data)
        changed[-1] ^= 1
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            layout(bytes(changed), m, 2)
        # Baseline sidecars remain optional-hash for legacy compatibility.
        m = manifest(BASE_NAMES, -1)
        m["floor"]["index"] = 4
        del m["atlas_sha256"]
        layout(data, m, -1)
        m["atlas_sha256"] = "a"*64
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            layout(data, m, -1)

    def test_plan_only_entrypoint(self):
        with tempfile.TemporaryDirectory() as directory:
            tmp=Path(directory)
            data=tmp/"gallery.bin"
            data.write_bytes(atlas())
            Path(str(data)+".json").write_text(json.dumps(manifest(["tuff","quartz_block_top"])))
            out=tmp/"out"
            subprocess.run([sys.executable,str(Path(__file__).with_name("material_gallery.py")),
                            "no-viewer.exe",str(data),str(out),"--plan-only","--batch","2"],check=True)
            report=json.loads((out/"capture-plan.json").read_text())
            self.assertEqual(report["plan"]["floor"],24)
            self.assertEqual(len(report["shots"]),6)


if __name__ == "__main__":
    unittest.main()
