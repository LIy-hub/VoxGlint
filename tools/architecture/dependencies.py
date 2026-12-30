#!/usr/bin/env python3
"""Conservative lexical architecture inventory; not a C++ semantic analyser."""
from __future__ import annotations
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import sys
import subprocess

BASELINE = "ef956056f5e521341ee90e022f8057ef6e52989f"
SCOPE = "ue-renderer/Source/MinecraftUEViewer"
SCHEMA = 1
BASELINE_TREE = "2ccb8f51245aac69174638661a09caaa22bcf750"
BASELINE_REPORT_SHA256 = "02b53dd2184ad17a83cde951a27bc95a428ca3ab2dc4bec3e81f32d194aba0e6"
# This is an explicit baseline classification, not a suffix-based escape hatch.
TEST_FILES = frozenset("""
BridgeApiLightsTests.cpp BridgeAtlasContractTests.cpp BridgeClipmapMaterialTests.cpp
BridgeDirtyChunkTests.cpp BridgeMotionTests.cpp BridgeNearPipelineTests.cpp
BridgePerfCommandTests.cpp BridgeScenePresentationTests.cpp BridgeVoxelTests.cpp
BridgeWaterGridTests.cpp BridgeWaterHandoffTest.cpp BridgeWave1ProtocolTests.cpp
""".split())
PROBE_FILES = frozenset(["BridgeWeatherProbe.cpp", "BridgeWeatherProbe.h"])
# UE entry-point adapters are classified separately but still counted/guarded.
ADAPTER_FILES = frozenset(["BridgeGameMode.cpp", "BridgeGameMode.h", "BridgeViewportClient.cpp", "BridgeViewportClient.h"])
TEST_FRIENDS = frozenset(["FBridgeWave1AuxChannelTest", "FNearBridgeQueuedMaskTest"])
PROBE_FRIENDS = frozenset(["PollBridgeWeatherProbe"])
# Common UE/C++ mutation operations. Unknown method calls and aliases are not proven safe.
MUTATORS = frozenset("""
Add AddDefaulted AddDefaulted_GetRef AddUnique Append Empty Reset Remove RemoveAt
RemoveAtSwap RemoveSingle RemoveSingleSwap RemoveAll RemoveAllSwap SetNum SetNumZeroed
SetNumUninitialized Reserve Shrink Sort StableSort Insert Pop Push Emplace
Emplace_GetRef FindOrAdd Init SetBit Clear Set ResetToDefault MoveTemp
SetScalarParameterValue SetVectorParameterValue SetTextureParameterValue
SetScalarParameterValueByInfo SetVectorParameterValueByInfo SetTextureParameterValueByInfo
SetMaterial SetVisibility SetHiddenInGame SetIntensity SetLightColor SetWorldLocation
SetWorldRotation SetWorldTransform SetRelativeLocation SetRelativeRotation SetRelativeTransform
SetComponentTickEnabled SetCastShadow SetMobility SetActorLocation SetActorRotation
DestroyComponent RegisterComponent UnregisterComponent UpdateResource
SetValue SetData AddRef Release ResetHistory Invalidate
""".split())
TOKEN = re.compile(r'[A-Za-z_]\w*|(?:\+\+|--|->|::|<<=|>>=|[+*/%&|^<>=!-]=|&&|\|\|)|[^\s]')
IDENT = re.compile(r'^[A-Za-z_]\w*$')
CPP = re.compile(r'\.(?:h|hh|hpp|hxx|cpp|cc|cxx|inl|ipp)$', re.I)
LITERAL = re.compile(r'''
    (?P<raw>(?:u8|u|U|L)?R"(?P<delim>[^\s()\\]{0,16})\(.*?\)(?P=delim)")
  | (?P<line>//(?:\\\r?\n|[^\n])*)
  | (?P<block>/\*.*?\*/)
  | (?P<str>(?:u8|u|U|L)?"(?:\\.|[^"\\\n])*")
  | (?P<char>(?:u8|u|U|L)?'(?:\\.|[^'\\\n])*')
''', re.S | re.X)
VIEWER_TOKEN = re.compile(r'\bABridgeViewer\b')
FRIEND = re.compile(r'\bfriend\s+([^;{}]+);')
INCLUDE = re.compile(r'(?m)^[ \t]*#\s*include\s*[<"]([^">\n]+)[">]')
MATERIAL = re.compile(r'\b(?:Set(?:Scalar|Vector|Texture)ParameterValue(?:ByInfo)?|SetMaterial)\b(?=\s*\()')
# known UE macro names that appear at the top level of the viewer declaration.
MACRO = re.compile(r'^(?:U(?:PROPERTY|FUNCTION|CLASS|STRUCT|ENUM|INTERFACE)|GENERATED_BODY)\s*\(')

