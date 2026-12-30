"""P0 read-only checkout and dependency preflight. Never builds or launches a game."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

BASELINE = "ef956056f5e521341ee90e022f8057ef6e52989f"
TREE = "2ccb8f51245aac69174638661a09caaa22bcf750"
VERSIONS = ("1.20.1", "1.21.1", "26.2", "26.3", "26.4.1")
ENGINE_COMPAT_CL = 55116800
REQUIRED_DIRS = ("ue-renderer/Content/UltraDynamicSky", "ue-renderer/Plugins/Upscalers")
HEX = re.compile(r"[0-9a-f]{40}\Z")


def command(root, *args):
    result = subprocess.run(args, cwd=root, capture_output=True, timeout=60)
    if result.returncode:
        raise ValueError(f"{args[0]} exited {result.returncode}: {result.stderr.decode(errors='replace').strip()}")
    return result.stdout


def git(root, *args):
    return command(root, "git", *args)


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024*1024), b""):
            h.update(block)
    return h.hexdigest()


def safe_file(root, name):
    if not isinstance(name,str) or not name or "\\" in name or name.startswith("/") or ":" in name or any(p in ("", ".", "..") for p in name.split("/")):
        raise ValueError(f"invalid relative path: {name!r}")
    p = root.joinpath(*name.split("/"))
    # A symlinked parent can redirect an otherwise regular, in-tree file.
    for part in (p, *p.parents):
        if part == root:
            break
        if part.is_symlink():
            raise ValueError(f"symlink in input path: {name}")
    if not p.resolve().is_relative_to(root.resolve()):
        raise ValueError("path escapes root")
    return p


def read_tree(root, ref="HEAD"):
    entries = []
    for line in git(root, "ls-tree", "-r", "-z", "--long", ref).split(b"\0"):
        if not line: continue
        meta, file = line.split(b"\t",1)
        mode, kind, sha, size = meta.decode().split()
        entries.append(dict(path=file.decode("utf-8"), mode=mode, sha=sha, size=int(size) if size != "-" else None, kind=kind))
    return entries


def engine_check(root, engine):
    if engine is None:
        return {"status":"BLOCKED","reason":"--engine required, no launcher fallback"}
    version = json.loads((engine/"Engine/Build/Build.version").read_text(encoding="utf-8-sig"))
    if not (version.get("MajorVersion")==5 and version.get("MinorVersion")==8 and version.get("PatchVersion")==4 and version.get("Changelist")==0 and version.get("CompatibleChangelist")==ENGINE_COMPAT_CL):
        raise ValueError("engine Build.version differs from fixed 5.8.4 source baseline")
    before, after = {}, {}
    for f in sorted((root/"ue-renderer/EnginePatches").glob("UE-5.8.4*.sha256")):
        target = after if "-applied." in f.name else before
        for line in f.read_text().splitlines():
            digest,name = line.split()
            if not re.fullmatch(r"[0-9a-f]{64}",digest) or not name.startswith("Engine/") or name in target:
                raise ValueError(f"invalid manifest: {f.name}")
            safe_file(engine,name)
            target[name]=digest
    if not before or not before.keys() <= after.keys():
        raise ValueError("missing or incomplete engine manifests")
    rows=[]
    for name,digest in sorted(after.items()):
        p=safe_file(engine,name)
        if not p.is_file():
            state="unpatched-absent" if name not in before else "missing"
            actual=None
        else:
            actual=hashlib.sha256(p.read_bytes().replace(b"\r\n",b"\n")).hexdigest()
            state="applied" if actual==digest else "unpatched" if actual==before.get(name) else "conflict"
        rows.append({"file":name,"state":state,"sha256":actual})
    if any(x["state"] in ("conflict","missing") for x in rows): status="FAIL"
    elif all(x["state"]=="applied" for x in rows): status="PASS"
    else: status="BLOCKED"
    return {"status":status,"version":version,"patch_files":rows,"qualification":"listed source files only; full UE source commit, compiled binary and GPU not certified"}


def java_probe(path, expected):
    if path is None: return {"status":"BLOCKED","reason":f"JDK {expected} path missing"}
    java=path/"bin"/("java.exe" if sys.platform=="win32" else "java")
    javac=path/"bin"/("javac.exe" if sys.platform=="win32" else "javac")
    if not java.is_file() or not javac.is_file(): return {"status":"BLOCKED","reason":"JDK executables absent"}
    p=subprocess.run([str(java),"-version"],capture_output=True,text=True,timeout=30)
    q=subprocess.run([str(javac),"-version"],capture_output=True,text=True,timeout=30)
    version=(p.stdout+p.stderr).strip()
    compiler=(q.stdout+q.stderr).strip()
    m=re.search(r'version "(\d+)',version)
    c=re.search(r'javac (\d+)',compiler)
    good=p.returncode==q.returncode==0 and m and c and int(m[1])==int(c[1])==expected
    return {"status":"PASS" if good else "FAIL","java":version,"javac":compiler}


def dependency(root, rel):
    d=safe_file(root,rel)
    if d.is_symlink(): raise ValueError(f"symlink dependency root {rel}")
    if not d.is_dir(): return {"status":"BLOCKED","reason":"directory missing"}
    files=[]
    for p in sorted(d.rglob("*")):
        if p.is_symlink(): raise ValueError(f"symlink in dependency {rel}")
        if p.is_file():
            files.append({"path":p.relative_to(d).as_posix(),"size":p.stat().st_size,"sha256":sha256(p)})
    if not files: return {"status":"BLOCKED","reason":"empty dependency"}
    digest=hashlib.sha256(json.dumps(files,sort_keys=True,separators=(",",":")).encode()).hexdigest()
    return {"status":"CAPTURED","files":len(files),"bytes":sum(x["size"] for x in files),"sha256":digest,"inventory":files}


def evaluate(root, manifest, engine=None, jdks=None):
    root=root.resolve()
    plan=json.loads(manifest.read_text(encoding="utf-8"))
    if plan.get("commit")!=BASELINE or plan.get("tree")!=TREE: raise ValueError("manifest is not frozen A")
    top=Path(git(root,"rev-parse","--show-toplevel").decode().strip()).resolve()
    if top!=root: raise ValueError("root must be the exact isolated checkout root")
    entries=read_tree(root)
    expected=plan["files"]
    if not expected or any(not HEX.fullmatch(x["sha"]) or type(x["size"]) != int or x["size"] < 0 or x["mode"] not in ("100644","100755") for x in expected): raise ValueError("invalid tree manifest")
    if len({x["path"] for x in expected})!=len(expected): raise ValueError("duplicate manifest paths")
    head=git(root,"rev-parse","HEAD").decode().strip()
    tree=git(root,"rev-parse","HEAD^{tree}").decode().strip()
    status=git(root,"status","--porcelain=v1","-z","--untracked-files=no")
    actual=[{k:v for k,v in x.items() if k!="kind"} for x in entries]
    # Worktree outputs/private instances must not be imported. Record visible
    # untracked inputs; ignored files under build-sensitive directories are
    # checked separately. Explicit approved local dependency dirs are inventoried.
    untracked=git(root,"ls-files","--others","--exclude-standard","-z").decode().split("\0")
    ignored=git(root,"ls-files","--others","--ignored","--exclude-standard","-z","--","ue-renderer/Source","ue-renderer/Plugins","ue-renderer/Config","fabric-bridge/src","fabric-bridge/gradle","fabric-bridge/targets").decode().split("\0")
    def approved(name):
        return any(name.startswith(d+"/") for d in REQUIRED_DIRS)
    extra_inputs=sorted({n for n in untracked+ignored if n and not approved(n)})
    # Inspect the actual worktree even if index flags hide changes from git status.
    bad_paths=[]
    for entry in entries:
        if entry["kind"]!="blob" or entry["mode"] not in ("100644","100755"):
            bad_paths.append(entry["path"])
            continue
        path=safe_file(root,entry["path"])
        if not path.is_file() or path.is_symlink():
            bad_paths.append(entry["path"])
            continue
        data=path.read_bytes()
        h=hashlib.sha1(b"blob "+str(len(data)).encode()+b"\0"+data).hexdigest()
        if h != entry["sha"]:
            # Windows Git may faithfully materialize CRLF according to attributes.
            # Compare canonical content through the repo's Git filters, not by
            # indiscriminately stripping CRLF from binary content.
            canonical=git(root,"hash-object","--path="+entry["path"],entry["path"]).decode().strip()
            if canonical!=entry["sha"]: bad_paths.append(entry["path"])
    checkout_ok=head==BASELINE and tree==TREE and sorted(actual,key=lambda x:x["path"])==sorted(expected,key=lambda x:x["path"]) and not status and not bad_paths and not extra_inputs
    checks={"checkout":{"status":"PASS" if checkout_ok else "FAIL","head":head,"tree":tree,"tracked_dirty":bool(status),"tracked_entries":len(entries),"worktree_content_mismatches":bad_paths,"unexpected_untracked":extra_inputs}}
    try: checks["engine"]=engine_check(root,engine)
    except (OSError,ValueError,subprocess.SubprocessError) as exc: checks["engine"]={"status":"FAIL","reason":str(exc)}
    for version in (17,21,25):
        try: checks[f"jdk{version}"]=java_probe((jdks or {}).get(version),version)
        except (OSError,ValueError,subprocess.SubprocessError) as exc: checks[f"jdk{version}"]={"status":"FAIL","reason":str(exc)}
    for rel in REQUIRED_DIRS:
        try: checks[rel]=dependency(root,rel)
        except (OSError,ValueError) as exc: checks[rel]={"status":"FAIL","reason":str(exc)}
    targets={p.name for p in (root/"fabric-bridge/targets").glob("*") if (p/"gradle.properties").is_file()}
    checks["targets"]={"status":"PASS" if targets==set(VERSIONS) else "FAIL","actual":sorted(targets)}
    # Captured dependency digests are not approval/compatibility evidence.
    result="FAIL" if any(x["status"]=="FAIL" for x in checks.values()) else "BLOCKED" if any(x["status"]=="BLOCKED" for x in checks.values()) else "READY_FOR_NATIVE_CAPTURE"
    return {"schema":1,"result":result,"native_gate":"NOT_RUN","checks":checks}


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("--root",type=Path,required=True)
    p.add_argument("--manifest",type=Path,required=True)
    p.add_argument("--engine",type=Path)
    for v in (17,21,25):p.add_argument(f"--jdk{v}",type=Path)
    p.add_argument("--output",type=Path,required=True)
    a=p.parse_args()
    try:
        report=evaluate(a.root,a.manifest,a.engine,{v:getattr(a,f"jdk{v}") for v in (17,21,25)})
    except (OSError,ValueError,KeyError,subprocess.SubprocessError) as exc:
        report={"schema":1,"result":"FAIL","native_gate":"NOT_RUN","error":str(exc)}
    # Exclusive create: never overwrite evidence.
    with a.output.open("x",encoding="utf-8") as f:json.dump(report,f,ensure_ascii=False,indent=2);f.write("\n")
    print(report["result"])
    return 0 if report["result"]=="READY_FOR_NATIVE_CAPTURE" else 2


if __name__=="__main__":raise SystemExit(main())
