"""Replay logical frames on Windows and macOS shared-memory and loopback transport."""

import ctypes
import mmap
import os
import sys
import select
import socket
import struct
import time
import uuid


MAGIC = 0x4D435545
VERSION = 30
CAP_TERRAIN_EDIT_BATCH = 1 << 13
HEADER = 64
PAGE = 16 * 1024
BULK_PAGES = 1024
NEAR_PAGES = 256
MAX_SECTION = 44 + 262144 * (101 + 2 * 17)
MAX_LIGHTS = 18 + 4096 * 7
MAX_MATERIAL_LIGHTS = MAX_LIGHTS + 4096 * (5 + 32 * (23 + 24))
LARGE_PAGES = (MAX_SECTION + MAX_LIGHTS + PAGE - 1) // PAGE
TERRAIN_BYTES = HEADER + PAGE * (BULK_PAGES + NEAR_PAGES + LARGE_PAGES)


def frame(kind, body=b""):
    return struct.pack(">IB", len(body) + 1, kind) + body


def terrain_edit_batch(scene, batch, sections, min_section=0):
    columns = {}
    for x, y, z in sections:
        assert 0 <= y - min_section < 64
        columns[(x, z)] = columns.get((x, z), 0) | (1 << (y - min_section))
    assert batch > 0 and columns
    body = struct.pack(">IQH", scene, batch, len(columns))
    body += b"".join(struct.pack(">iiQ", *column, mask) for column, mask in sorted(columns.items()))
    return frame(43, body)


def frames(payload):
    offset = 0
    while offset < len(payload):
        size, kind = struct.unpack_from(">IB", payload, offset)
        end = offset + 4 + size
        assert 1 <= size and end <= len(payload)
        yield kind, bytes(payload[offset + 5:end])
        offset = end


