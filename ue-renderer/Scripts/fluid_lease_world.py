"""Generate a clean 1.20.1 flat world for each client of the F4.8 replay."""
import gzip
import hashlib
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools/prism_foundry"))
from nbt_anvil import (TAG_COMPOUND, TAG_STRING, dumps_nbt, loads_nbt, nbt_byte,
                       nbt_compound, nbt_int, nbt_list, nbt_long, nbt_string)


def inspect(save):
    raw = (save / "level.dat").read_bytes()
    _, root = loads_nbt(gzip.decompress(raw))
    data = root[1]["Data"][1]
    generation = data["WorldGenSettings"][1]
    generator = generation["dimensions"][1]["minecraft:overworld"][1]["generator"][1]
    return dict(name=data["LevelName"][1], seed=generation["seed"][1], generator=generator["type"][1],
                sha256=hashlib.sha256(raw).hexdigest())


def create(template, destination, seed):
    """Only use the 1.20.1 metadata schema. Neither Anvil nor player data is copied."""
    if not destination.name.startswith("Lease") or destination.exists():
        raise ValueError("new Lease save directory required")
    name, root = loads_nbt(gzip.decompress((template / "level.dat").read_bytes()))
    data = root[1]["Data"][1]
    if data["DataVersion"][1] != 3465:
        raise ValueError("need a Minecraft 1.20.1 (3465) level.dat")
    for key in ("Player", "CustomBossEvents", "ScheduledEvents", "DragonFight", "WanderingTraderId"):
        data.pop(key, None)
    data.update(LevelName=nbt_string(destination.name), SpawnX=nbt_int(0), SpawnY=nbt_int(64),
                SpawnZ=nbt_int(0), GameType=nbt_int(3), allowCommands=nbt_byte(1),
                initialized=nbt_byte(1), raining=nbt_byte(0), thundering=nbt_byte(0))
    pack = "lease-pair"
    data["DataPacks"] = nbt_compound(dict(Enabled=nbt_list(TAG_STRING, ["vanilla", "file/" + pack]),
                                          Disabled=nbt_list(TAG_STRING, [])))
    settings = data["WorldGenSettings"][1]
    settings.update(seed=nbt_long(seed), generate_features=nbt_byte(0), bonus_chest=nbt_byte(0))
    overworld = settings["dimensions"][1]["minecraft:overworld"][1]
    layers = [dict(block=nbt_string("minecraft:" + block), height=nbt_int(height))
              for block, height in (("bedrock", 1), ("stone", 126), ("smooth_stone", 1))]
    overworld["generator"] = nbt_compound(dict(type=nbt_string("minecraft:flat"), settings=nbt_compound(dict(
        layers=nbt_list(TAG_COMPOUND, layers), biome=nbt_string("minecraft:plains"),
        features=nbt_byte(0), lakes=nbt_byte(0), structure_overrides=nbt_list(TAG_STRING, [])))))
    destination.mkdir(parents=True)
    (destination / "level.dat").write_bytes(gzip.compress(dumps_nbt(root, name), mtime=0))
    # "drop" in FluidRippleProbe spawns one item in the left pool. Mirror it once
    # on the first server tick in the right pool. Never add an item to a real save.
    path = destination / "datapacks" / pack
    functions = path / "data/lease/functions"
    functions.mkdir(parents=True)
    tags = path / "data/minecraft/tags/functions"
    tags.mkdir(parents=True)
    (path / "pack.mcmeta").write_text(json.dumps({"pack":{"pack_format":15,"description":"F4.8 pool pair"}}))
    (tags / "tick.json").write_text('{"values":["lease:tick"]}')
    (functions / "tick.mcfunction").write_text(
        "execute as @e[type=minecraft:item,x=-1.5,y=155,z=0.5,distance=..0.7,tag=!paired] run function lease:pair\n"
        "kill @e[type=minecraft:item,tag=paired,nbt={Age:60s}]\n")
    (functions / "pair.mcfunction").write_text(
        "tag @s add paired\n"
        'summon minecraft:item 1.5 155 0.5 {Tags:["paired"],Item:{id:"minecraft:gold_ingot",Count:1b},'
        'Motion:[0.0d,0.0d,0.0d],PickupDelay:32767s}\n')
    metadata = inspect(destination)
    if metadata["seed"] != seed or metadata["generator"] != "minecraft:flat":
        raise ValueError("wrong test world")
    return metadata


def confirm(save, before):
    after = inspect(save)
    if not (save / "region/r.0.0.mca").is_file() or before["sha256"] == after["sha256"]:
        raise ValueError("no saved changes in the requested new world")
    if any(before[k] != after[k] for k in ("seed", "name", "generator")):
        raise ValueError("Minecraft loaded a different world")
    return after