def mask(text: str, *, comments_only=False) -> str:
    def repl(m):
        if comments_only and m.lastgroup not in {"line", "block"}:
            return m.group()
        return ''.join('\n' if ch == '\n' else ' ' for ch in m.group())
    return LITERAL.sub(repl, text)

def canonical(s: str) -> str:
    return ' '.join(TOKEN.findall(s))

def git_blob(raw: bytes) -> str:
    return hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()

def classify(path: str) -> str:
    name = Path(path).name
    if name in TEST_FILES:
        return "test"
    if name in PROBE_FILES:
        return "development_probe"
    if name in ADAPTER_FILES:
        return "host_adapter"
    if name == "BridgeViewer.h":
        return "host_declaration"
    return "production"

def line_at(s: str, index: int) -> int:
    return s.count("\n", 0, index) + 1

def context(s: str, pos: int) -> str:
    start = s.rfind("\n", 0, pos) + 1
    end = s.find("\n", pos)
    return canonical(s[start:len(s) if end < 0 else end].strip())

def top_level_viewer_fields(header: str) -> dict[str, int]:
    """Top-level line-based declaration candidates; nested members excluded."""
    code = mask(header)
    start = re.search(r'\bclass\s+ABridgeViewer\b[^;{]*\{', code)
    if not start:
        raise ValueError("ABridgeViewer class definition not found")
    depth = 1
    fields = {}
    offset = start.end()
    pending_nested = False
    paren_depth = 0
    for ln, line in enumerate(code[offset:].splitlines(), start=line_at(code, offset)):
        before = depth
        before_paren = paren_depth
        depth += line.count("{") - line.count("}")
        paren_depth += line.count("(") - line.count(")")
        stripped = line.strip()
        if before == 1 and re.match(r'(?:struct|class|enum)\s+', stripped):
            pending_nested = True
            continue
        if before == 2 and depth == 1 and pending_nested:
            m = re.match(r'}\s*(\w+)\s*;', stripped)
            if m:
                fields[m.group(1)] = ln
            pending_nested = False
        if before != 1 or depth != 1 or before_paren != 0 or paren_depth != 0 or not stripped.endswith(";"):
            continue
        if stripped.startswith(("#", "friend ", "using ", "typedef ", "return ", "static_assert(", "struct ", "class ", "enum ")) or MACRO.match(stripped):
            continue
        # Split comma declarations outside template/initializer/bracket nesting.
        # First declarator has a type. Parenthesized first declarators are skipped
        # unless parentheses occur only in an initializer.
        cleaned = stripped[:-1]
        segs, stack, seg, initialized = [], [], "", False
        for token in TOKEN.findall(cleaned):
            if token == "=" and not stack:
                initialized = True
            if token == "<" and not initialized:
                stack.append(">")
            elif token in ("(", "[", "{"):
                stack.append({"(":")", "[":"]", "{":"}"}[token])
            elif stack and token == stack[-1]:
                stack.pop()
            elif token == "," and not stack:
                segs.append(seg)
                seg, initialized = "", False
                continue
            seg += (" " if seg else "") + token
        segs.append(seg)
        for i, segment in enumerate(segs):
            decl = re.split(r'\s(?:=|\{)\s', segment, maxsplit=1)[0]
            decl = re.sub(r'\s\[.*?\s\]', '', decl)
            if '(' in decl or ')' in decl:
                continue
            match = re.search(r'\b([A-Za-z_]\w*)$', decl)
            if match and (i or re.search(r'\w.*\s', decl[:match.start()])):
                fields[match.group(1)] = ln
        if depth == 0:
            break
    return fields

