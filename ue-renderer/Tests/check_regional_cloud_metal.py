"""Run the regional cloud shader on macOS without UnrealEditor.

UE_ROOT=/path/to/UE_5.8 python3 ue-renderer/Tests/check_regional_cloud_metal.py
Exit 0 = pass, 1 = failure, 130 = cancelled. No third-party Python packages.
"""

import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def read_lattice():
    data = (HERE.parent / "Content/CloudStudy/T_CloudValueLattice.uasset").read_bytes()
    # UE Core/Private/Compression/CompressedBuffer.cpp FHeader, network byte order.
    # Accept only the existing single uncompressed G8 volume, never guess an offset.
    header = struct.Struct(">4s4xB3xIQQ32x")
    start = data.find(bytes.fromhex("b7756362"))
    if start >= 0 and start + header.size <= len(data):
        _, method, blocks, raw, packed = header.unpack_from(data, start)
        if (method, blocks, raw, packed) == (0, 1, 64**3, 64**3 + header.size) and start + packed <= len(data):
            return data[start + header.size:start + packed]
    raise ValueError("Expected an uncompressed 64³ G8 lattice. Check the asset and UE header format.")


def run():
    if sys.platform != "darwin":
        raise RuntimeError("macOS with a Metal device is required.")
    if len(sys.argv) > 1:
        raise ValueError(__doc__)
    root = Path(os.environ.get("UE_ROOT", "~/Downloads/UnrealEngine-5.8.4-release")).expanduser().resolve()
    sc = root / "Engine/Binaries/ThirdParty/ShaderConductor/Mac"
    if not (sc / "ShaderConductorCmd").is_file():
        raise FileNotFoundError("Set UE_ROOT to a UE installation containing ShaderConductorCmd.")
    with tempfile.TemporaryDirectory(prefix="vg-cloud-") as temp:
        folder = Path(temp)
        (folder / "lattice.r8").write_bytes(read_lattice())
        for stage, entry, name in [("ps", "Main", "ps"), ("cs", "SampleGrid", "cs"), ("cs", "SampleSky", "sky")]:
            subprocess.run([sc / "ShaderConductorCmd", "-I", "RegionalCloud.hlsl", "-S", stage, "-E", entry,
                            "-T", "msl_macos", "-O", folder / (name + ".metal")],
                           cwd=HERE, env=dict(os.environ, DYLD_LIBRARY_PATH=str(sc)), check=True)
            if stage == "cs":
                # ShaderConductor renumbers live bindings. A kernel without a
                # constant read would write into the tiny input block at b0.
                source = (folder / (name + ".metal")).read_text()
                if "RegionalCloudControl [[buffer(0)]]" not in source or "Samples [[buffer(1)]]" not in source:
                    raise ValueError(f"Unexpected Metal buffer layout for {entry}")
        subprocess.run(["xcrun", "clang++", "-std=c++17", "-O2", "-fobjc-arc", "-framework", "Foundation",
                        "-framework", "Metal", HERE / "RegionalCloudMetal.mm", "-o", "check"], cwd=folder, check=True)
        subprocess.run([folder / "check"], cwd=folder, check=True)


if __name__ == "__main__":
    try:
        run()
    except KeyboardInterrupt:
        sys.exit(130)
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        if getattr(error, "returncode", 0) in (-2, 130):
            sys.exit(130)
        sys.exit(f"Regional cloud check failed: {error}")
