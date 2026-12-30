"""Strict P0 lifecycle trace reader. Offline evidence; not a UE trace emitter.

The trace format is an explicit capture contract, not a claim that existing
UE logging emits these records. Use ``--require-native`` for real acceptance.
"""
from __future__ import annotations

import argparse
from collections import Counter
import json
from pathlib import Path
import sys

BASELINE = 'ef956056f5e521341ee90e022f8057ef6e52989f'
RASTER = ('floodfill', 'indirect', 'volumetrics')
NORMAL = ('near', 'camera', 'environment', 'clipmap', 'scene_status', 'held_light',
          'dynamic', 'api_light', 'beacon', 'point_light', 'point_fades', 'glass_light', 'raster')


class TraceError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise TraceError(message)


def fields(obj, required, optional=()):
    require(type(obj) is dict, 'record/object must be a JSON object')
    required, optional = set(required), set(optional)
    require(required <= obj.keys() <= required | optional,
            f'wrong fields: missing={sorted(required - obj.keys())}, unknown={sorted(obj.keys() - required - optional)}')


def uint(value, label, maximum=2**64 - 1):
    require(type(value) is int and 0 <= value <= maximum, f'{label}: invalid unsigned integer')
    return value


def boolean(value, label):
    require(type(value) is bool, f'{label}: expected boolean')


def identifier(value, label):
    require(type(value) is str and 0 < len(value) <= 128 and value.isascii()
            and all(c.isalnum() or c in '-_.:' for c in value), f'{label}: invalid identifier')
    return value


def scene(value):
    fields(value, ('serial', 'generation', 'height', 'dimension', 'save_id'))
    uint(value['serial'], 'serial', 2**32 - 1)
    uint(value['generation'], 'generation')
    uint(value['height'], 'height', 2**31 - 1)
    require(value['height'] % 16 == 0, 'height alignment')
    for key in ('dimension', 'save_id'):
        require(value[key] is None or (type(value[key]) is str and 0 < len(value[key]) <= 256), f'invalid {key}')
    return value


def identity(connection, scene_value):
    return (connection, scene_value['generation'], scene_value['serial'])


def object_pairs(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, f'duplicate JSON key: {key}')
        result[key] = value
    return result


def invalid_constant(value):
    raise TraceError(f'non-finite JSON constant: {value}')


def load_trace(path):
    with open(path, encoding='utf-8') as f:
        for number, line in enumerate(f, 1):
            try:
                require(len(line) <= 65536, 'record exceeds 64 Ki characters')
                yield json.loads(line, object_pairs_hook=object_pairs, parse_constant=invalid_constant)
            except (UnicodeError, ValueError) as exc:
                raise TraceError(f'line {number}: {exc}') from exc


