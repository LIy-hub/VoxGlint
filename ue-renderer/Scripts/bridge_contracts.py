"""Resolve Fabric contract outputs for the Minecraft client used by a replay."""

import json
from pathlib import Path
import re
from zipfile import ZipFile


def contract_root(client=None):
    bridge = Path(__file__).resolve().parents[2] / "fabric-bridge"
    if client is None:
        properties = (bridge / "gradle.properties").read_text(encoding="utf-8")
        version, = re.findall(r"^minecraft_version\s*=\s*(\S+)$", properties, re.MULTILINE)
    else:
        with ZipFile(client) as archive:
            version = json.loads(archive.read("version.json"))["id"]
    if not re.fullmatch(r"\d+\.\d+(?:\.\d+)?", version) or not (bridge / "targets" / version / "gradle.properties").is_file():
        raise ValueError(f"No Fabric target for Minecraft {version}")
    return bridge / ("build" if version == "26.2" else f"build-mc{version}") / "tmp"
