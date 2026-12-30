"""Exercise real UE patch generators and Windows entry points on private, disposable copies.

Run with python tools/test_engine_patches.py <pristine UE 5.8.4 tree or zip>.
Requires Git (Git Bash on Windows) and pwsh or Windows PowerShell.
Build.bat, RunUAT and Gradle are recording stubs. No actual engine is built or edited.
"""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile


REPO = Path(__file__).resolve().parents[1]
PATCH = Path("ue-renderer/EnginePatches")
VERSION = "Engine/Build/Build.version"
UE_NAME = "UnrealEngine-5.8.4-release"
BATCH = "Engine/Build/BatchFiles"
BEFORE = {}
AFTER = {}
SOURCE = {}
WIN = os.name == "nt"


def inputs(path):
    for manifest in (REPO / PATCH).glob("*.sha256"):
        target = AFTER if "-applied." in manifest.name else BEFORE
        for line in manifest.read_text().splitlines():
            digest, name = line.split()
            if name in target or not name.startswith("Engine/") or ".." in Path(name).parts:
                raise ValueError(f"Duplicate or invalid path in {manifest}: {name}")
            target[name] = digest
    if not BEFORE.keys() <= AFTER.keys() or not BEFORE:
        raise ValueError("Incomplete engine patch manifests")
    files = [VERSION, *BEFORE]
    if path.is_file():
        with zipfile.ZipFile(path) as z:
            prefix = next(name[:-len(VERSION)] for name in z.namelist()
                          if name.endswith(VERSION) and "__MACOSX" not in name)
            SOURCE.update({f: z.read(prefix + f) for f in files})
    else:
        SOURCE.update({f: (path / f).read_bytes() for f in files})
    for name, data in SOURCE.items():
        SOURCE[name] = data.replace(b"\r\n", b"\n")
        if name in BEFORE and hashlib.sha256(SOURCE[name]).hexdigest() != BEFORE[name]:
            raise ValueError(f"Expected unmodified UE 5.8.4 source: {name}")


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def record(path, name, code=0):
    if WIN:
        text = f'@echo off\r\necho {name} %* >> "%VG_TEST_LOG%"\r\nexit /b {code}\r\n'
    else:
        text = f'#!/bin/sh\necho "{name} $*" >> "$VG_TEST_LOG"\nexit {code}\n'
    write(path, text.encode())
    path.chmod(0o755)