class BridgeReplay:
    def __init__(self, port, *, timeout=15, version=VERSION, single_window=False):
        self.port = port
        self.timeout = timeout
        self.version = version
        self.single_window = single_window
        self.terrain_leases = {}
        self.release_order = []
        self.incoming = bytearray()
        self.meshes = {}
        self.lights = {}
        self.scene = self.token = self.camera_seq = self.ready_scene = 0
        self.viewport = self.viewport_generation = 0
        self.presenting_window = self.released_ui_slots = 0

    def _mapping(self, identifier, size):
        if sys.platform != "darwin":
            return mmap.mmap(-1, size, tagname="{" + str(identifier).upper() + "}")
        name = ("/vg" + identifier.hex[:28]).encode()
        libc = ctypes.CDLL(None, use_errno=True)
        libc.shm_open.argtypes = (ctypes.c_char_p, ctypes.c_int)
        fd = libc.shm_open(name, os.O_RDWR | os.O_CREAT | os.O_EXCL, ctypes.c_int(0o600))
        if fd < 0:
            raise OSError(ctypes.get_errno(), "shm_open")
        self.names.append(name)
        try:
            length = (size + mmap.PAGESIZE - 1) // mmap.PAGESIZE * mmap.PAGESIZE
            os.ftruncate(fd, length)
            return mmap.mmap(fd, length)
        finally:
            os.close(fd)

    def __enter__(self):
        self.names = []
        control_id, terrain_id, session_id = uuid.uuid4(), uuid.uuid4(), uuid.uuid4()
        self.control = self.terrain = self.socket = None
        try:
            self.control = self._mapping(control_id, 640)
            self.terrain = self._mapping(terrain_id, TERRAIN_BYTES)
            nonce = session_id.int & (2**64 - 1)
            struct.pack_into("<IIQ", self.control, 0, MAGIC, self.version, nonce)
            struct.pack_into("<IIIIQ", self.terrain, 0, MAGIC, self.version, TERRAIN_BYTES, HEADER, nonce)
            self.socket = socket.create_connection(("127.0.0.1", self.port), timeout=self.timeout)
            self.socket.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            reset = frame(1, struct.pack(">IIQ", MAGIC, self.version, nonce))
            self.socket.sendall(reset + frame(21, control_id.bytes + terrain_id.bytes))
            received = b""
            while len(received) < len(reset):
                chunk = self.socket.recv(len(reset) - len(received))
                if not chunk:
                    raise ConnectionError(f"UE disconnected before acknowledging the v{self.version} mappings")
                received += chunk
            if received != reset:
                raise RuntimeError(f"Invalid v{self.version} reset confirmation: {received.hex()}")
            self.socket.sendall(frame(12, struct.pack(">iiHHB", 0, 0, 854, 480, self.single_window)))
            return self
        except BaseException:
            self.__exit__(None, None, None)
            raise

    def __exit__(self, _type, _value, _traceback):
        for name in self.names:
            ctypes.CDLL(None).shm_unlink(name)
        for resource in (self.socket, self.terrain, self.control):
            if resource is not None:
                resource.close()

    def receive(self, timeout=0):
        if not select.select([self.socket], [], [], timeout)[0]:
            return
        chunk = self.socket.recv(65536)
        if not chunk:
            raise ConnectionError("UE disconnected during replay")
        self.incoming.extend(chunk)
        offset = 0
        while len(self.incoming) - offset >= 5:
            size, kind = struct.unpack_from(">IB", self.incoming, offset)
            assert 1 <= size <= 32 * 1024
            end = offset + 4 + size
            if end > len(self.incoming):
                break
            if kind == 8:
                payload = offset + 5
                self.ready_scene, = struct.unpack_from(">I", self.incoming, payload + 16)
                self.released_ui_slots |= self.incoming[payload + 20]
                self.presenting_window, = struct.unpack_from(">Q", self.incoming, payload + 50)
                event_count = self.incoming[payload + 21]
                release_count = self.incoming[payload + 63]
                tail = 68 if self.version >= 29 else 64
                self.viewport, = struct.unpack_from(">I", self.incoming, payload + 12)
                if self.version >= 29:
                    self.viewport_generation, = struct.unpack_from(">I", self.incoming, payload + 64)
                    assert bool(self.viewport) == bool(self.viewport_generation)
                assert size == 1 + tail + event_count * 6 + release_count * 8
                for release in range(release_count):
                    token, = struct.unpack_from(">Q", self.incoming, payload + tail + event_count * 6 + release * 8)
                    self.terrain_leases.pop(token)
                    self.release_order.append(token)
            offset = end
        del self.incoming[:offset]

    def wait_until(self, predicate, *, timeout=30):
        end = time.monotonic() + timeout
        while not predicate():
            if time.monotonic() > end:
                raise TimeoutError(f"UE replay stalled (ready={self.ready_scene}, leases={len(self.terrain_leases)})")
            self.receive(0.05)

    def publish_camera(self, pose, capture=0, movement_flags=0, viewport_generation=0):
        kind, body = next(frames(pose))
        assert kind == 5 and len(body) == 89
        sample = body + struct.pack(">IB2x", capture, movement_flags)
        if self.version >= 29:
            sample += struct.pack(">I4x", viewport_generation)
        words = struct.unpack("<13Q" if self.version >= 29 else "<12Q", sample)
        ctypes.c_uint64.from_buffer(self.control, 448).value = self.camera_seq + 1
        for index, word in enumerate(words):
            ctypes.c_uint64.from_buffer(self.control, 512 + index * 8).value = word
        self.camera_seq += 2
        ctypes.c_uint64.from_buffer(self.control, 448).value = self.camera_seq

    def publish_teleport_epoch(self, epoch):
        # MC state sequence at 64, body at 128, teleport epoch at body + 32.
        sequence = ctypes.c_uint64.from_buffer(self.control, 64)
        world_and_flags = ctypes.c_uint64.from_buffer(self.control, 128)
        teleport_and_hit_x = ctypes.c_uint64.from_buffer(self.control, 160)
        sequence.value += 1
        world_and_flags.value = (world_and_flags.value & 0xFFFFFFFF00000000) | self.scene
        teleport_and_hit_x.value = (teleport_and_hit_x.value & 0xFFFFFFFF00000000) | epoch
        sequence.value += 1

    def _claim(self, pages, urgent):
        if pages > BULK_PAGES:
            lanes = ((BULK_PAGES + NEAR_PAGES, LARGE_PAGES, 1),)
        elif urgent:
            lanes = ((BULK_PAGES, NEAR_PAGES, 32), (0, BULK_PAGES, 96))
        else:
            lanes = ((0, BULK_PAGES, 96),)
        for start, capacity, max_leases in lanes:
            used = sorted((page, count) for page, count in self.terrain_leases.values() if start <= page < start + capacity)
            if len(used) >= max_leases:
                continue
            page = start
            for occupied, count in used:
                if page + pages <= occupied:
                    break
                page = occupied + count
            if page + pages <= start + capacity:
                return page
        return None

    def section(self, mesh, lights, urgent=False, *, batch=0):
        """Reserve and write a section, returning None if no credit or the descriptor bytes."""
        assert 44 <= len(mesh) <= MAX_SECTION and 18 <= len(lights) <= MAX_MATERIAL_LIGHTS
        assert len(mesh) + len(lights) <= MAX_SECTION + MAX_LIGHTS
        assert lights[:16] == struct.pack(">I", self.scene) + mesh[:12]
        pages = (len(mesh) + len(lights) + PAGE - 1) // PAGE
        page = self._claim(pages, urgent)
        if page is None:
            return None
        self.token += 1
        self.terrain_leases[self.token] = (page, pages)
        offset = HEADER + PAGE * page
        self.terrain[offset:offset + len(mesh)] = mesh
        end = offset + len(mesh)
        self.terrain[end:end + len(lights)] = lights
        descriptor = struct.pack(">IQIIIB", self.scene, self.token, offset, len(mesh), len(lights), int(urgent))
        if batch:
            descriptor += struct.pack(">Q", batch)
        return frame(38, descriptor)

    def sendall(self, payload):
        """Replay logical fixture frames, including legacy terrain, environment and dynamic meshes."""
        outgoing = bytearray()
        entries = list(frames(payload))
        index = 0
        while index < len(entries):
            kind, body = entries[index]
            index += 1
            if kind == 1:
                continue
            if kind == 19 and self.version >= 28:
                continue  # Legacy block debris is now carried by DynamicMesh and InstanceBatch.
            if kind == 5:
                self.publish_camera(frame(kind, body))
                continue
            if kind == 11:
                self.scene, = struct.unpack_from(">I", body)
                self.meshes.clear()
                self.lights.clear()
            elif kind == 3:
                columns = set(struct.iter_unpack(">ii", body))
                for key in list(self.meshes):
                    x, _, z = struct.unpack(">iii", key)
                    if (x, z) in columns:
                        self.meshes.pop(key)
                        self.lights.pop(key, None)
            if kind not in (2, 25):
                if self.version >= 30 and kind == 24 and len(body) == 52:
                    body += bytes(20)
                elif self.version >= 30 and kind == 30 and len(body) >= 19:
                    count, = struct.unpack_from(">I", body, 15)
                    if len(body) == 19 + 28 * count:
                        body = body[:19] + b"".join(body[start:start + 28] + b"\xa0\x00"
                                                   for start in range(19, len(body), 28))
                outgoing.extend(frame(kind, body))
                continue
            if kind == 2:
                self.meshes[body[:12]] = body
                mesh = body
                if index < len(entries) and entries[index][0] == 25 and entries[index][1][4:16] == mesh[:12]:
                    self.lights[mesh[:12]] = entries[index][1]
                    index += 1
                lights = self.lights.get(mesh[:12], struct.pack(">I", self.scene) + mesh[:12] + bytes(2))
            else:
                self.lights[body[4:16]] = body
                mesh, lights = self.meshes[body[4:16]], body
            descriptor = self.section(mesh, lights)
            if descriptor is None:
                self.socket.sendall(outgoing)
                outgoing.clear()
                deadline = time.monotonic() + self.timeout
                while descriptor is None:
                    if time.monotonic() > deadline:
                        raise TimeoutError("UE did not return terrain space")
                    self.receive(0.05)
                    descriptor = self.section(mesh, lights)
            outgoing.extend(descriptor)
        if outgoing:
            self.socket.sendall(outgoing)
        self.receive()