class Validator:
    def __init__(self, profile, require_native=False):
        require(profile in ('baseline', 'single-reset'), 'invalid profile')
        self.profile = profile
        self.require_native = require_native
        self.header = None
        self.seq = 0
        self.connection = None
        self.seen_connections = set()
        self.current = None
        self.actor_dimension = None
        self.pending_environment = None
        self.transition = None
        self.frame = None
        self.last_frame = -1
        self.pending_write = None
        self.completed_messages = set()
        self.write_failure = False
        self.await_disconnect = False
        self.jobs = {}
        self.coverage = Counter()
        self.finished = False
        self.duplicate_requests = Counter()

    def feed(self, event):
        require(not self.finished, 'record after trace end')
        require(type(event) is dict, 'record must be object')
        if self.header is None:
            fields(event, ('type', 'schema', 'origin', 'revision', 'capture_id'))
            require(event['type'] == 'header' and type(event['schema']) is int and event['schema'] == 1, 'wrong trace schema')
            require(event['origin'] in ('synthetic', 'native'), 'invalid trace origin')
            require(not self.require_native or event['origin'] == 'native', 'synthetic evidence is not native acceptance')
            revision = event['revision']
            require(type(revision) is str and len(revision) == 40 and all(c in '0123456789abcdef' for c in revision), 'revision must be full lowercase Git SHA')
            require(self.profile != 'baseline' or revision == BASELINE, 'baseline trace has wrong revision')
            identifier(event['capture_id'], 'capture_id')
            self.header = event
            return
        require('seq' in event and type(event['seq']) is int and event['seq'] == self.seq + 1, 'sequence gap, repeat or reorder')
        self.seq += 1
        kind = event.get('type')
        handler = getattr(self, 'on_' + kind, None) if type(kind) is str else None
        require(handler is not None and kind in EVENTS, f'unknown event: {kind!r}')
        if self.write_failure:
            require(kind in ('transition_begin', 'clear_terrain', 'reset_environment', 'raster_reset', 'weather_reset',
                             'exposure_reset', 'environment_reconcile', 'transition_end', 'disconnect', 'frame_end', 'job_result'), 'write failure must end connection before new work')
        if self.await_disconnect:
            require(kind == 'disconnect', 'disconnect cleanup must be followed by disconnect receipt')
        handler({k: v for k, v in event.items() if k not in ('seq', 'type')})

    def on_connect(self, e):
        fields(e, ('connection', 'initial'))
        require(self.connection is None and self.transition is None and (self.frame is None or self.frame['seen'] == []), 'connect while connection/transition/frame past poll active')
        connection = identifier(e['connection'], 'connection')
        require(connection not in self.seen_connections, 'reused local connection identity')
        initial = scene(e['initial'])
        require(initial == dict(serial=0, generation=0, height=0, dimension=None, save_id=None), 'new connection initial state is not empty')
        self.seen_connections.add(connection)
        self.connection = connection
        self.current = initial
        self.coverage['connect'] += 1

    def on_transition_begin(self, e):
        fields(e, ('connection', 'cause', 'old', 'new', 'world_payload_size', 'raster_present'))
        require(self.connection is not None and e['connection'] == self.connection and self.transition is None, 'invalid transition connection or overlap')
        old, new = scene(e['old']), scene(e['new'])
        require(old == self.current and new['generation'] == old['generation'] + 1, 'transition missing old state or non-consecutive generation')
        require(e['cause'] in ('world', 'disconnect'), 'unsupported transition cause')
        require(not self.write_failure or e['cause'] == 'disconnect', 'write failure requires disconnect transition')
        if e['cause'] == 'world':
            require(self.frame is None or not self.frame['seen'], 'World transition after PollConnection')
        size = e['world_payload_size']
        if e['cause'] == 'world':
            uint(size, 'World payload size', 25 + 4096 + 256)
            require(size in (12, 21) or size >= 26, 'invalid World message size')
            if size in (12, 21):
                require(new['dimension'] is None and new['save_id'] is None, 'legacy World cannot know dimension/save')
            else:
                require(new['dimension'] is not None, 'extended World must carry dimension')
        else:
            require(size is None and new['height'] == new['serial'] == 0 and new['dimension'] is None and new['save_id'] is None, 'disconnect must target no world')
        active = e['raster_present']
        require(type(active) is list and all(type(x) is str and x in RASTER for x in active) and len(set(active)) == len(active), 'invalid raster active set')
        self.transition = {'old': old, 'new': new, 'cause': e['cause'], 'active': set(active), 'stage': 'begin', 'resets': Counter(), 'weather': False, 'exposure': False, 'environment_reconciled': False}

    def on_clear_terrain(self, e):
        fields(e, ('observed_serial', 'observed_height', 'observed_dimension'))
        t = self.transition
        require(t and t['stage'] == 'begin', 'ClearTerrain missing or repeated/out of order')
        uint(e['observed_serial'], 'observed serial', 2**32 - 1)
        uint(e['observed_height'], 'observed height', 2**31 - 1)
        require(e['observed_serial'] == t['new']['serial'] and e['observed_height'] == t['new']['height'], 'cleanup saw wrong serial/height')
        # Baseline writes serial and height before ClearTerrain but dimension after it.
        # Disconnect also leaves OfflineDimension unchanged. For a migrated candidate
        # the transition snapshot, rather than the mutable actor, is the authority.
        if self.profile == 'baseline':
            require(e['observed_dimension'] == self.actor_dimension, 'baseline cleanup did not observe retained actor dimension')
        else:
            require(e['observed_dimension'] in (t['old']['dimension'], t['new']['dimension']), 'cleanup observed unrelated dimension')
        t['stage'] = 'clear'

    def on_reset_environment(self, e):
        fields(e, ())
        t = self.transition
        require(t and t['stage'] == 'clear', 'ResetEnvironment missing or repeated/out of order')
        if self.profile == 'baseline':
            require(set(k for (k, site), n in t['resets'].items() if site == 'clear' and n == 1) == t['active'], 'missing baseline direct Raster reset')
        t['stage'] = 'environment'

    def on_raster_reset(self, e):
        fields(e, ('subsystem', 'site'))
        t = self.transition
        require(t and t['stage'] in ('clear', 'environment'), 'Raster reset outside scene cleanup')
        require(e['subsystem'] in RASTER and e['subsystem'] in t['active'], 'inactive/unknown Raster reset')
        require(e['site'] == t['stage'], 'Raster reset attributed to wrong phase')
        require(not t['weather'], 'Raster reset after weather reset')
        key = (e['subsystem'], e['site'])
        site_seen = [name for (name, site), n in t['resets'].items() if site == e['site'] and n]
        require(not site_seen or RASTER.index(e['subsystem']) > RASTER.index(site_seen[-1]), 'Raster reset order changed within phase')
        require(not t['resets'][key], 'duplicate Raster reset within phase')
        if self.profile == 'single-reset':
            require(sum(n for (name, _), n in t['resets'].items() if name == e['subsystem']) == 0, 'duplicate Raster reset in single-reset profile')
        t['resets'][key] += 1

    def on_weather_reset(self, e):
        fields(e, ('world_active',))
        boolean(e['world_active'], 'world_active')
        t = self.transition
        require(t and t['stage'] == 'environment' and not t['weather'], 'weather reset out of order/repeated')
        require(e['world_active'] == (t['new']['height'] != 0), 'weather received wrong World height semantics')
        require(all(sum(n for (name, _), n in t['resets'].items() if name == k) == (2 if self.profile == 'baseline' else 1) for k in t['active']), 'weather reset before all Raster reset requests')
        t['weather'] = True

    def on_exposure_reset(self, e):
        fields(e, ())
        t = self.transition
        require(t and t['stage'] == 'environment' and t['weather'] and not t['exposure'], 'exposure reset out of order/repeated')
        require(t['new']['height'] == 0, 'exposure reset incorrectly during active-world replacement')
        t['exposure'] = True

    def on_environment_packet(self, e):
        fields(e, ('connection', 'serial', 'packet', 'disposition'))
        require(self.connection is not None and e['connection'] == self.connection and self.transition is None, 'environment packet during wrong session/transition')
        require(self.frame is None or not self.frame['seen'], 'environment packet after PollConnection')
        serial = uint(e['serial'], 'environment serial', 2**32 - 1)
        packet = identifier(e['packet'], 'environment packet')
        pending = self.pending_environment
        if serial == self.current['serial'] and self.current['height'] > 0:
            expected = 'present'
        elif serial > self.current['serial'] and (pending is None or serial >= pending[0]):
            expected = 'pending'
            self.pending_environment = (serial, packet)
        else:
            expected = 'discard'
        require(e['disposition'] == expected, 'environment packet stale/future handling changed')
        self.coverage['environment_' + expected] += 1

    def on_environment_reconcile(self, e):
        fields(e, ('packet', 'disposition'))
        t = self.transition
        require(t and t['stage'] == 'environment' and t['weather'] and not t['environment_reconciled'], 'pending environment reconcile out of order/repeated')
        pending = self.pending_environment
        if pending is None:
            expected = 'none'
        elif t['cause'] == 'disconnect':
            expected = 'discard'
        elif pending[0] > t['new']['serial']:
            expected = 'retain'
        elif pending[0] == t['new']['serial'] and t['new']['height'] > 0:
            expected = 'present'
        else:
            expected = 'discard'
        require(e['packet'] == (None if pending is None else pending[1]) and e['disposition'] == expected, 'pending environment incorrectly reconciled')
        if expected != 'retain':
            self.pending_environment = None
        t['environment_reconciled'] = True
        self.coverage['reconcile_' + expected] += 1

    def on_transition_end(self, e):
        fields(e, ('published',))
        t = self.transition
        require(t and t['stage'] == 'environment' and t['weather'] and t['environment_reconciled'] and t['exposure'] == (t['new']['height'] == 0), 'incomplete scene cleanup')
        # Baseline Disconnect does not clear OfflineDimension; the logical target
        # still has no world. Capture logical descriptor, not stale actor string.
        require(scene(e['published']) == t['new'], 'published wrong scene descriptor')
        expected = 2 if self.profile == 'baseline' else 1
        for s in t['active']:
            count = sum(n for (name, _), n in t['resets'].items() if name == s)
            require(count == expected, f'{s}: expected {expected} Raster reset(s), got {count}')
            self.coverage['raster_' + s] += 1
            self.duplicate_requests[s] += max(0, count - 1)
        self.current = t['new']
        if t['cause'] == 'world':
            self.actor_dimension = t['new']['dimension']
        self.coverage[t['cause']] += 1
        if t['cause'] == 'world':
            self.coverage['world_active' if self.current['height'] else 'world_empty'] += 1
        else:
            self.coverage['disconnect_cleanup'] += 1
            self.await_disconnect = True
        self.transition = None

    def on_disconnect(self, e):
        fields(e, ('connection',))
        require(self.await_disconnect and e['connection'] == self.connection and self.connection is not None and self.transition is None, 'disconnect identity/transition mismatch')
        require(self.current['serial'] == self.current['height'] == 0 and self.current['generation'] > 0, 'disconnect before scene reset')
        self.connection = self.current = None
        self.pending_write = None
        self.write_failure = False
        self.await_disconnect = False
        self.completed_messages.clear()
        self.coverage['disconnected'] += 1

    def on_job_dispatch(self, e):
        fields(e, ('job', 'connection', 'generation', 'serial'))
        job = identifier(e['job'], 'job')
        require(job not in self.jobs and self.connection is not None and self.transition is None and self.current['height'] > 0, 'job dispatch duplicate/no live world')
        actual = self.read_identity(e)
        require(actual == identity(self.connection, self.current), 'dispatch stale scene')
        self.jobs[job] = (actual, False)

    @staticmethod
    def read_identity(e):
        return (identifier(e['connection'], 'connection'), uint(e['generation'], 'generation'), uint(e['serial'], 'serial', 2**32 - 1))

    def on_job_result(self, e):
        fields(e, ('job', 'connection', 'generation', 'serial', 'disposition'))
        job = identifier(e['job'], 'job')
        require(job in self.jobs, 'completion without dispatch')
        original, done = self.jobs[job]
        require(not done and self.read_identity(e) == original, 'duplicate or retagged job result')
        current = self.connection is not None and self.transition is None and self.current['height'] > 0 and original == identity(self.connection, self.current)
        require(e['disposition'] in ('published', 'discarded'), 'invalid result disposition')
        require(current or e['disposition'] == 'discarded', 'stale job published into new scene/session')
        self.jobs[job] = (original, True)
        self.coverage['current_result' if current else 'late_result'] += 1
        if self.connection is not None and original[0] != self.connection and original[2] == self.current['serial']:
            self.coverage['late_result_same_serial_reconnect'] += 1

    def on_frame_begin(self, e):
        fields(e, ('frame',))
        require(self.frame is None and self.transition is None, 'overlapping frame or transition')
        num = uint(e['frame'], 'frame')
        require(num == self.last_frame + 1, 'frame sequence gap/reorder (start at 0)')
        self.frame = {'number': num, 'expected': ['poll_connection'], 'seen': [], 'input': None, 'mode': None}
        self.last_frame = num

    def on_frame_mode(self, e):
        fields(e, ('frame', 'mode', 'shot', 'lighting_lod', 'glass_capture'))
        f = self.frame
        require(f is not None and e['frame'] == f['number'] and f['seen'] == ['poll_connection'] and f['mode'] is None,
                'frame mode must be sampled once after PollConnection')
        for name in ('shot', 'lighting_lod', 'glass_capture'):
            boolean(e[name], name)
        require(e['mode'] in ('normal', 'photo'), 'unknown frame mode')
        f.update(e)
        if e['mode'] == 'photo':
            f['expected'] += ['hud_upload', 'gpu_ui_poll']
            self.coverage['photo_frame'] += 1
        else:
            f['expected'] += ['poll_atlas', 'hud_upload', 'gpu_ui_poll']

    def on_harvest_decision(self, e):
        fields(e, ('frame', 'decode_jobs', 'urgent', 'received_this_frame', 'result_ready', 'pending_sections', 'pending_removals', 'edit_batches'))
        f = self.frame
        require(f is not None and e['frame'] == f['number'] and f['mode'] == 'normal' and f['seen'] == f['expected']
                and f['expected'] == ['poll_connection', 'poll_atlas', 'hud_upload', 'gpu_ui_poll'], 'harvest predicate sampled at wrong point')
        for name in ('urgent', 'received_this_frame', 'result_ready'):
            boolean(e[name], name)
        for name in ('decode_jobs', 'pending_sections', 'pending_removals', 'edit_batches'):
            uint(e[name], name, 2**31 - 1)
        late = (e['decode_jobs'] == 1 and e['urgent'] and e['received_this_frame'] and not e['result_ready']
                and e['pending_sections'] == e['pending_removals'] == e['edit_batches'] == 0)
        expected = list(NORMAL)
        if f['shot']:
            expected.insert(expected.index('camera'), 'shot_pre')
        if late:
            expected.remove('near')
            expected.insert(expected.index('beacon') + 1, 'near')
        if f['lighting_lod']:
            expected.insert(expected.index('point_light'), 'lod_begin')
            expected.insert(expected.index('point_fades') + 1, 'lod_finish')
        if f['glass_capture']:
            expected.append('glass_capture')
        self.coverage['late_harvest' if late else 'normal_harvest'] += 1
        f['expected'] += expected

    def on_phase(self, e):
        fields(e, ('name', 'frame', 'connection', 'generation', 'serial', 'camera_sample'))
        f = self.frame
        require(f is not None and e['frame'] == f['number'], 'phase outside matching frame')
        i = len(f['seen'])
        require(i < len(f['expected']) and e['name'] == f['expected'][i], f'frame phase {e["name"]!r} out of order/duplicate; expected {f["expected"][i:i+1]}')
        if self.connection is not None:
            require(self.transition is None and self.read_identity(e) == identity(self.connection, self.current), 'phase used wrong scene identity')
        else:
            require(e['connection'] is e['generation'] is e['serial'] is None, 'phase without connection has identity')
        if e['name'] == 'camera':
            f['input'] = uint(e['camera_sample'], 'camera sample')
        elif f['input'] is not None:
            require(type(e['camera_sample']) is int and e['camera_sample'] == f['input'], 'downstream phase saw different camera sample')
        else:
            require(e['camera_sample'] is None, 'camera sample before camera phase')
        f['seen'].append(e['name'])

    def on_frame_end(self, e):
        fields(e, ('frame', 'outcome'))
        f = self.frame
        require(f is not None and e['frame'] == f['number'], 'frame end mismatch')
        require(e['outcome'] in ('complete', 'disconnected'), 'unknown frame outcome')
        if e['outcome'] == 'complete':
            require(not self.write_failure and f['mode'] is not None and f['seen'] == f['expected'] and (f['mode'] == 'photo' or 'near' in f['seen']), 'incomplete frame or unresolved write failure')
        else:
            require(self.connection is None and self.transition is None, 'aborted frame without connection cleanup')
            self.coverage['aborted_frame'] += 1
        self.frame = None

    def on_write(self, e):
        fields(e, ('connection', 'message', 'kind', 'total', 'offset', 'sent', 'outcome'))
        require(self.connection is not None and e['connection'] == self.connection and not self.write_failure, 'write with inactive/failed connection')
        message = identifier(e['message'], 'message')
        require(e['kind'] in ('aux', 'input', 'session_reply', 'file_drop', 'presentation_reply', 'close'), 'unknown write kind')
        total, offset, sent = (uint(e[x], x, 2**31 - 1) for x in ('total', 'offset', 'sent'))
        require(total > 0 and offset < total and sent <= total - offset, 'invalid byte range')
        token = (message, e['kind'], total, offset)
        require(message not in self.completed_messages, 'duplicate completed write')
        if self.pending_write:
            require(token == self.pending_write, 'interleaved or discontinuous partial write')
        else:
            require(offset == 0, 'write began after byte zero')
        require(e['outcome'] in ('ok', 'would_block', 'error'), 'invalid write outcome')
        require(e['outcome'] == 'ok' or sent == 0, 'failed socket write claims bytes sent')
        if e['outcome'] == 'error':
            self.write_failure = True
        elif e['outcome'] == 'would_block':
            self.coverage['would_block'] += 1
            if offset:
                self.pending_write = token
        elif sent + offset == total:
            self.pending_write = None
            self.completed_messages.add(message)
            self.coverage['completed_write'] += 1
        elif offset + sent:
            self.pending_write = (message, e['kind'], total, offset + sent)
            self.coverage['partial_write'] += 1

    def on_end(self, e):
        fields(e, ())
        require(self.transition is None and self.frame is None and self.pending_write is None and not self.write_failure, 'incomplete transition/frame/message at trace end')
        require(all(done for _, done in self.jobs.values()), 'trace ended before dispatched jobs resolved')
        require(self.connection is None, 'trace ended before connection teardown')
        require(self.coverage['connect'] > 0 and self.coverage['disconnected'] == self.coverage['connect'], 'connection coverage incomplete')
        self.finished = True

    def result(self):
        require(self.header is not None and self.finished, 'empty/truncated trace')
        if self.require_native:
            needed = ('world_active', 'world_empty', 'disconnect_cleanup', 'late_result', 'late_result_same_serial_reconnect', 'normal_harvest', 'late_harvest', 'photo_frame', 'partial_write', 'would_block', 'raster_floodfill', 'raster_indirect', 'raster_volumetrics', 'reconcile_present', 'reconcile_retain')
            require(all(self.coverage[k] > 0 for k in needed), 'native trace lacks required focused lifecycle coverage: ' + ', '.join(k for k in needed if not self.coverage[k]))
        return {'valid': True, 'origin': self.header['origin'], 'revision': self.header['revision'], 'profile': self.profile,
                'coverage': dict(sorted(self.coverage.items())), 'duplicate_raster_requests': dict(self.duplicate_requests),
                'native_runtime_evidence': 'declared_native_not_independently_authenticated' if self.header['origin'] == 'native' else 'none_synthetic_only'}


