"""Build one C++17 contract in its scratch directory, including MSVC objects."""
import os
from pathlib import Path
import shutil
import subprocess


def compile_contract(source: Path, include: Path, *, optimized=False, extra=(),
                     definitions=()) -> Path:
    compiler = shutil.which("g++") or shutil.which("clang++") or shutil.which("cl.exe")
    if not compiler:
        raise RuntimeError("Use a Visual Studio developer shell, GCC, or Clang")
    scratch = source.parent
    msvc = Path(compiler).name.lower() == "cl.exe"
    binary = source.with_suffix(".exe" if os.name == "nt" else ".out")
    if msvc:
        args = ["/nologo", "/std:c++17", "/EHsc", "/utf-8", "/W4", "/WX", "/UNDEBUG",
                "/O2" if optimized else "/Od", f"/I{scratch}", f"/I{include}",
                *(f"/D{flag}" for flag in definitions), f"/Fe:{binary}"]
    else:
        args = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                "-O2" if optimized else "-O0", "-I", scratch, "-I", include,
                *(f"-D{flag}" for flag in definitions), "-o", binary]
    subprocess.run([compiler, *args, source, *extra], cwd=scratch, check=True)
    return binary
