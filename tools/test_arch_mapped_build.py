import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch, Mock
import zipfile

from architecture import mapped_build as m


class MappedBuildTests(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.root=Path(self.tmp.name)
        self.fabric=self.root/"fabric-bridge"
        self.fabric.mkdir()
    def tearDown(self):
        self.tmp.cleanup()

    def complete_log(self,version,baseline=False):
        names=m.required_receipts(version,baseline)
        return "\n".join("> Task :mc"+version+":"+k for k in names)+"\nBUILD SUCCESSFUL\n"

    def test_baseline_and_candidate_receipt_sets(self):
        for version in m.VERSIONS:
            base=self.complete_log(version,True)
            self.assertTrue(all(x=="EXECUTED" for x in m.task_receipts(base,version,True).values()))
            self.assertEqual(m.task_receipts(base,version)["verifyFarCacheLifecycle"],"MISSING_OR_NOT_EXECUTED")
            self.assertEqual(m.task_receipts(self.complete_log(version),version)["verifyFarCacheLifecycle"],"EXECUTED")
            self.assertEqual(m.task_receipts(base.replace("BUILD SUCCESSFUL","BUILD FAILED"),version,True)["build_success_marker"],"MISSING_OR_NOT_EXECUTED")
            self.assertEqual(m.task_receipts(base.replace(":verifyTerrainAtlas\n",":verifyTerrainAtlas SKIPPED\n"),version,True)["verifyTerrainAtlas"],"MISSING_OR_NOT_EXECUTED")
        self.assertIn("verifyLegacyJava17",m.required_receipts("1.21.1",True))
        self.assertNotIn("verifyLegacyJava17",m.required_receipts("1.20.1",True))
        self.assertNotIn("remapJar",m.required_receipts("26.3",True))

    def test_actual_gradle_registry_matches_candidate_receipts(self):
        import re
        root=Path(__file__).resolve().parents[1]
        source=(root/"fabric-bridge/gradle/target.gradle").read_text()
        registrations=re.findall(r"tasks\.register\('([^']+)'([^\n]*)",source)
        names=[name for name,rest in registrations]
        self.assertEqual(len(names),len(set(names)))
        # No invalid variadic task-name registration overload.
        self.assertTrue(all(not rest.startswith(", '") for _,rest in registrations))
        for name in (*m.BASE_CHECKS,*m.ARCH_CHECKS):
            self.assertIn(name,names)
        # Check both edges of check -> verifySharedBridge -> portableTests.
        # A registered contract omitted from the default build must not pass.
        self.assertIn("verifySharedBridge", names)
        shared = source.split("tasks.register('verifySharedBridge') {", 1)[1].split("\n}", 1)[0]
        self.assertRegex(shared, r"(?m)^\s*dependsOn\s+portableTests\s*$")
        portable = source.split("def portableTests = [", 1)[1].split("]", 1)[0]
        core = re.findall(r"'(\w+)'", portable)
        expected_core = {"verifyApiContract", "verifySharedRuntime", "verifyBridgeHandshake",
                         "verifyRendererInstall", "verifyRenderHandoff", "verifyRigidPose",
                         *(set(m.ARCH_CHECKS) - {"verifyFarCacheLifecycle"})}
        self.assertEqual(len(core), len(set(core)))
        self.assertTrue(expected_core.issubset(core), expected_core - set(core))
        check = source.split("tasks.named('check') {", 1)[1].split("\n}", 1)[0]
        direct = set(re.findall(r"tasks\.named\('(\w+)'\)", check))
        expected_direct = (set(m.BASE_CHECKS) - expected_core) | {"verifySharedBridge", "verifyFarCacheLifecycle"}
        self.assertTrue(expected_direct <= direct, expected_direct - direct)

    def test_manifest_fake_tree_header_not_enough(self):
        path=self.root/"baseline.json"
        path.write_text(json.dumps(dict(commit=m.BASELINE,tree=m.preflight.TREE,files=[])))
        def fakegit(root,*args):
            if args==("rev-parse","--show-toplevel"):return str(root)
            if args==("rev-parse","HEAD"):return m.BASELINE
            if args[0]=="merge-base":return m.BASELINE
            if args==("rev-parse",m.BASELINE+"^{tree}"):return m.preflight.TREE
            raise AssertionError(args)
        original=[dict(path="source",kind="blob",mode="100644",size=1,sha="a"*40)]
        with patch.object(m,"git",side_effect=fakegit),patch.object(m.preflight,"read_tree",return_value=original):
            with self.assertRaisesRegex(ValueError,"manifest entries"):
                m.verify_checkout(self.root,m.BASELINE,path)

    def test_receipts_reject_forged_aggregate_missing_and_cached(self):
        log=self.complete_log("26.3")
        self.assertTrue(all(v=="EXECUTED" for v in m.task_receipts(log,"26.3").values()))
        for bad in ("", " SKIPPED"," FROM-CACHE"," NO-SOURCE"," UP-TO-DATE"," FAILED"):
            changed=log.replace("> Task :mc26.3:verifyNativeWeatherWorld","> Task :mc26.3:verifyNativeWeatherWorld"+bad) if bad else log.replace("> Task :mc26.3:verifyNativeWeatherWorld\n","")
            self.assertEqual(m.task_receipts(changed,"26.3")["verifyNativeWeatherWorld"],"MISSING_OR_NOT_EXECUTED")
        self.assertEqual(m.task_receipts("BUILD SUCCESSFUL\n","26.3")["compileJava"],"MISSING_OR_NOT_EXECUTED")
        self.assertEqual(m.task_receipts(log+"> Task :mc26.3:compileJava\n","26.3")["compileJava"],"MISSING_OR_NOT_EXECUTED")
        self.assertEqual(m.task_receipts(log.replace(":build\n",":build UP-TO-DATE\n"),"26.3")["build"],"EXECUTED")

    def test_command_is_offline_no_wrapper_and_pinned_toolchains(self):
        jdks={v:self.root/f"jdk{v}" for v in (17,21,25)}
        args=m.command(self.root,"26.4.1",jdks,self.root/"home",self.root/"distribution/lib/*")
        self.assertIn("--offline",args)
        self.assertIn("--rerun-tasks",args)
        self.assertIn("--no-build-cache",args)
        self.assertIn("org.gradle.launcher.GradleMain",args)
        self.assertNotIn("org.gradle.wrapper.GradleWrapperMain",args)
        self.assertIn("-Dorg.gradle.java.installations.auto-download=false",args)
        self.assertIn(":mc26.4.1:verifyNativeWeatherWorld",args)
        self.assertIn(":mc26.4.1:verifySharedBridge",args)
        self.assertNotIn("publish",args)

    def test_inventory_detects_change_and_symlinks(self):
        root=self.root/"cache";root.mkdir()
        f=root/"one";f.write_text("before")
        a=m.inventory(root)
        f.write_text("after")
        self.assertNotEqual(a["sha256"],m.inventory(root)["sha256"])
        try:(root/"outside").symlink_to(self.fabric,target_is_directory=True)
        except OSError: self.skipTest("symlinks unavailable")
        with self.assertRaisesRegex(ValueError,"symlink"):m.inventory(root)

    def test_distribution_rejects_pathescape_and_missing_launcher(self):
        archive=self.root/"bad.zip"
        with zipfile.ZipFile(archive,"w") as z:z.writestr("gradle-9.8.0/../../escape","bad")
        work=self.root/"work";work.mkdir()
        with self.assertRaises(ValueError):m.extract_distribution(archive,work)
        self.assertFalse((self.root/"escape").exists())
        archive=self.root/"valid.zip"
        stub=io.BytesIO()
        with zipfile.ZipFile(stub,"w") as jar:jar.writestr("org/gradle/launcher/GradleMain.class","fixture")
        with zipfile.ZipFile(archive,"w") as z:z.writestr("gradle-9.8.0/lib/gradle-launcher-9.8.0.jar",stub.getvalue())
        work=self.root/"good";work.mkdir()
        self.assertEqual(m.extract_distribution(archive,work).name,"*")

    def test_artifact_receipt_rejects_wrong_version_and_missing_api(self):
        libs=self.fabric/"build-mc26.3/libs";libs.mkdir(parents=True)
        prod=libs/"voxglint-mc26.3-0.32.0.jar";api=libs/"voxglint-mc26.3-0.32.0-api.jar"
        with zipfile.ZipFile(prod,"w") as z:z.writestr("fabric.mod.json",json.dumps({"version":"0.32.0","depends":{"minecraft":"26.2"}}))
        with self.assertRaisesRegex(ValueError,"wrong game target"):m.artifacts(self.root,"26.3","0.32.0")
        with zipfile.ZipFile(prod,"w") as z:z.writestr("fabric.mod.json",json.dumps({"version":"0.32.0","depends":{"minecraft":"26.3"}}))
        with self.assertRaisesRegex(ValueError,"missing expected"):m.artifacts(self.root,"26.3","0.32.0")
        with zipfile.ZipFile(api,"w") as z:z.writestr("dev/minecraftue/api/VoxGlintApi.class",b"fixture")
        rows=m.artifacts(self.root,"26.3","0.32.0")
        self.assertEqual([x["kind"] for x in rows],["production","api"])
        self.assertEqual(rows[0]["sha256"],m.sha(prod))

    def test_matrix_never_passes_zero_exit_without_artifacts(self):
        (self.fabric/"gradle.properties").write_text("mod_version=0.32.0\n")
        for v in m.VERSIONS:
            p=self.fabric/"targets"/v;p.mkdir(parents=True)
            p.joinpath("gradle.properties").write_text(f"bridge_adapter=mc{v}\nbridge_java={m.JAVA[v]}\nbridge_family={'legacy' if v.startswith('1.') else 'modern'}\n")
        out=self.root/"logs";out.mkdir()
        # Mock only execution; empty logs must be UNVERIFIED, not PASS.
        with patch.object(m.subprocess,"run",return_value=Mock(returncode=0)):
            rows=m.run_matrix(self.root,out,{v:self.root/f"jdk{v}" for v in (17,21,25)},self.root/"home",self.root/"lib/*",30)
        self.assertEqual(len(rows),5)
        self.assertTrue(all(row["status"]=="UNVERIFIED" for row in rows))
        self.assertTrue(all("sha256" in row["log"] for row in rows))

    def test_reject_output_inside_checkout_before_creation(self):
        dest=self.root/"report"
        args=["run","--root",str(self.root),"--baseline-manifest",str(self.root/"manifest"),"--commit","0"*40,
              "--output",str(dest),"--jdk17",str(self.root/"jdk17"),"--jdk21",str(self.root/"jdk21"),"--jdk25",str(self.root/"jdk25"),
              "--gradle-cache",str(self.root/"cache"),"--gradle-distribution",str(self.root/"archive"),"--pins",str(self.root/"pins")]
        self.assertEqual(m.main(args),2)
        self.assertFalse(dest.exists())


if __name__=="__main__": unittest.main()
