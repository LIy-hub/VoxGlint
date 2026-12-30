from __future__ import annotations
import contextlib
import hashlib
import subprocess
import io
import json
from pathlib import Path
from unittest.mock import patch
import tempfile
import unittest

from architecture.dependencies import (
    BASELINE, BASELINE_TREE, SCOPE, check, git_blob, inventory, main, mask, read_frozen_report, check_commit_binding,
    scan_file, top_level_viewer_fields,
)

HEADER = '''#pragma once
class ABridgeViewer : public AActor {
public:
    const Foo* GetSafe() const;
    Foo* GetUnsafe() const;
private:
    friend class FBridgeLightingLod;
    friend class FBridgeWave1AuxChannelTest;
    int Counter = 0;
    TMap<int, int> Values;
    bool A = false, B = true;
    struct Nested {
        float Inner;
    } Object;
    int Array[4]{};
};
'''
HOST = '''#include "BridgeViewer.h"
void ABridgeViewer::Tick() {
    Counter++;
    ++Counter;
    Values.Add(1, 2);
    Object.Inner = 2;
    Array[0] = 3;
}
'''
DOMAIN = '''#include "BridgeViewer.h"
void Friend(ABridgeViewer& Viewer) {
    Viewer.Counter = 4;
    Viewer.Values.Empty();
    auto Val = Viewer.Counter;
}
'''
class AuditTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.scoped = self.root / SCOPE / 'Private'
        self.scoped.mkdir(parents=True)
        self.header = self.scoped / 'BridgeViewer.h'
        self.header.write_text(HEADER)
        self.host = self.scoped / 'BridgeViewer.cpp'
        self.host.write_text(HOST)
        self.domain = self.scoped / 'NewDomain.cpp'
        self.domain.write_text(DOMAIN)
        baseline_sha = self.tree()["sha"]
        patcher = patch("architecture.dependencies.BASELINE_TREE",baseline_sha)
        patcher.start()
        self.addCleanup(patcher.stop)

    def tree(self, rev=BASELINE):
        entries = []
        def walk(folder):
            children = []
            for p in sorted(folder.iterdir()):
                mode, typ, sha = ("040000","tree",walk(p)) if p.is_dir() else ("100644","blob",git_blob(p.read_bytes()))
                children.append((mode,typ,p.name,sha))
                entries.append({"path":p.relative_to(self.root).as_posix(),"mode":mode,"type":typ,"sha":sha})
            body = b"".join((mode.lstrip("0")+" "+name+"\0").encode()+bytes.fromhex(sha)
                        for mode,typ,name,sha in sorted(children,key=lambda x:x[2]+("/" if x[1]=="tree" else "")))
            return hashlib.sha1(b"tree "+str(len(body)).encode()+b"\0"+body).hexdigest()
        # Only repository source tree is included in this synthetic Git metadata.
        root = walk(self.root / "ue-renderer")
        entries.append({"path":"ue-renderer","mode":"040000","type":"tree","sha":root})
        body = b"40000 ue-renderer\0"+bytes.fromhex(root)
        return {"sha":hashlib.sha1(b"tree "+str(len(body)).encode()+b"\0"+body).hexdigest(),
                "truncated":False,"tree":entries}

    def baseline(self):
        return inventory(self.root,revision=BASELINE,expected_tree=self.tree())

    def candidate(self):
        return inventory(self.root,revision="b"*40,expected_tree=self.tree("new"))

    def test_fields(self):
        fields = top_level_viewer_fields(HEADER)
        self.assertEqual(set(fields), {"Counter","Values","A","B","Object","Array"})

    def test_comment_and_string_mask_no_fake_viewer(self):
        src = '''// #include "BridgeViewer.h"
const char* S = R"raw(
#include "BridgeViewer.h"
ABridgeViewer
friend class Evil;
)raw";
/* ABridgeViewer */ // ABridgeViewer
'''
        rows = scan_file("Fake.cpp",src,top_level_viewer_fields(HEADER))
        self.assertEqual(rows,[])

    def test_expected_edges(self):
        base = self.baseline()
        pairs = {(r["kind"],r["symbol"]) for r in base["rows"]}
        for expected in [
            ("viewer_include","BridgeViewer.h"),
            ("viewer_friend","FBridgeLightingLod"),
            ("viewer_friend","FBridgeWave1AuxChannelTest"),
            ("viewer_type_reference","ABridgeViewer"),
            ("viewer_member_definition_or_reference","ABridgeViewer"),
            ("possible_mutable_query","GetUnsafe"),
            ("field_write_candidate","Counter"),
            ("field_write_candidate","Object"),
            ("field_write_candidate","Array"),
            ("field_mutator_candidate","Values"),
            ("explicit_field_access_candidate","Counter"),
        ]:
            self.assertIn(expected,pairs)
        self.assertNotIn(("possible_mutable_query","GetSafe"),pairs)

    def test_same_and_removal(self):
        base = self.baseline()
        self.assertEqual(check(base, self.candidate()), [])
        self.domain.write_text("")
        self.assertEqual(check(base, self.candidate()), [])

    def test_duplicate_edge_detected(self):
        base = self.baseline()
        self.domain.write_text(DOMAIN + DOMAIN)
        self.assertTrue(check(base, self.candidate()))

    def test_new_friend_in_test_named_file_not_exempt(self):
        base = self.baseline()
        self.header.write_text(HEADER.replace("friend class FBridgeLightingLod;","friend class FBridgeFooTest;"))
        found = check(base,self.candidate())
        self.assertTrue(any(r["kind"] == "viewer_friend" and r["symbol"] == "FBridgeFooTest" and r["role"] == "production" for r in found))

    def test_new_reference_forward_decl_and_signatures(self):
        base = self.baseline()
        (self.scoped/"NewDomainTests.cpp").write_text("class ABridgeViewer;\nvoid f(ABridgeViewer* Viewer);")
        found = check(base,self.candidate())
        self.assertTrue(any(r["kind"] == "viewer_forward_declaration" for r in found))
        self.assertTrue(all(r["role"] == "production" for r in found))

    def test_line_shift_and_comments_no_new_debt(self):
        base = self.baseline()
        self.domain.write_text("// change comment\n" + DOMAIN)
        self.assertEqual(check(base,self.candidate()),[])

    def test_write_move_and_new_call(self):
        base = self.baseline()
        self.domain.write_text(DOMAIN.replace("Viewer.Counter = 4","Viewer.Counter += 1"))
        found = check(base,self.candidate())
        self.assertTrue(any(r["kind"] == "field_write_candidate" for r in found))

    def test_tree_missing_source_and_modified_blob_rejected(self):
        tree = self.tree()
        self.domain.unlink()
        with self.assertRaisesRegex(ValueError,"source tree mismatch"):
            inventory(self.root,revision=BASELINE,expected_tree=tree)
        self.domain.write_text(DOMAIN + "\n")
        with self.assertRaisesRegex(ValueError,"source tree mismatch"):
            inventory(self.root,revision=BASELINE,expected_tree=tree)

    def test_unverified_candidate_and_wrong_tree_rejected(self):
        base = self.baseline()
        candidate = inventory(self.root,revision="b"*40)
        with self.assertRaisesRegex(ValueError,"complete Git tree"):
            check(base,candidate)
        tree = self.tree("wrong")
        tree["sha"] = "a"*40
        with self.assertRaisesRegex(ValueError,"identity mismatch"):
            inventory(self.root,revision=BASELINE,expected_tree=tree)
        tree = self.tree()
        tree["truncated"] = True
        with self.assertRaisesRegex(ValueError,"complete Git"):
            inventory(self.root,revision=BASELINE,expected_tree=tree)

    def test_forged_tree_omission_detected(self):
        tree = self.tree()
        tree["tree"] = [x for x in tree["tree"] if not x["path"].endswith("NewDomain.cpp")]
        self.domain.unlink()
        with self.assertRaisesRegex(ValueError,"subtree identity mismatch"):
            inventory(self.root,revision=BASELINE,expected_tree=tree)

    def test_cli_pass_fail_bad_input(self):
        path = self.root / "tree.json"
        baseline = self.root / "baseline.json"
        report = self.root / "report.json"
        path.write_text(json.dumps(self.tree()))
        self.assertEqual(main(["inventory","--root",str(self.root),"--revision",BASELINE,
                               "--expected-tree",str(path),"--output",str(baseline)]),0)
        patcher=patch("architecture.dependencies.BASELINE_REPORT_SHA256",hashlib.sha256(baseline.read_bytes()).hexdigest())
        patcher.start();self.addCleanup(patcher.stop)
        path.write_text(json.dumps(self.tree("candidate")))
        args = ["check","--root",str(self.root),"--revision","b"*40,
                "--expected-tree",str(path),"--baseline",str(baseline),"--output",str(report),"--source-subset"]
        self.assertEqual(main(args),3)
        self.assertEqual(json.loads(report.read_text())["status"],"source_subset_only")
        self.assertFalse(json.loads(report.read_text())["commit_bound"])
        self.domain.write_text(DOMAIN + "\nvoid g(ABridgeViewer& X) { X.Counter = 5; }")
        path.write_text(json.dumps(self.tree("candidate")))
        self.assertEqual(main(args),1)
        self.assertEqual(json.loads(report.read_text())["status"],"fail")
        self.domain.unlink()
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main(args),2)

    def test_forged_frozen_report_rejected(self):
        p=self.root/"pinned.json"
        p.write_text(json.dumps(self.baseline()))
        with patch("architecture.dependencies.BASELINE_REPORT_SHA256",hashlib.sha256(p.read_bytes()).hexdigest()):
            self.assertEqual(read_frozen_report(p)["revision"],BASELINE)
            d=json.loads(p.read_text())
            d["rows"].append(dict(d["rows"][0]))
            p.write_text(json.dumps(d))
            with self.assertRaisesRegex(ValueError,"digest mismatch"):
                read_frozen_report(p)

    def test_commit_binding_rejects_label_and_dirty(self):
        def git(*args):
            return subprocess.check_output(["git","-C",str(self.root),*args],stderr=subprocess.STDOUT).decode().strip()
        git("init","-q")
        git("config","user.name","Test")
        git("config","user.email","test@example.invalid")
        git("add",".");git("commit","-qm","candidate test")
        rev,tree=git("rev-parse","HEAD"),git("rev-parse","HEAD^{tree}")
        check_commit_binding(self.root,rev,tree)
        with self.assertRaisesRegex(ValueError,"differs from checkout HEAD"):
            check_commit_binding(self.root,"b"*40,tree)
        with self.assertRaisesRegex(ValueError,"differs from commit tree"):
            check_commit_binding(self.root,rev,"a"*40)
        self.host.write_text("modified")
        with self.assertRaisesRegex(ValueError,"dirty"):
            check_commit_binding(self.root,rev,tree)

if __name__ == "__main__":
    unittest.main()
