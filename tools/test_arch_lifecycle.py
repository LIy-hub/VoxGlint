from copy import deepcopy
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

from architecture import lifecycle as L


def descriptor(serial=0, generation=0, height=0, dimension=None, save_id=None):
    return dict(serial=serial, generation=generation, height=height, dimension=dimension, save_id=save_id)


def records(single=False):
    events = [dict(type='header', schema=1, origin='synthetic', revision=L.BASELINE, capture_id='fixture')]
    current = descriptor()
    conn = 'c1'
    raw_dimension = None

    def emit(event_type, **fields):
        events.append(deepcopy(dict(type=event_type, **fields)))

    def change(new, cause='world', size=32, active=L.RASTER, pending=None, disposition='none'):
        nonlocal current, raw_dimension
        emit('transition_begin', connection=conn, cause=cause, old=current, new=new, world_payload_size=size,
             raster_present=list(active))
        emit('clear_terrain', observed_serial=new['serial'], observed_height=new['height'], observed_dimension=raw_dimension)
        if not single:
            for name in active:
                emit('raster_reset', subsystem=name, site='clear')
        emit('reset_environment')
        for name in active:
            emit('raster_reset', subsystem=name, site='environment')
        emit('weather_reset', world_active=new['height'] > 0)
        if new['height'] == 0:
            emit('exposure_reset')
        emit('environment_reconcile', packet=pending, disposition=disposition)
        emit('transition_end', published=new)
        current = new
        if cause == 'world' or single:
            raw_dimension = new['dimension']

    def id_fields(d=current):
        return dict(connection=conn, serial=d['serial'], generation=d['generation'])

    def phase(frame, name, camera_sample=None):
        emit('phase', frame=frame, name=name, camera_sample=camera_sample, **id_fields(current))

    def frame(n, mode='normal', late=False):
        emit('frame_begin', frame=n)
        phase(n, 'poll_connection')
        emit('frame_mode', frame=n, mode=mode, shot=True, lighting_lod=True, glass_capture=True)
        if mode == 'normal':
            phase(n, 'poll_atlas')
        phase(n, 'hud_upload'); phase(n, 'gpu_ui_poll')
        if mode == 'normal':
            emit('harvest_decision', frame=n, decode_jobs=int(late), urgent=late, received_this_frame=late,
                 result_ready=False, pending_sections=0, pending_removals=0, edit_batches=0)
            if not late:
                phase(n, 'near')
            phase(n, 'shot_pre')
            for name in ('camera', 'environment', 'clipmap', 'scene_status', 'held_light', 'dynamic', 'api_light', 'beacon'):
                phase(n, name, n)
            if late:
                phase(n, 'near', n)
            for name in ('lod_begin', 'point_light', 'point_fades', 'lod_finish', 'glass_light', 'raster', 'glass_capture'):
                phase(n, name, n)
        emit('frame_end', frame=n, outcome='complete')

    emit('connect', connection=conn, initial=current)
    emit('environment_packet', connection=conn, serial=2, packet='pending2', disposition='pending')
    change(descriptor(1, 1, 384, 'overworld', 'saveA'), pending='pending2', disposition='retain')
    emit('job_dispatch', job='old', **id_fields(current))
    emit('job_dispatch', job='same_serial_reconnect', **id_fields(current))
    frame(0); frame(1, late=True); frame(2, mode='photo')
    emit('write', connection=conn, message='aux1', kind='aux', total=13, offset=0, sent=4, outcome='ok')
    emit('write', connection=conn, message='aux1', kind='aux', total=13, offset=4, sent=0, outcome='would_block')
    emit('write', connection=conn, message='aux1', kind='aux', total=13, offset=4, sent=9, outcome='ok')
    emit('write', connection=conn, message='input1', kind='input', total=10, offset=0, sent=10, outcome='ok')
    change(descriptor(2, 2, 384, 'nether', 'saveA'), pending='pending2', disposition='present')
    emit('job_result', job='old', connection=conn, serial=1, generation=1, disposition='discarded')
    emit('environment_packet', connection=conn, serial=1, packet='oldEnv', disposition='discard')
    change(descriptor(3, 3, 0), size=12, active=())
    change(descriptor(4, 4, 384), size=21, active=('indirect',))
    change(descriptor(5, 5, 384, 'end', 'saveA'))
    change(descriptor(0, 6, 0), cause='disconnect', size=None)
    emit('disconnect', connection=conn)
    conn = 'c2'
    current = descriptor()
    emit('connect', connection=conn, initial=current)
    # Raw OfflineDimension remains "end" across disconnect, but logical new session is empty.
    change(descriptor(1, 1, 384, 'overworld', 'saveB'))
    emit('job_result', job='same_serial_reconnect', connection='c1', serial=1, generation=1, disposition='discarded')
    emit('job_dispatch', job='new', **id_fields(current))
    emit('job_result', job='new', **id_fields(current), disposition='published')
    emit('write', connection=conn, message='broken', kind='input', total=10, offset=0, sent=2, outcome='ok')
    emit('write', connection=conn, message='broken', kind='input', total=10, offset=2, sent=0, outcome='error')
    change(descriptor(0, 2, 0), cause='disconnect', size=None)
    emit('disconnect', connection=conn)
    emit('end')
    return renumber(events)