def scan_file(path: str, source: str, fields: dict[str, int]):
    code = mask(source)
    commented = mask(source, comments_only=True)
    rows = []
    role = classify(path)
    def add(kind, symbol, start, detail=None, override_role=None):
        rows.append({"path":path,"role":override_role or role,"kind":kind,"symbol":symbol,
                     "line":line_at(source,start),"context":context(code,start) if detail is None else detail})
    for m in INCLUDE.finditer(commented):
        if not re.search(r"#\s*include", code[m.start():m.start(1)]):
            continue
        if Path(m.group(1).replace("\\", "/")).name == "BridgeViewer.h":
            add("viewer_include", "BridgeViewer.h", m.start(1), m.group(1))
    # Preserve all token uses: signatures, forward declarations, definitions, and
    # template arguments. Member implementations are separately classified.
    for m in VIEWER_TOKEN.finditer(code):
        tail = code[m.end():]
        before = code[max(0,m.start()-40):m.start()]
        if re.match(r'\s*::', tail):
            kind = "viewer_member_definition_or_reference"
        elif re.match(r'\s*;', tail) and re.search(r'\b(?:class|struct)\s*$',before):
            kind = "viewer_forward_declaration"
        else:
            kind = "viewer_type_reference"
        add(kind,"ABridgeViewer",m.start())
    if Path(path).name == "BridgeViewer.h":
        for m in FRIEND.finditer(code):
            decl = canonical(m.group(1))
            words = re.findall(r'\b\w+\b', m.group(1))
            friend_name = words[-1] if words and words[0] in {"class","struct"} else (re.search(r'(\w+)\s*\(', m.group(1)).group(1) if re.search(r'(\w+)\s*\(',m.group(1)) else decl)
            friend_role = "test" if friend_name in TEST_FRIENDS else ("development_probe" if friend_name in PROBE_FRIENDS else "production")
            add("viewer_friend", friend_name, m.start(), decl, friend_role)
        # Expose possible mutable getters (const reference/pointer are distinct).
        for ln, line in enumerate(code.splitlines(),1):
            if line.strip() == "private:": break
            m = re.search(r'^\s*(?!const\b)(\w[^;{}]*?)([&*])\s*(\w+)\s*\(', line)
            if m and not m.group(1).rstrip().endswith("const"):
                add("possible_mutable_query",m.group(3),sum(len(x)+1 for x in code.splitlines()[:ln-1]),canonical(line))
    field_pattern = re.compile(r'\b(?:' + '|'.join(re.escape(x) for x in sorted(fields, key=len, reverse=True)) + r')\b') if fields else None
    viewer_context = bool(VIEWER_TOKEN.search(code) or any(r["kind"] == "viewer_include" for r in rows))
    if viewer_context and field_pattern:
        # Assignment of fields, indexed/nested writes, increment/decrement,
        # and calls on containers/components. Conservative: unqualified local
        # shadowing and same-spelled members of other objects may be reported.
        suffix = re.compile(r'(?:\s*(?:\.|->)\s*\w+|\s*\[[^\]\n]*\])*')
        assignment = re.compile(r'\s*(?:=(?!=)|\+=|-=|\*=|/=|%=|&=|\|=|\^=|<<=|>>=|\+\+|--)')
        method = re.compile(r'\s*\(')
        for m in field_pattern.finditer(code):
            if Path(path).name == "BridgeViewer.h" and line_at(code,m.start()) == fields[m.group()]:
                continue
            tail = code[m.end():]
            suffix_m = suffix.match(tail)
            chain = suffix_m.group()
            rest = tail[suffix_m.end():]
            prefix = code[max(0,m.start()-16):m.start()]
            if assignment.match(rest) or re.search(r'(?:\+\+|--)\s*$',prefix):
                add("field_write_candidate", m.group(),m.start())
            elif method.match(rest) and chain:
                called = re.findall(r'\w+', chain)[-1]
                if called in MUTATORS:
                    add("field_mutator_candidate",m.group(),m.start())
                else:
                    add("field_method_candidate",m.group(),m.start())
            # Explicit member access is a separate edge even if it is only a read.
            if re.search(r'(?:\.|->)\s*$',prefix):
                add("explicit_field_access_candidate",m.group(),m.start())
    for m in MATERIAL.finditer(code):
        # Retain literal parameter strings; they are important for material ownership.
        add("material_write_candidate",m.group(),m.start(),context(commented,m.start()))
    return rows