EVENTS = {'connect', 'transition_begin', 'clear_terrain', 'reset_environment', 'raster_reset', 'weather_reset', 'exposure_reset', 'environment_packet', 'environment_reconcile', 'transition_end', 'disconnect', 'job_dispatch', 'job_result', 'frame_begin', 'frame_mode', 'harvest_decision', 'phase', 'frame_end', 'write', 'end'}


def validate(events, profile='baseline', require_native=False):
    validator = Validator(profile, require_native)
    for i, event in enumerate(events, 1):
        try:
            validator.feed(event)
        except TraceError as exc:
            raise TraceError(f'record {i}: {exc}') from exc
        except (KeyError, TypeError, AttributeError) as exc:
            raise TraceError(f'record {i}: malformed event ({exc})') from exc
    return validator.result()


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('trace', type=Path)
    p.add_argument('--profile', choices=('baseline', 'single-reset'), default='baseline')
    p.add_argument('--require-native', action='store_true', help='reject declared synthetic traces; provenance must still be verified independently')
    a = p.parse_args(argv)
    try:
        print(json.dumps(validate(load_trace(a.trace), a.profile, a.require_native), sort_keys=True))
    except (TraceError, OSError, UnicodeError) as exc:
        print(json.dumps({'valid': False, 'error': str(exc)}), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
