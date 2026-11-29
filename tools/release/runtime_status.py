"""Effective-settings fields shared by the RC2 Shipping and Minecraft smoke tests."""

import re


CLIPMAP_DEFAULTS = {
    "mcue.Clipmap.Enabled": 1,
    "mcue.Clipmap.AutoLoad": 1,
    "mcue.Clipmap.Radius": 128,
    "mcue.Clipmap.LoadBudget": 1,
    "mcue.Clipmap.Quality": 1,
    "mcue.Clipmap.CustomDensityPercent": 100,
    "mcue.Clipmap.CustomMaxVoxelSize": 16,
}
FEATURE_DEFAULTS = {
    "mcue.LightingLod.Enabled": 1,
    "r.VoxGlint.End.SupernovaEnable": 1,
    **CLIPMAP_DEFAULTS,
}


def read_status(path):
    text = path.read_text(encoding="utf-8-sig")
    return text, dict(re.findall(r"([\w.]+)=([^\s]+)", text))


def matches_status(fields, expected):
    return all(fields.get(key) == str(value) for key, value in expected.items())


def require(fields, **expected):
    mismatch = {key: (value, fields.get(key)) for key, value in expected.items() if fields.get(key) != str(value)}
    if mismatch:
        raise RuntimeError(f"Unexpected effective settings (expected, actual): {mismatch}")