class EnginePatchTest(unittest.TestCase):
    def setUp(self):
        if not SOURCE:
            self.skipTest("Pass a clean engine to test_engine_patches.py")
        folder = tempfile.TemporaryDirectory(prefix="VoxGlint test ")
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.engine = self.root / UE_NAME
        self.project = self.root / "VoxGlint Dev"
        self.installed = self.root / "Epic Games" / "UE_5.8"
        self.log = self.root / "commands"
        self.env = dict(os.environ, ProgramFiles=str(self.root), ProgramData=str(self.root),
                        VG_TEST_LOG=str(self.log), UE_ROOT="", POWERSHELL_TELEMETRY_OPTOUT="1")
        shutil.copytree(REPO / PATCH, self.project / PATCH)
        for name in ("Start-Bridge.ps1", "Package-Renderer.ps1", "Prepare-RendererAssets.ps1", "tools/release/upscaler_runtime.json",
                     "ue-renderer/MinecraftUEViewer.uproject", "ue-renderer/Scripts/Prepare-FrameGenerationPlugins.ps1"):
            write(self.project / name, (REPO / name).read_bytes())
        # The build-order fixture models a project with local template assets already prepared.
        for asset in ("M_McSkyDome", "T_WaterFoamLace", "T_WaterFoamMicro", "M_EpicCloudLayers",
                      "MI_EpicCloudLayers", "M_McStockCloudVolume", "MI_McStockCloudVolume",
                      "NS_McUnderwaterPlankton", "NS_McWaterBubbles", "NS_McWaterfallMist",
                      "NS_McRainCrown", "NS_McWaterEntrySplash"):
            write(self.project / "ue-renderer/Content/Bridge" / (asset + ".uasset"), b"existing")
        record(self.project / "fabric-bridge/gradlew.bat", "gradle")
        for engine in (self.engine, self.installed):
            record(engine / BATCH / "Build.bat", "build")
            record(engine / BATCH / "RunUAT.bat", "uat", 41)
            write(engine / "Engine/Source/ThirdParty/Licenses/notice.txt", b"test")
            for exe in ("UnrealEditor", "ShaderCompileWorker", "UnrealPak"):
                write(engine / f"Engine/Binaries/Win64/{exe}.exe", b"existing")
        write(self.installed / "Engine/Build/InstalledBuild.txt", b"")
        self.seed()
        if WIN:
            git = Path(shutil.which("git.exe")).parent
            self.bash = next(folder / "bin/bash.exe" for folder in (git.parent, git.parent.parent)
                             if (folder / "bin/bash.exe").is_file())
        else:
            # Exercise the same discovery logic with the usual Git for Windows layout.
            cmd = self.root / "Git/cmd"
            cmd.mkdir(parents=True)
            (cmd / "git.exe").symlink_to(shutil.which("git"))
            self.bash = self.root / "Git/bin/bash.exe"
            self.bash.parent.mkdir()
            self.bash.symlink_to(shutil.which("bash"))
            self.env["PATH"] = str(cmd) + os.pathsep + self.env["PATH"]

    def seed(self, ending=b"\r\n"):
        for name, data in SOURCE.items():
            write(self.engine / name, data.replace(b"\n", ending))

    def command(self, args, fail=False):
        proc = subprocess.run(args, cwd=self.project, env=self.env, capture_output=True,
                              text=True, errors="replace", timeout=90)
        output = proc.stdout + proc.stderr
        self.assertEqual(proc.returncode != 0, fail, output)
        return output

    def apply(self, fail=False):
        return self.command([str(self.bash), "--noprofile", "--norc", (PATCH / "Apply.sh").as_posix(),
                             self.engine.as_posix()], fail)

    def check_output(self, ending=b"\r\n"):
        for name, digest in AFTER.items():
            data = (self.engine / name).read_bytes()
            normalized = data.replace(b"\r\n", b"\n")
            self.assertEqual(digest, hashlib.sha256(normalized).hexdigest(), name)
            if name in BEFORE:
                self.assertEqual(data, normalized.replace(b"\n", ending), name)

    def snapshot(self):
        return {f: (f.stat().st_mtime_ns, f.read_bytes()) for f in self.engine.rglob("*") if f.is_file()}

    def test_lf_and_repeat(self):
        self.seed(b"\n")
        self.apply()
        self.check_output(b"\n")
        saved = self.snapshot()
        self.apply()
        self.assertTrue(saved == self.snapshot())

    def test_crlf_git(self):
        self.command(["git", "init", "-q", str(self.engine)])
        self.command(["git", "-C", str(self.engine), "config", "core.autocrlf", "true"])
        self.command(["git", "-C", str(self.engine), "add", "Engine"])
        index = ["git", "-C", str(self.engine), "write-tree"]
        saved = self.command(index)
        self.apply()
        self.check_output()
        self.assertEqual(saved, self.command(index))

    def test_late_conflict_never_writes_earlier_groups(self):
        victim = "Engine/Shaders/Private/Lumen/LumenSceneLighting.usf"
        write(self.engine / victim, SOURCE[victim] + b"// local edit")
        saved = self.snapshot()
        self.assertIn("differ from both", self.apply(fail=True))
        self.assertTrue(saved == self.snapshot())

    def test_invalid_generated_file(self):
        template = self.project / PATCH / "ColoredTransmission.ush.in"
        template.write_bytes(template.read_bytes() + b"// change\n")
        saved = self.snapshot()
        self.assertIn("failed verification", self.apply(fail=True))
        self.assertTrue(saved == self.snapshot())

    def test_resume_after_complete_group(self):
        self.apply()
        colored = self.engine / "Engine/Source/Runtime/Renderer/Private/LightRendering.cpp"
        old = colored.stat().st_mtime_ns
        manifest = self.project / PATCH / "UE-5.8.4-lumen-card-cull.sha256"
        for line in manifest.read_text().splitlines():
            name = line.split()[1]
            write(self.engine / name, SOURCE[name].replace(b"\n", b"\r\n"))
        self.apply()
        self.check_output()
        self.assertEqual(colored.stat().st_mtime_ns, old)

    def powershell(self, invocation, fail=False):
        self.log.write_text("")
        ps = shutil.which("pwsh") or shutil.which("powershell")
        self.assertIsNotNone(ps, "Install PowerShell to exercise Windows entry points")
        # Exercise the resolver separately. Never run a build in an unrelated UE tree.
        script = ("$ErrorActionPreference='Stop'; function Get-NetTCPConnection {};"
                  f" $env:UE_ROOT='../{UE_NAME}'; " + invocation)
        output = self.command([ps, "-NoProfile", "-NonInteractive", "-Command", script], fail)
        lines = self.log.read_text(errors="replace").splitlines()
        order = [s.split()[1] if s.startswith("build ") else s.split()[0] for s in lines]
        return order, output

    def test_source_beats_installed(self):
        order, _ = self.powershell(
            ". ./ue-renderer/EnginePatches/Initialize-SourceEngine.ps1; "
            "if ((Resolve-VoxGlintEngine '') -ne (Resolve-Path $env:UE_ROOT).Path) { throw 'wrong engine' }")
        self.assertFalse(order)

    def test_incremental_even_with_existing_binaries(self):
        for startup in ("./Start-Bridge.ps1", "./Start-Bridge.ps1 -Build"):
            order, _ = self.powershell(startup)
            self.check_output()
            self.assertEqual(order, ["ShaderCompileWorker", "UnrealEditor", "MinecraftUEViewerEditor", "gradle"])
            self.assertIn("MinecraftUEViewerEditor Win64 Development", self.log.read_text())
            self.assertIn("VoxGlint Dev", self.log.read_text())

    def test_fresh_dependencies_before_first_compile(self):
        (self.engine / "Engine/Binaries/Win64/UnrealEditor.exe").unlink()
        setup = self.engine / "Engine/Binaries/DotNET/GitDependencies/win-x64/GitDependencies.exe"
        if WIN:
            # A shebang script cannot stand in for a Windows .exe. Compile the
            # recorder inside this disposable fixture, never in the engine tree.
            from architecture.portable_cpp import compile_contract
            source = setup.with_suffix(".cpp")
            write(source, br'''
#include <windows.h>
#include <filesystem>
#include <fstream>
int main(int argc, char** argv) {
    wchar_t path[32768];
    DWORD n = GetEnvironmentVariableW(L"VG_TEST_LOG", path, 32768);
    if (!n || n >= 32768 || argc != 2) return 1;
    std::ofstream log(std::filesystem::path(path), std::ios::app);
    log << "setup " << argv[1] << std::endl;
    return log ? 0 : 2;
}
''')
            self.assertEqual(compile_contract(source, source.parent), setup)
        else:
            record(setup, "setup")
        order, _ = self.powershell("./Package-Renderer.ps1", fail=True)
        self.assertEqual(order, ["setup", "ShaderCompileWorker", "UnrealEditor", "UnrealPak",
                                 "MinecraftUEViewerEditor", "uat"])
        self.assertEqual(self.log.read_text().splitlines()[0].strip(), "setup --prompt")
        self.check_output()

    def test_new_file_conflict(self):
        write(self.engine / "Engine/Shaders/Private/ColoredTransmission.ush", b"local file")
        saved = self.snapshot()
        self.assertIn("Conflicting file", self.apply(fail=True))
        self.assertTrue(saved == self.snapshot())

    def test_installed_packaging_leaves_source_alone(self):
        saved = self.snapshot()
        order, _ = self.powershell("./Package-Renderer.ps1 -EngineRoot '../Epic Games/UE_5.8'", fail=True)
        self.assertEqual(order, ["uat"])
        self.assertTrue(saved == self.snapshot())

    def test_explicit_installed_fallback(self):
        for flag, expected in (("", ["gradle"]), (" -Build", ["MinecraftUEViewerEditor", "gradle"])):
            order, output = self.powershell("./Start-Bridge.ps1 -EngineRoot '../Epic Games/UE_5.8'" + flag)
            self.assertEqual(order, expected)
            self.assertIn("installed engine", output)
        self.assertFalse((self.engine / "Engine/Shaders/Private/ColoredTransmission.ush").exists())
        order, _ = self.powershell("./Start-Bridge.ps1 -EngineRoot '../missing'", fail=True)
        self.assertFalse(order)

    def test_package_compiles_tools_before_uat_and_restores_descriptor(self):
        project = self.project / "ue-renderer/MinecraftUEViewer.uproject"
        original = project.read_bytes()
        # RunUAT returns 41 by design. A real Shipping package is outside this test.
        order, output = self.powershell("./Package-Renderer.ps1", fail=True)
        self.assertIn("41", output)
        self.assertEqual(order, ["ShaderCompileWorker", "UnrealEditor", "UnrealPak", "MinecraftUEViewerEditor", "uat"])
        self.assertIn("-clientconfig=Shipping -build -cook", self.log.read_text())
        self.assertEqual(project.read_bytes(), original)
        self.check_output()

    def test_failed_patch_blocks_launch_and_package(self):
        write(self.engine / VERSION, b'{"MajorVersion": 4}')
        for entry in ("./Start-Bridge.ps1", "./Package-Renderer.ps1"):
            order, output = self.powershell(entry, fail=True)
            self.assertEqual(order, [])
            self.assertIn("Engine patch check failed", output)

    def test_failed_compile_stops_before_launch(self):
        record(self.engine / BATCH / "Build.bat", "build", 9)
        order, output = self.powershell("./Start-Bridge.ps1", fail=True)
        self.assertIn("Failed to build ShaderCompileWorker", output)
        self.assertEqual(order, ["ShaderCompileWorker"])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    inputs(Path(sys.argv.pop(1)))
    unittest.main()
