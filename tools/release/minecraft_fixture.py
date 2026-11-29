"""Prepare temporary Minecraft worlds for the RC2 production window checks."""

import gzip
import json
from pathlib import Path
import shutil
import sys


sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "prism_foundry"))
from nbt_anvil import TAG_COMPOUND, TAG_LIST, TAG_STRING, dumps_nbt, loads_nbt, nbt_list


FEATURE_WORLD = "ReleaseSmoke"
DISCONNECT_WORLD = "ReleaseDisconnect"
PACK = "voxglint-rc2-smoke"
OVERWORLD_MARKER = "VOXGLINT_RC2_OVERWORLD"
END_MARKER = "VOXGLINT_RC2_END"


def copy_world(source, destination):
    source = source.resolve(strict=True)
    destination = destination.resolve()
    if not (source / "level.dat").is_file() or source.is_relative_to(destination) or destination.is_relative_to(source):
        raise ValueError("Use separate input fixture and test world directories")
    return shutil.copytree(source, destination, ignore=shutil.ignore_patterns("session.lock"))


def write_function(pack, relative, text):
    target = pack / relative
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(text + "\n", encoding="utf-8")


def enable_fixture_pack(save):
    level_file = save / "level.dat"
    name, root = loads_nbt(gzip.decompress(level_file.read_bytes()))
    data = root[1]["Data"][1]
    if "DataPacks" not in data:
        data["DataPacks"] = (TAG_COMPOUND, {})
    packs = data["DataPacks"][1]
    enabled = packs.get("Enabled", (TAG_LIST, (TAG_STRING, ["vanilla"])))[1][1]
    disabled = packs.get("Disabled", (TAG_LIST, (TAG_STRING, [])))[1][1]
    smoke_pack = f"file/{PACK}"
    packs["Enabled"] = nbt_list(TAG_STRING, ["vanilla", smoke_pack])
    # Keep the original datapack files while isolating their scheduled functions from this test.
    other_packs = sorted((set(enabled) | set(disabled)) - {"vanilla", smoke_pack})
    packs["Disabled"] = nbt_list(TAG_STRING, other_packs)
    updated = level_file.with_suffix(".dat.pending")
    updated.write_bytes(gzip.compress(dumps_nbt(root, name), mtime=0))
    updated.replace(level_file)


def prepare_feature_world(source, destination):
    save = copy_world(source, destination)
    pack = save / "datapacks" / PACK
    pack.mkdir(parents=True)
    (pack / "pack.mcmeta").write_text(json.dumps({"pack": {
        "description": "VoxGlint release smoke world", "min_format": [107, 1], "max_format": [107, 1]
    }}) + "\n", encoding="utf-8")
    write_function(pack, "data/minecraft/tags/function/load.json", '{"values":["voxglint_qa:load"]}')
    write_function(pack, "data/voxglint_qa/function/load.mcfunction",
                   "schedule function voxglint_qa:wait_for_player 20t replace")
    write_function(pack, "data/voxglint_qa/function/wait_for_player.mcfunction",
                   "execute unless entity @a run schedule function voxglint_qa:wait_for_player 20t replace\n"
                   "execute as @a[tag=!voxglint_rc2_qa] run function voxglint_qa:overworld")
    write_function(pack, "data/voxglint_qa/function/overworld.mcfunction",
                   "tag @s add voxglint_rc2_qa\n"
                   "gamemode spectator @s\n"
                   "execute in minecraft:overworld run tp @s 18.5 156 -1.5 0.0 10.0\n"
                   f"say {OVERWORLD_MARKER}\n"
                   "schedule function voxglint_qa:to_end 1200t replace")
    write_function(pack, "data/voxglint_qa/function/to_end.mcfunction",
                   "execute in minecraft:the_end run tp @a[tag=voxglint_rc2_qa] 103.5 66 0.5 90.0 0.0\n"
                   "execute as @a[tag=voxglint_rc2_qa] at @s if dimension minecraft:the_end "
                   f"run say {END_MARKER}")
    enable_fixture_pack(save)
    return save
