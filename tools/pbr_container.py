"""Bounded VGP1/VGP2 container framing; VGP1 remains canonical for <=255."""
import re
import struct

MAX_ENTRIES = 2048
TILE_BYTES = 64 * 64 * 6
MAX_LIBRARY_BYTES = 6 + MAX_ENTRIES * (1 + 255 + 32 + TILE_BYTES)


def header(count):
    if not isinstance(count, int) or not 1 <= count <= MAX_ENTRIES:
        raise ValueError(f"invalid PBR material count: {count}")
    return b"VGP1" + bytes([count]) if count <= 255 else b"VGP2" + struct.pack(">H", count)


def parse(data):
    """Return ordered mapping of name to (fingerprint, pixels, full record)."""
    if len(data) < 5 or len(data) > MAX_LIBRARY_BYTES:
        raise ValueError("invalid PBR library size")
    if data[:4] == b"VGP1":
        count, offset = data[4], 5
    elif data[:4] == b"VGP2" and len(data) >= 6:
        count, offset = struct.unpack_from(">H", data, 4)[0], 6
        if count <= 255:
            raise ValueError("noncanonical VGP2 count")
    else:
        raise ValueError("invalid PBR magic or header")
    if not 1 <= count <= MAX_ENTRIES:
        raise ValueError("invalid PBR entry count")
    entries = {}
    for _ in range(count):
        start = offset
        if offset >= len(data):
            raise ValueError("truncated PBR record")
        length = data[offset]
        offset += 1
        end = offset + length + 32 + TILE_BYTES
        if not length or end > len(data):
            raise ValueError("invalid record length")
        name = data[offset:offset+length].decode("ascii")
        if not re.fullmatch(r"[a-z0-9_]+", name) or name in entries:
            raise ValueError(f"invalid or duplicate material: {name}")
        entries[name] = (data[offset+length:offset+length+32],
                         data[offset+length+32:end], data[start:end])
        offset = end
    if offset != len(data):
        raise ValueError("unexpected trailing PBR data")
    return entries