def verify_git_tree(tree):
    """Verify all recursive Git tree object identities from path/mode/blob metadata."""
    if not isinstance(tree,dict) or tree.get("truncated") is not False or not isinstance(tree.get("tree"),list):
        raise ValueError("expected tree must be complete Git recursive-tree JSON")
    sha_re = re.compile(r"^[0-9a-f]{40}$")
    modes = {"040000":"tree","100644":"blob","100755":"blob","120000":"blob","160000":"commit"}
    entries, children = {}, defaultdict(list)
    for x in tree["tree"]:
        if not isinstance(x,dict):
            raise ValueError("invalid Git tree entry")
        path, mode, kind, sha = (x.get(k) for k in ("path","mode","type","sha"))
        if not all(isinstance(v,str) for v in (path,mode,kind,sha)):
            raise ValueError("invalid Git tree entry")
        if (not path or "\0" in path or any(p in ("",".","..") for p in path.split("/"))
                or path in entries or modes.get(mode) != kind or not sha_re.fullmatch(sha)):
            raise ValueError("invalid or duplicate Git tree entry")
        entries[path] = (mode,kind,sha)
        parent, _, name = path.rpartition("/")
        children[parent].append((name,mode,kind,sha))
    for path in children:
        if path and (path not in entries or entries[path][1] != "tree"):
            raise ValueError("missing or invalid parent Git tree entry")
    def tree_hash(path):
        ordered = sorted(children[path],key=lambda item:(item[0]+("/" if item[2]=="tree" else "")).encode("utf-8"))
        body = b"".join((mode.lstrip("0")+" "+name+"\0").encode("utf-8")+bytes.fromhex(sha)
                         for name,mode,kind,sha in ordered)
        return hashlib.sha1(b"tree "+str(len(body)).encode()+b"\0"+body).hexdigest()
    # The entry hashes used by each parent were independently recomputed for
    # every child directory; omitted/extra files cannot hide behind truncated=false.
    for path, (_,kind,sha) in entries.items():
        if kind == "tree" and tree_hash(path) != sha:
            raise ValueError(f"Git subtree identity mismatch: {path}")
    if tree_hash("") != tree.get("sha"):
        raise ValueError("Git root tree identity mismatch")


def inventory(root: Path, *, revision: str, expected_tree=None):
    root = root.resolve()
    scoped = root / SCOPE
    header = scoped / "Private/BridgeViewer.h"
    if not header.is_file() or header.is_symlink():
        raise ValueError(f"missing regular viewer header {header}")
    files = sorted(p for p in scoped.rglob("*") if p.is_file() and CPP.search(p.name))
    if not files:
        raise ValueError("empty C++ source scope")
    if any(p.is_symlink() or not p.resolve().is_relative_to(scoped.resolve()) for p in files):
        raise ValueError("symlinked source path is not a valid audit input")
    fields = top_level_viewer_fields(header.read_text(encoding="utf-8"))
    if not fields:
        raise ValueError("no Viewer fields found")
    rows, manifest, include_graph = [], {}, {}
    names = defaultdict(list)
    for file in files:
        names[file.name].append(file.relative_to(root).as_posix())
    for p in files:
        name = p.relative_to(root).as_posix()
        raw = p.read_bytes()
        source = raw.decode("utf-8")
        manifest[name] = git_blob(raw)
        rows.extend(scan_file(name,source,fields))
        code = mask(source)
        includes = []
        for m in INCLUDE.finditer(mask(source,comments_only=True)):
            if not re.search(r"#\s*include",code[m.start():m.start(1)]):
                continue
            inc = m.group(1)
            local = names.get(Path(inc.replace("\\","/")).name,[])
            includes.append({"line":line_at(source,m.start(1)),"include":inc,
                             "module_candidates":local})
        include_graph[name] = includes
    if expected_tree is not None:
        if revision == BASELINE and expected_tree.get("sha") != BASELINE_TREE:
            raise ValueError("fixed baseline Git tree identity mismatch")
        if not re.fullmatch(r"[0-9a-f]{40}", str(expected_tree.get("sha", ""))):
            raise ValueError("invalid expected Git tree identity")
        verify_git_tree(expected_tree)
        source_map = expected_tree["tree"]
        expected = {x["path"]:x["sha"] for x in source_map if x["type"]=="blob"
                    and x["path"].startswith(SCOPE+"/") and CPP.search(x["path"])}
        if expected != manifest:
            missing = sorted(set(expected)-set(manifest))
            added = sorted(set(manifest)-set(expected))
            changed = sorted(p for p in set(expected)&set(manifest) if expected[p] != manifest[p])
            raise ValueError(f"source tree mismatch missing={missing}, added={added}, changed={changed}")
    rows.sort(key=lambda r:(r["path"],r["line"],r["kind"],r["symbol"],r["context"]))
    return {"schema":SCHEMA,"revision":revision,"scope":SCOPE,
            "source_tree_verified":expected_tree is not None,
            "source_tree":expected_tree.get("sha") if expected_tree else None,
            "source_files":manifest,"viewer_field_candidates":fields,
            "include_graph":include_graph,
            "counts_by_kind":dict(sorted(Counter(r["kind"] for r in rows).items())),
            "counts_by_role":dict(sorted(Counter(r["role"] for r in rows).items())),
            "rows":rows}

