"""Portable candidate/legacy preset test using actual Fabric settings sources.

Test-only adapters for external logging and instance path IO. No MC/Fabric
runtime, screen, renderer, engine or networking is initialized.
"""
from pathlib import Path
import argparse
import shutil
import subprocess
import tempfile

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root",type=Path,default=Path(__file__).resolve().parents[2])
    parser.add_argument("--settings-source",type=Path,help="Optional actual fixed source dir for isolated patch trial")
    args=parser.parse_args()
    settings=args.settings_source or args.root/"fabric-bridge/src/main/java/dev/minecraftue/bridge"
    math_source=(args.settings_source/"BridgeMath.java" if args.settings_source else args.root/"fabric-bridge/src/core/java/dev/minecraftue/bridge/BridgeMath.java")
    policy=args.root/"fabric-bridge/src/main/java/dev/minecraftue/bridge/VoxGlintPresetPolicy.java"
    tests=Path(__file__).parent/"PresetPolicyParity.java"
    with tempfile.TemporaryDirectory() as temporary:
        root=Path(temporary)
        stubs={
            "org/slf4j/Logger.java":"package org.slf4j; public interface Logger { void warn(String s, Throwable t); }",
            "com/mojang/logging/LogUtils.java":"""package com.mojang.logging; public final class LogUtils {
                public static org.slf4j.Logger getLogger() { return (message,error)->{}; }}""",
            "dev/minecraftue/bridge/BridgeSettings.java":"""package dev.minecraftue.bridge;
                import java.nio.file.*; import java.io.IOException;
                final class BridgeSettings {
                    static final String QUALITY_FILE = "minecraftue-quality.txt";
                    static Path instanceFile(String name) { throw new AssertionError("unexpected instance IO: " + name); }
                    static String readText(Path path) throws IOException { return Files.readString(path); }
                    static void write(Path path,String content) throws IOException { Files.writeString(path,content); }
                }""",
        }
        generated=[]
        for rel,source in stubs.items():
            dst=root/rel
            dst.parent.mkdir(parents=True,exist_ok=True)
            dst.write_text(source,encoding="utf-8")
            generated.append(dst)
        classes=root/"classes"
        classes.mkdir()
        javac=[shutil.which("javac")] if shutil.which("javac") else [shutil.which("java"),"-m","jdk.compiler/com.sun.tools.javac.Main"]
        if not javac[0]:
            raise SystemExit("Java 21+ compiler required")
        subprocess.run([*javac,"-encoding","UTF-8","-d",str(classes),
                        *map(str,generated),str(settings/"BridgeGraphicsSettings.java"),
                        str(settings/"BridgeQuality.java"),str(math_source),str(policy),str(tests)],check=True)
        subprocess.run([shutil.which("java"),"-cp",str(classes),
                        "dev.minecraftue.bridge.PresetPolicyParity",str(root)],check=True)

if __name__=="__main__":
    main()
