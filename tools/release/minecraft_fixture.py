"""Prepare temporary Minecraft worlds for the RC2 production window checks."""

import gzip
import json
from pathlib import Path
import shutil
import sys


sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "prism_foundry"))
from nbt_anvil import (TAG_COMPOUND, TAG_LIST, TAG_LONG, TAG_STRING, dumps_nbt, loads_nbt,
                       nbt_byte, nbt_int, nbt_list, nbt_string)


FEATURE_WORLD = "ReleaseSmoke"
DISCONNECT_WORLD = "ReleaseDisconnect"
PACK = "voxglint-rc2-smoke"
OVERWORLD_MARKER = "VOXGLINT_RC2_OVERWORLD"
END_MARKER = "VOXGLINT_RC2_END"
DATA_FORMAT_1201 = 15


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


def level_data(save):
    _, root = loads_nbt(gzip.decompress((save / "level.dat").read_bytes()))
    return root[1]["Data"][1]


def last_played_ms(save):
    tag, value = level_data(save)["LastPlayed"]
    if tag != TAG_LONG:
        raise ValueError("Expected a long LastPlayed value in level.dat")
    return value


def verify_legacy_item(save):
    # The integrated server persists the local player in level.dat. Check the actual
    # result of /item after shutdown, including the pre-components NBT tag types.
    entry_type, inventory = level_data(save)["Player"][1]["Inventory"][1]
    if entry_type != TAG_COMPOUND:
        raise RuntimeError("Missing 1.20.1 inventory entries in the saved player data")
    for item in inventory:
        tag_type, tag = item.get("tag", (None, None))
        if (item.get("Slot") == nbt_byte(0) and item.get("id") == nbt_string("minecraft:diamond_sword")
                and item.get("Count") == nbt_byte(1) and tag_type == TAG_COMPOUND and tag.get("Damage") == nbt_int(17)):
            return {"slot": 0, "id": "minecraft:diamond_sword", "Count": 1, "Damage": 17}
    raise RuntimeError("The copied world's 1.20.1 item did not retain Count and tag.Damage")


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


def prepare_feature_world(source, destination, data_format):
    save = copy_world(source, destination)
    pack = save / "datapacks" / PACK
    pack.mkdir(parents=True)
    legacy = isinstance(data_format, int)
    formats = {"pack_format": data_format} if legacy else {"min_format": data_format, "max_format": data_format}
    (pack / "pack.mcmeta").write_text(json.dumps({"pack": {
        "description": "VoxGlint release smoke world", **formats
    }}) + "\n", encoding="utf-8")
    # The function registry and load tag both used plural paths before Minecraft 1.21.
    mc1201 = data_format == DATA_FORMAT_1201
    registry = "functions" if mc1201 else "function"
    functions = pack / "data/voxglint_qa" / registry
    write_function(pack, f"data/minecraft/tags/{registry}/load.json", '{"values":["voxglint_qa:load"]}')
    write_function(functions, "load.mcfunction",
                   "schedule function voxglint_qa:wait_for_player 20t replace")
    write_function(functions, "wait_for_player.mcfunction",
                   "execute unless entity @a run schedule function voxglint_qa:wait_for_player 20t replace\n"
                   "execute as @a[tag=!voxglint_rc2_qa] run function voxglint_qa:overworld")
    item = "item replace entity @s hotbar.0 with minecraft:diamond_sword{Damage:17} 1\n" if mc1201 else ""
    write_function(functions, "overworld.mcfunction",
                   f"tag @s add voxglint_rc2_qa\n{item}"
                   "gamemode spectator @s\n"
                   "execute in minecraft:overworld run tp @s 18.5 156 -1.5 0.0 10.0\n"
                   f"say {OVERWORLD_MARKER}\n"
                   "schedule function voxglint_qa:to_end 1200t replace")
    write_function(functions, "to_end.mcfunction",
                   "execute in minecraft:the_end run tp @a[tag=voxglint_rc2_qa] 103.5 66 0.5 90.0 0.0\n"
                   "execute as @a[tag=voxglint_rc2_qa] at @s if dimension minecraft:the_end "
                   f"run say {END_MARKER}" + ("\nschedule function voxglint_qa:flash 200t replace" if legacy else ""))
    if legacy:
        write_function(functions, "flash.mcfunction",
                       "execute as @a[tag=voxglint_rc2_qa] at @s if dimension minecraft:the_end "
                       "run summon minecraft:lightning_bolt ~5 ~4 ~")
    enable_fixture_pack(save)
    return save