def key(row):
    return tuple(row[k] for k in ("path","role","kind","symbol","context"))

def check(baseline, candidate):
    """Allow removals only. Source moves require deliberate review/new baseline policy."""
    if baseline.get("schema") != SCHEMA or candidate.get("schema") != SCHEMA:
        raise ValueError("schema mismatch")
    if baseline.get("scope") != SCOPE or candidate.get("scope") != SCOPE:
        raise ValueError("scope mismatch")
    if (baseline.get("revision") != BASELINE or baseline.get("source_tree_verified") is not True
            or baseline.get("source_tree") != BASELINE_TREE):
        raise ValueError("fixed baseline is not source-tree verified")
    if candidate.get("source_tree_verified") is not True:
        raise ValueError("candidate must be compared against a complete Git tree")
    if not candidate.get("source_files") or not candidate.get("viewer_field_candidates"):
        raise ValueError("empty candidate inventory")
    before = Counter(map(key,baseline["rows"]))
    after = Counter(map(key,candidate["rows"]))
    # Strict monotonicity; moving, changing or adding a guarded edge is an explicit
    # review event. Test/probe/adapter edges are still compared, no automatic exemption.
    return [{"path":k[0],"role":k[1],"kind":k[2],"symbol":k[3],"context":k[4],"added_count":n}
            for k,n in sorted((after-before).items())]

def read_frozen_report(path):
    raw = Path(path).read_bytes()
    if hashlib.sha256(raw).hexdigest() != BASELINE_REPORT_SHA256:
        raise ValueError("fixed baseline report digest mismatch; regenerate from pinned A and compare")
    return json.loads(raw)


def check_commit_binding(root, revision, tree):
    """Bind candidate inventory to the actual checkout commit, not an asserted label."""
    if not re.fullmatch(r"[0-9a-f]{40}", revision):
        raise ValueError("candidate revision must be a complete Git commit SHA")
    def git(*args):
        result = subprocess.run(["git", "-C", str(root), *args], capture_output=True, check=False, timeout=30)
        if result.returncode:
            raise ValueError("candidate requires a Git checkout for commit binding")
        return result.stdout
    top = Path(git("rev-parse", "--show-toplevel").decode().strip()).resolve()
    if top != root.resolve():
        raise ValueError("candidate root is not the checkout root")
    if git("rev-parse", "HEAD").decode().strip() != revision:
        raise ValueError("candidate commit differs from checkout HEAD")
    if git("rev-parse", "HEAD^{tree}").decode().strip() != tree:
        raise ValueError("candidate tree differs from commit tree")
    if git("status", "--porcelain=v1", "--untracked-files=no"):
        raise ValueError("candidate tracked checkout is dirty")


def write_json(obj, output):
    rendered = json.dumps(obj, indent=2, ensure_ascii=False, sort_keys=True) + "\n"
    if output:
        Path(output).write_text(rendered,encoding="utf-8")
    else:
        print(rendered,end="")

def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest="command", required=True)
    for command in ("inventory","check"):
        s = sub.add_parser(command)
        s.add_argument("--root",type=Path,required=True)
        s.add_argument("--revision",required=True)
        s.add_argument("--expected-tree",type=Path,required=command=="check")
        s.add_argument("--output",type=Path)
        if command == "check":
            s.add_argument("--baseline",type=Path,required=True)
            s.add_argument("--source-subset",action="store_true",help="exploratory lexical comparison of source subset; never emits a commit-bound pass")
    a = p.parse_args(argv)
    try:
        inv = inventory(a.root,revision=a.revision,
                        expected_tree=json.loads(a.expected_tree.read_text()) if a.expected_tree else None)
        if a.command == "inventory":
            write_json(inv,a.output)
            return 0
        base = read_frozen_report(a.baseline)
        if not a.source_subset:
            check_commit_binding(a.root,a.revision,inv["source_tree"])
        additions = check(base,inv)
        report = {"status":"fail" if additions else ("source_subset_only" if a.source_subset else "pass"),"additions":additions,
                  "commit_bound":not a.source_subset,
                  "source_tree_verified":inv["source_tree_verified"],"candidate_revision":a.revision,
                  "counts_by_kind":inv["counts_by_kind"]}
        write_json(report,a.output)
        return 1 if additions else (3 if a.source_subset else 0)
    except (ValueError,KeyError,TypeError,OSError,UnicodeError,subprocess.SubprocessError) as e:
        print(f"architecture dependency audit: {e}",file=sys.stderr)
        return 2

if __name__ == "__main__":
    raise SystemExit(main())