def renumber(events):
    for i, e in enumerate(events[1:], 1):
        e['seq'] = i
    return events


def first(events, kind, **fields):
    return next(i for i, e in enumerate(events) if e['type'] == kind and all(e.get(k) == v for k, v in fields.items()))


class LifecycleTest(unittest.TestCase):
    def check_mutation(self, mutation, expected):
        rows = records()
        mutation(rows)
        with self.assertRaisesRegex(L.TraceError, expected):
            L.validate(renumber(rows))

    def test_baseline_and_single_reset(self):
        result = L.validate(records())
        self.assertEqual(result['duplicate_raster_requests'], {'floodfill': 6, 'indirect': 7, 'volumetrics': 6})
        self.assertEqual(result['coverage']['late_result'], 2)
        self.assertEqual(result['native_runtime_evidence'], 'none_synthetic_only')
        self.assertEqual(L.validate(records(True), 'single-reset')['duplicate_raster_requests'], dict.fromkeys(L.RASTER, 0))
        with self.assertRaisesRegex(L.TraceError, 'duplicate Raster reset'):
            L.validate(records(), 'single-reset')
        with self.assertRaisesRegex(L.TraceError, 'missing baseline direct'):
            L.validate(records(True), 'baseline')

    def test_synthetic_reject_as_native(self):
        with self.assertRaisesRegex(L.TraceError, 'synthetic evidence'):
            L.validate(records(), require_native=True)

    def test_baseline_commit_pin(self):
        self.check_mutation(lambda rs: rs[0].update(revision='a'*40), 'wrong revision')

    def test_duplicate_reset(self):
        def m(rs):
            i = first(rs, 'raster_reset'); rs.insert(i, deepcopy(rs[i]))
        self.check_mutation(m, 'duplicate Raster reset within phase|Raster reset order changed')

    def test_missed_reset(self):
        self.check_mutation(lambda rs: rs.pop(first(rs, 'raster_reset')), 'missing baseline direct')

    def test_reordered_raster(self):
        def m(rs):
            i = first(rs, 'raster_reset'); rs[i], rs[i+1] = rs[i+1], rs[i]
        self.check_mutation(m, 'Raster reset order')

    def test_mixed_old_descriptor(self):
        self.check_mutation(lambda rs: rs[first(rs, 'transition_begin')]['old'].update(serial=15), 'missing old state')

    def test_incorrect_raw_dimension(self):
        self.check_mutation(lambda rs: rs[first(rs, 'clear_terrain')].update(observed_dimension='invented'), 'retained actor dimension')

    def test_stale_result(self):
        self.check_mutation(lambda rs: rs[first(rs, 'job_result', job='old')].update(disposition='published'), 'stale job')

    def test_reused_scene_id_after_reconnect(self):
        self.check_mutation(lambda rs: rs[first(rs, 'job_result', job='same_serial_reconnect')].update(disposition='published'), 'stale job')

    def test_retagged_job(self):
        self.check_mutation(lambda rs: rs[first(rs, 'job_result', job='same_serial_reconnect')].update(connection='c2'), 'retagged')

    def test_environment_future(self):
        self.check_mutation(lambda rs: rs[first(rs, 'environment_reconcile')].update(disposition='discard'), 'incorrectly reconciled')

    def test_environment_stale(self):
        self.check_mutation(lambda rs: rs[first(rs, 'environment_packet', packet='oldEnv')].update(disposition='present'), 'stale/future')

    def test_world_zero_weather(self):
        self.check_mutation(lambda rs: rs[first(rs, 'weather_reset', world_active=False)].update(world_active=True), 'wrong World height')

    def test_world_active_exposure(self):
        def m(rs):
            i = first(rs, 'weather_reset'); rs.insert(i+1, {'type': 'exposure_reset'})
        self.check_mutation(m, 'incorrectly during active')

    def test_legacy_unsupported_dimension(self):
        self.check_mutation(lambda rs: rs[first(rs, 'transition_begin', world_payload_size=12)]['new'].update(dimension='overworld'), 'legacy World')

    def test_frame_missing_phase(self):
        self.check_mutation(lambda rs: rs.pop(first(rs, 'phase', name='near')), 'out of order')

    def test_frame_double_harvest(self):
        def m(rs):
            i = first(rs, 'phase', name='near'); rs.insert(i, deepcopy(rs[i]))
        self.check_mutation(m, 'out of order')

    def test_frame_wrong_late_predicate(self):
        self.check_mutation(lambda rs: rs[first(rs, 'harvest_decision', decode_jobs=1)].update(edit_batches=1), 'out of order')

    def test_frame_camera_sample(self):
        self.check_mutation(lambda rs: rs[first(rs, 'phase', name='environment')].update(camera_sample=4), 'different camera sample')

    def test_photo_not_frozen(self):
        def m(rs):
            i = first(rs, 'frame_end', frame=2); rs.insert(i, dict(type='phase', name='near', frame=2, connection='c1', serial=1, generation=1, camera_sample=None))
        self.check_mutation(m, 'out of order')

    def test_partial_message_interleaving(self):
        def m(rs):
            i = first(rs, 'write', message='aux1', offset=4); j = first(rs, 'write', message='input1'); rs.insert(i, rs.pop(j))
        self.check_mutation(m, 'interleaved')

    def test_partial_message_discontinuous(self):
        self.check_mutation(lambda rs: rs[first(rs, 'write', message='aux1', offset=4)].update(offset=5), 'interleaved or discontinuous')

    def test_socket_failure_not_reconnected(self):
        def m(rs):
            i = first(rs, 'write', message='broken', outcome='error'); rs.insert(i+1, dict(type='write', connection='c2', message='more', kind='aux', total=5, offset=0, sent=5, outcome='ok'))
        self.check_mutation(m, 'write failure must end')

    def test_disconnect_without_transition(self):
        def m(rs):
            i = first(rs, 'transition_begin', cause='disconnect'); j = first(rs, 'disconnect'); del rs[i:j]
        self.check_mutation(m, 'disconnect identity')

    def test_transition_after_poll(self):
        def m(rs):
            start = first(rs, 'transition_begin', cause='world', world_payload_size=12)
            end = first(rs, 'transition_end', published=rs[start]['new'])
            i = first(rs, 'phase', name='poll_connection') + 1
            rs[i:i] = deepcopy(rs[start:end + 1])
            # Set the current old descriptor and generation to isolate the ordering violation.
            old = rs[first(rs, 'transition_begin')]['new']
            rs[i]['old'] = deepcopy(old)
            rs[i]['new']['generation'] = old['generation'] + 1
        self.check_mutation(m, 'World transition after PollConnection')

    def test_native_declaration_not_proof(self):
        rows = records()
        rows[0]['origin'] = 'native'
        result = L.validate(rows, require_native=True)
        self.assertEqual(result['native_runtime_evidence'], 'declared_native_not_independently_authenticated')
        self.assertEqual(result['coverage']['late_result_same_serial_reconnect'], 1)

    def test_incomplete_trace(self):
        with self.assertRaisesRegex(L.TraceError, 'truncated'):
            L.validate(records()[:-1])

    def test_sequence_gap(self):
        rows = records(); rows[1]['seq'] = 2
        with self.assertRaisesRegex(L.TraceError, 'sequence gap'):
            L.validate(rows)

    def test_cli_valid_and_reject(self):
        with tempfile.TemporaryDirectory() as directory:
            p = pathlib.Path(directory) / 'trace.jsonl'
            p.write_text('\n'.join(map(json.dumps, records())) + '\n', encoding='utf-8')
            cmd = [sys.executable, '-B', L.__file__, str(p)]
            ok = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(ok.returncode, 0, ok.stderr)
            self.assertTrue(json.loads(ok.stdout)['valid'])
            bad = subprocess.run(cmd + ['--require-native'], capture_output=True, text=True)
            self.assertEqual(bad.returncode, 1)
            p.write_text('{"type":"header","type":"duplicate"}\n', encoding='utf-8')
            bad = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(bad.returncode, 1)
            self.assertIn('duplicate JSON key', bad.stderr)


if __name__ == '__main__':
    unittest.main()
