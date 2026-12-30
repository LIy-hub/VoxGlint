"""Manual, offline-only five-target mapped Fabric build. Never a native/P0 gate."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

if __package__ in (None, ""):
    # Direct documented invocation sets sys.path to tools/architecture.
    sys.path.insert(0,str(Path(__file__).resolve().parent.parent))
from architecture import preflight

BASELINE = preflight.BASELINE
VERSIONS = preflight.VERSIONS
JAVA = {"1.20.1": 17, "1.21.1": 21, "26.2": 25, "26.3": 25, "26.4.1": 25}
WRAPPER_SHA = "61285a659d17295f1de7c53e24fdf13ad755c379"
PROPERTIES_SHA = "3c247dd2fdc3e0d440324adc8a916de0e0a226b6"
DISTRIBUTION_SHA = "bafd5ce9cfaea0fbccfdc8439a1ac42fbd4cd9c89dc9a988228d8a2639a58e6c"
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
TASKS = ("build", "apiJar", "verifyNativeWeatherWorld", "verifySharedBridge")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(path):
    return preflight.sha256(path)


def inventory(root):
    """Exact byte inventory of a pre-provisioned dependency tree; no symlink IO."""
    root = root.absolute()
    require(root.is_dir() and not root.is_symlink(), f"not a dependency directory: {root}")
    rows=[]
    for entry in sorted(root.rglob("*")):
        require(not entry.is_symlink(), f"symlink in pinned dependency: {entry}")
        if entry.is_dir():
            continue
        require(entry.is_file(), f"unsupported dependency entry: {entry}")
        rows.append({"path":entry.relative_to(root).as_posix(),"bytes":entry.stat().st_size,"sha256":sha(entry)})
    require(rows, f"empty dependency: {root}")
    data=json.dumps(rows,sort_keys=True,separators=(",",":"),ensure_ascii=False).encode("utf-8")
    return {"sha256":hashlib.sha256(data).hexdigest(),"files":len(rows),"bytes":sum(row["bytes"] for row in rows)}


def git(root, *args):
    return preflight.git(root,*args).decode("utf-8").strip()


def verify_checkout(root, commit, manifest):
    require(root.resolve()==Path(git(root,"rev-parse","--show-toplevel")).resolve(),"must use checkout root")
    require(preflight.HEX.fullmatch(commit) is not None and git(root,"rev-parse","HEAD")==commit,"wrong checked-out commit")
    require(git(root,"merge-base",BASELINE,commit)==BASELINE,"candidate does not descend from fixed A")
    plan=json.loads(manifest.read_text(encoding="utf-8"))
    require(plan["commit"]==BASELINE and plan["tree"]==preflight.TREE,"wrong frozen A manifest")
    original=preflight.read_tree(root,BASELINE)
    expected=[{k:v for k,v in e.items() if k!="kind"} for e in original]
    require(git(root,"rev-parse",BASELINE+"^{tree}")==preflight.TREE and
            sorted(plan["files"],key=lambda e:e["path"])==sorted(expected,key=lambda e:e["path"]),
            "frozen manifest entries do not match fixed Git tree")
    base={entry["path"] for entry in expected}
    entries=preflight.read_tree(root)
    # A developer partial recovery containing only touched blobs cannot qualify.
    require(base <= {entry["path"] for entry in entries},"checkout lacks original tracked baseline paths")
    require(not git(root,"status","--porcelain=v1","--untracked-files=all"),"checkout dirty or contains extra untracked files")
    ignored=git(root,"ls-files","--others","--ignored","--exclude-standard","--","fabric-bridge")
    require(not ignored,"ignored build-sensitive source inputs present")
    for entry in entries:
        path=preflight.safe_file(root,entry["path"])
        require(entry["kind"]=="blob" and entry["mode"] in ("100644","100755") and path.is_file() and not path.is_symlink(),
                f"nonregular/missing source {entry['path']}")
        # Git canonical content accounts for configured CRLF and filters.
        require(git(root,"hash-object","--path="+entry["path"],entry["path"])==entry["sha"],f"actual source changed: {entry['path']}")
    return {"commit":commit,"tree":git(root,"rev-parse","HEAD^{tree}"),"tracked":len(entries)}


def verify_wrapper(root):
    fabric=root/"fabric-bridge"
    for rel,expected in (("gradle/wrapper/gradle-wrapper.jar",WRAPPER_SHA),("gradle/wrapper/gradle-wrapper.properties",PROPERTIES_SHA)):
        path=fabric/rel
        require(path.is_file() and not path.is_symlink(),"wrapper input missing")
        require(git(root,"hash-object","--path=fabric-bridge/"+rel,"fabric-bridge/"+rel)==expected,"pinned wrapper changed")
    return {"jar_blob":WRAPPER_SHA,"properties_blob":PROPERTIES_SHA,"distribution_sha256":DISTRIBUTION_SHA}


def verify_dependencies(jdks, cache, distribution, pins):
    require(set(pins)=={"jdk17","jdk21","jdk25","gradle_cache"},"pins require exactly three JDKs and Gradle cache")
    for key,val in pins.items():
        require(isinstance(val,str) and SHA256.fullmatch(val) is not None,f"invalid pin {key}")
    require(distribution.is_file() and not distribution.is_symlink() and sha(distribution)==DISTRIBUTION_SHA,
            "missing or incorrect pinned Gradle distribution archive")
    results={}
    for version in (17,21,25):
        name=f"jdk{version}"
        result=inventory(jdks[version])
        require(result["sha256"]==pins[name],f"JDK {version} inventory changed")
        probe=preflight.java_probe(jdks[version],version)
        require(probe["status"]=="PASS",f"JDK {version} executables do not match")
        results[name]={**result,**probe}
    for rel in ("init.gradle","init.gradle.kts","init.d","gradle.properties"):
        require(not (cache/rel).exists(),f"unexpected Gradle home override {rel}")
    results["gradle_cache"]=inventory(cache)
    require(results["gradle_cache"]["sha256"]==pins["gradle_cache"],"Gradle dependency cache changed")
    return results


def target_metadata(root, version):
    path=root/"fabric-bridge"/"targets"/version/"gradle.properties"
    rows=dict(line.split("=",1) for line in path.read_text().splitlines() if "=" in line and not line.lstrip().startswith("#"))
    java=int(rows.get("bridge_java","25"))
    family=rows.get("bridge_family","modern")
    require(java==JAVA[version] and family==("legacy" if version.startswith("1.") else "modern"),f"target family/JDK changed: {version}")
    return {"java":java,"family":family,"adapter":rows["bridge_adapter"]}


def extract_distribution(archive, work):
    """Offline extract only the pinned Gradle archive. No wrapper download path."""
    destination=work/"gradle-distribution"
    destination.mkdir()
    with zipfile.ZipFile(archive) as z:
        for member in z.infolist():
            name=member.filename.rstrip("/")
            require(name=="gradle-9.8.0" or name.startswith("gradle-9.8.0/"),"unexpected distribution entry")
            # Refuse archive links and traversal, do not run wrapper install.
            require(not ((member.external_attr >> 16) & 0o170000)==0o120000,"distribution symlink")
            target=preflight.safe_file(destination,name)
            if member.is_dir():
                target.mkdir(parents=True,exist_ok=True)
            else:
                target.parent.mkdir(parents=True,exist_ok=True)
                with z.open(member) as source,target.open("xb") as output: shutil.copyfileobj(source,output)
    lib=destination/"gradle-9.8.0"/"lib"
    entry="org/gradle/launcher/GradleMain.class"
    found=False
    for candidate in lib.glob("*.jar"):
        with zipfile.ZipFile(candidate) as jar:
            if entry in jar.namelist():
                found=True
                break
    require(found,"GradleMain entry point missing from pinned distribution")
    return lib/"*"


def command(root, version, jdks, isolated_home, distribution_launcher):
    launcher = jdks[21]/"bin"/("java.exe" if sys.platform=="win32" else "java")
    paths=",".join(str(jdks[v].resolve()) for v in (17,21,25))
    return [str(launcher),"-classpath",str(distribution_launcher),"org.gradle.launcher.GradleMain",
            "--offline","--no-daemon","--no-build-cache","--no-configuration-cache","--rerun-tasks","--console=plain",
            "--gradle-user-home",str(isolated_home),"-Dorg.gradle.java.installations.auto-download=false",
            "-Dorg.gradle.java.installations.auto-detect=false","-Dorg.gradle.java.installations.paths="+paths,
            "-Pminecraft_version="+version,*[f":mc{version}:{task}" for task in TASKS]]


BASE_CHECKS=("verifyMinecraftTarget","verifyBridgeArtifact","verifySharedRuntime",
             "verifyNearWindow","verifyRenderHandoff","verifyDiagnostics","verifyApiContract",
             "verifyTranslatorHost","translatorFixtureJar","verifyRemoteChunkCache","verifySectionGlass",
             "verifyWeatherTransport","verifyDynamicOverlays","verifyRigidPose","verifyTerrainAtlas",
             "verifySectionLighting","verifyProtocolParity","verifyClipmapMaterials","verifyExternalLod",
             "verifyHudProgress","verifyTerrainSharedMemory","verifyVisualEffectsSharedMemory","verifySettings",
             "verifyRendererInstall","verifyBridgeHandshake")
ARCH_CHECKS=("verifyControlHistory","verifySettingsRestoreTransaction","verifyCameraPoseBuffer",
             "verifySceneCaptureHistory","verifyVisualEffectsHistory","verifyConnectionBinding",
             "verifyLodPublicationHistory","verifyConnectionAdvertisements","verifyScenePublication",
             "verifyFarCacheLifecycle")


def required_receipts(version, baseline=False):
    core=("compileJava","compileCoreJava","compileApiJava","compileCoreContractJava",
          "compileApiContractJava","compileAtlasContractJava","jar")
    legacy=("remapJar","remapTranslatorFixtureJar") if version.startswith("1.") else ()
    if version=="1.21.1": legacy+=("verifyLegacyJava17",)
    return (*TASKS,*core,*BASE_CHECKS,*legacy,*(() if baseline else ARCH_CHECKS))


def task_receipts(text,version,baseline=False):
    """Require actual execution of fixed baseline/candidate contracts."""
    prefix=f":mc{version}:"
    statuses={}
    for name in required_receipts(version,baseline):
        exact=prefix+name
        matches=re.findall(r"^> Task "+re.escape(exact)+r"(?: ([A-Z-]+))?[ \t\r]*$",text,re.M)
        aggregate=name in ("build","verifySharedBridge")
        statuses[name]="EXECUTED" if matches==[""] or aggregate and matches==["UP-TO-DATE"] else "MISSING_OR_NOT_EXECUTED"
    # Require Gradle's completion marker in addition to exit code and task events.
    statuses["build_success_marker"]="EXECUTED" if len(re.findall(r"^BUILD SUCCESSFUL(?: in [^\r\n]+)?[ \t\r]*$",text,re.M))==1 and not re.search(r"^BUILD FAILED",text,re.M) else "MISSING_OR_NOT_EXECUTED"
    return statuses


def artifacts(root, version, mod_version):
    build=root/"fabric-bridge"/("build" if version=="26.2" else "build-mc"+version)
    prefix="voxglint" if version=="26.2" else "voxglint-mc"+version
    rows=[]
    for name,kind in ((f"{prefix}-{mod_version}.jar","production"),(f"{prefix}-{mod_version}-api.jar","api")):
        file=build/"libs"/name
        require(file.is_file() and not file.is_symlink(),f"missing expected fresh output {name}")
        require(zipfile.is_zipfile(file),f"not a valid JAR: {name}")
        with zipfile.ZipFile(file) as jar:
            require(jar.testzip() is None,f"corrupt JAR: {name}")
            if kind=="production":
                meta=json.loads(jar.read("fabric.mod.json"))
                require(meta["version"]==mod_version,f"wrong mod version: {name}")
                require(meta["depends"]["minecraft"]==version,f"wrong game target: {name}")
            else:
                require("dev/minecraftue/api/VoxGlintApi.class" in jar.namelist(),f"API class missing: {name}")
        rows.append({"path":str(file.relative_to(root)),"sha256":sha(file),"bytes":file.stat().st_size,"kind":kind})
    return rows


def run_matrix(root, report_root, jdks, home, distribution_launcher, timeout_s, baseline=False):
    fabric=root/"fabric-bridge"
    props=dict(line.split("=",1) for line in (fabric/"gradle.properties").read_text().splitlines() if "=" in line and not line.startswith("#"))
    mod_version=props["mod_version"]
    results=[]
    env=os.environ.copy()
    for name in ("JAVA_TOOL_OPTIONS","JDK_JAVA_OPTIONS","_JAVA_OPTIONS","JAVA_OPTS","GRADLE_OPTS","CLASSPATH"):
        env.pop(name,None)
    for name in tuple(env):
        if name.startswith("ORG_GRADLE_PROJECT_"):
            env.pop(name)
    env.update({"JAVA_HOME":str(jdks[21]),"GRADLE_USER_HOME":str(home)})
    for version in VERSIONS:
        result={"target":version,"status":"BLOCKED"}
        logfile=report_root/f"gradle-{version}.log"
        cmd=command(root,version,jdks,home,distribution_launcher)
        result["command"]=cmd
        build=fabric/("build" if version=="26.2" else "build-mc"+version)
        # Only clean isolated disposable checkout build output; never remove unknown
        # directories. Refuse stale output instead of mistaking it for new artifacts.
        try:
            result["metadata"]=target_metadata(root,version)
            require(not build.exists(),f"stale build output: {build}")
            with logfile.open("x",encoding="utf-8") as log:
                p=subprocess.run(cmd,cwd=fabric,env=env,stdout=log,stderr=subprocess.STDOUT,timeout=timeout_s)
            result["exit_code"]=p.returncode
            if p.returncode:
                result["status"]="FAIL"
                result["reason"]="Gradle exited nonzero (see log)"
            else:
                receipts=task_receipts(logfile.read_text(encoding="utf-8",errors="replace"),version,baseline)
                result["task_receipts"]=receipts
                if all(value=="EXECUTED" for value in receipts.values()):
                    result["artifacts"]=artifacts(root,version,mod_version)
                    result["status"]="PASS_MAPPED_BUILD"
                else:
                    result["status"]="UNVERIFIED"
                    result["reason"]="missing or skipped/cached required task receipts"
        except (OSError,ValueError,subprocess.SubprocessError,KeyError) as exc:
            result["status"]="FAIL"
            result["reason"]=str(exc)
        if logfile.is_file(): result["log"]={"path":logfile.name,"sha256":sha(logfile)}
        results.append(result)
    return results


def main(argv=None):
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest="action",required=True)
    inv=sub.add_parser("inventory");inv.add_argument("directory",type=Path)
    run=sub.add_parser("run")
    run.add_argument("--root",type=Path,required=True);run.add_argument("--baseline-manifest",type=Path,required=True)
    run.add_argument("--commit",required=True);run.add_argument("--output",type=Path,required=True)
    for version in (17,21,25):run.add_argument(f"--jdk{version}",type=Path,required=True)
    run.add_argument("--gradle-cache",type=Path,required=True);run.add_argument("--gradle-distribution",type=Path,required=True)
    run.add_argument("--pins",type=Path,required=True);run.add_argument("--timeout",type=int,default=1800)
    args=parser.parse_args(argv)
    if args.action=="inventory":
        print(json.dumps(inventory(args.directory),indent=2));return 0
    dest=args.output.resolve()
    if dest.is_relative_to(args.root.resolve()):
        print("BLOCKED: output must be outside isolated checkout",file=sys.stderr)
        return 2
    dest.mkdir(parents=True,exist_ok=False)
    result={"schema":1,"native_gate":"NOT_RUN","scope":"mapped Fabric build plus headless contract only"}
    try:
        root=args.root.resolve()
        require(args.timeout>0,"timeout must be positive")
        # No automatic network bootstrap. Operator-provided cache and archive are read-only inputs;
        # copying cache permits Gradle lock/timestamp writes without damaging original inputs.
        jdks={version:getattr(args,f"jdk{version}").resolve() for version in (17,21,25)}
        pinned=(*jdks.values(),args.gradle_cache.resolve())
        require(all(not dest.is_relative_to(path) and not root.is_relative_to(path) and not path.is_relative_to(root) for path in pinned),
                "checkout/output must be isolated from pinned dependency trees")
        result["checkout"]=verify_checkout(root,args.commit,args.baseline_manifest)
        result["wrapper"]=verify_wrapper(root)
        result["dependencies"]=verify_dependencies(jdks,args.gradle_cache.resolve(),args.gradle_distribution.resolve(),json.loads(args.pins.read_text()))
        with tempfile.TemporaryDirectory(prefix="voxglint-mapped-gradle-",dir=dest) as scratch:
            home=Path(scratch)/"gradle-home"
            shutil.copytree(args.gradle_cache.resolve(),home)
            launcher=extract_distribution(args.gradle_distribution.resolve(),Path(scratch))
            result["targets"]=run_matrix(root,dest,jdks,home,launcher,args.timeout,args.commit==BASELINE)
        require(git(root,"rev-parse","HEAD")==args.commit and not git(root,"status","--porcelain=v1","--untracked-files=no"),
                "build changed versioned source")
        for entry in preflight.read_tree(root):
            require(git(root,"hash-object","--path="+entry["path"],entry["path"])==entry["sha"],
                    f"build changed actual source: {entry['path']}")
        result["status"]="PASS_MAPPED_MATRIX" if len(result["targets"])==5 and all(r["status"]=="PASS_MAPPED_BUILD" for r in result["targets"]) else "FAIL_OR_UNVERIFIED"
    except (OSError,ValueError,KeyError,subprocess.SubprocessError,TypeError) as exc:
        result["status"]="BLOCKED"
        result["error"]=str(exc)
    with (dest/"result.json").open("x",encoding="utf-8") as f:json.dump(result,f,indent=2);f.write("\n")
    print(result["status"])
    return 0 if result["status"]=="PASS_MAPPED_MATRIX" else 2


if __name__=="__main__": sys.exit(main())
