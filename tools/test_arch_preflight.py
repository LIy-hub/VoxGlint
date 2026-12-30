import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from architecture import preflight as p


class PreflightTests(unittest.TestCase):
    def test_unsafe_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for path in ("../secret", "/abs", "x/../y", "a\\b", "a//b", "C:drive", "a/stream:alt", ""):
                with self.subTest(path=path), self.assertRaises(ValueError):
                    p.safe_file(root,path)

    def test_in_tree_parent_symlink_is_not_regular_input(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            (root/"real").mkdir()
            (root/"real/file").touch()
            try: (root/"link").symlink_to(root/"real",target_is_directory=True)
            except OSError: self.skipTest("symlinks disabled")
            with self.assertRaisesRegex(ValueError,"symlink"):
                p.safe_file(root,"link/file")

    def test_engine_manifest_conflict(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            engine=root/"engine"
            version=engine/"Engine/Build/Build.version"
            version.parent.mkdir(parents=True)
            version.write_text(json.dumps(dict(MajorVersion=5,MinorVersion=8,PatchVersion=4,Changelist=0,CompatibleChangelist=55116800)))
            manifest=root/"ue-renderer/EnginePatches"
            manifest.mkdir(parents=True)
            src=engine/"Engine/Example.cpp"
            src.write_text("old")
            h=lambda s:hashlib.sha256(s.encode()).hexdigest()
            (manifest/"UE-5.8.4.sha256").write_text(h("old")+" Engine/Example.cpp\n")
            (manifest/"UE-5.8.4-applied.sha256").write_text(h("new")+" Engine/Example.cpp\n")
            self.assertEqual(p.engine_check(root,engine)["status"],"BLOCKED")
            src.write_text("new")
            self.assertEqual(p.engine_check(root,engine)["status"],"PASS")
            src.write_text("other")
            self.assertEqual(p.engine_check(root,engine)["status"],"FAIL")
            src.unlink()
            self.assertEqual(p.engine_check(root,engine)["status"],"FAIL")

    def test_dependency_hash_changes_and_missing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            self.assertEqual(p.dependency(root,"data")["status"],"BLOCKED")
            d=root/"data"
            d.mkdir()
            self.assertEqual(p.dependency(root,"data")["status"],"BLOCKED")
            f=d/"x"
            f.write_bytes(b"abc")
            a=p.dependency(root,"data")
            f.write_bytes(b"abcd")
            b=p.dependency(root,"data")
            self.assertEqual(a["status"],"CAPTURED")
            self.assertNotEqual(a["sha256"],b["sha256"])

    def test_baseline_dirty_and_tree_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            manifest=root/"manifest.json"
            tree=[dict(path="x",mode="100644",sha="a"*40,size=1)]
            manifest.write_text(json.dumps(dict(commit=p.BASELINE,tree=p.TREE,files=tree)))
            for v in p.VERSIONS:
                folder=root/"fabric-bridge/targets"/v
                folder.mkdir(parents=True)
                (folder/"gradle.properties").touch()
            def mock_git(root,*args):
                if args==("rev-parse","--show-toplevel"):return str(root).encode()
                if args[0]=="ls-files":return b""
                if args==("rev-parse","HEAD"):return p.BASELINE.encode()
                if args==("rev-parse","HEAD^{tree}"):return p.TREE.encode()
                if args[0]=="status":return b"M  x"
                raise AssertionError(args)
            with patch.object(p,"git",side_effect=mock_git),patch.object(p,"read_tree",return_value=[dict(**tree[0],kind="blob")]):
                report=p.evaluate(root,manifest)
            self.assertEqual(report["result"],"FAIL")
            self.assertTrue(report["checks"]["checkout"]["tracked_dirty"])
            self.assertEqual(report["native_gate"],"NOT_RUN")

    def test_missing_engine_and_jdk_are_not_pass(self):
        self.assertEqual(p.engine_check(Path("."),None)["status"],"BLOCKED")
        self.assertEqual(p.java_probe(None,25)["status"],"BLOCKED")


if __name__=="__main__":unittest.main()
