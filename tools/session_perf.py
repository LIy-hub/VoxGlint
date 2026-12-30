#!/usr/bin/env python3
"""Session recorder sidecar. Standard library only. Never changes game settings."""
import argparse
import json
import os
import platform
import shutil
import subprocess
import sys
import time
import uuid
from pathlib import Path

from voxperf.catalog import ROOT, loom_instance
from voxperf.report import report
from voxperf.store import connect, ingest, legacy, merge_db, pack, unpack

HOME = ROOT / 'ue-renderer/Saved/VoxPerf'


def git(*args):
    try:
        return subprocess.check_output(['git', *args], cwd=ROOT, stderr=subprocess.DEVNULL, timeout=3).decode().strip()
    except (OSError, subprocess.SubprocessError):
        return 'unknown'


def note(db, sid, extra):
    with db:
        record = db.execute('select meta from sessions where id=?', (sid,)).fetchone()
        info = unpack(record[0]) if record else {}
        info.update(extra)
        db.execute('insert into sessions values(?,?,?) on conflict(id) do update set meta=excluded.meta',
                   (sid, time.time(), pack(info)))
    return info


def alive(pid):
    if not pid:
        return False
    if os.name == 'nt':
        import ctypes
        kernel = ctypes.WinDLL('kernel32')
        kernel.OpenProcess.restype = ctypes.c_void_p
        h = kernel.OpenProcess(0x100000, False, pid)
        if not h:
            return False
        try:
            return kernel.WaitForSingleObject(ctypes.c_void_p(h), 0) == 258
        finally:
            kernel.CloseHandle(ctypes.c_void_p(h))
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


def prune(db, home):
    cap = int(os.getenv('VG_PERF_MIB', '2048')) * 1024 ** 2
    directories = sorted((d for d in home.glob('run-*') if (d / 'finished').exists()), key=lambda p: p.stat().st_mtime)
    total = sum(f.stat().st_size for f in home.rglob('*') if f.is_file())
    for folder in directories:
        if total < cap * .8:
            break
        size = sum(f.stat().st_size for f in folder.glob('*') if f.is_file())
        with db:
            for table in ['events', 'frames', 'artifacts', 'cursors', 'configs', 'comparisons']:
                db.execute('delete from ' + table + ' where session=?', (folder.name,))
            db.execute('delete from sessions where id=?', (folder.name,))
            db.execute('delete from session_summaries where id=?', (folder.name,))
        total -= size
        shutil.rmtree(folder)
    if db.execute('pragma freelist_count').fetchone()[0] > 32000:
        db.execute('vacuum')


def watch(db, root, parent, game, version):
    sid = root.name
    now = time.time()
    home = root.parent
    device = home / 'device.id'
    if not device.exists():
        device.write_text(uuid.uuid4().hex)
    note(db, sid, dict(
        source='PrismFoundry 自动路线' if os.getenv('VG_PRISM_STUDY') == '1' else '正常启动',
        device=device.read_text().strip(),
        platform=platform.platform(),
        version=version,
        commit=git('rev-parse', 'HEAD'),
        dirty=bool(git('status', '--porcelain', '--untracked-files=normal')),
        start=now,
        status='采集中',
        python=sys.version.split()[0],
    ))
    prune(db, home)
    first = False
    last = 0.0
    done = None
    snapshots = {}
    total = 0
    overhead = 0.0
    last_reported_frames = 0
    while True:
        cpu = time.process_time()
        total += ingest(db, sid, root)
        for name in ['minecraftue-graphics.txt', 'minecraftue-quality.txt', 'minecraftue-clipmap.json']:
            try:
                text = (game / name).read_text(encoding='utf-8-sig')[:65536]
            except OSError:
                continue
            if snapshots.get(name) != text:
                snapshots[name] = text
                with db:
                    db.execute('insert or replace into artifacts values(?,?,?,?)',
                               (sid, str(time.time()) + '/' + name, 'request', pack(text)))
        end = (root / 'stop').exists() or not alive(parent)
        if end and not done:
            done = time.monotonic()
        count, ngame = db.execute("select count(*),sum(phase='游戏') from frames where session=?", (sid,)).fetchone()
        final = done and time.monotonic() - done > 4
        if final:
            while ingest(db, sid, root):
                pass
            count, ngame = db.execute("select count(*),sum(phase='游戏') from frames where session=?", (sid,)).fetchone()
        # Keep sidecar CPU very low: generate early report at >=20 game frames, then at most every 60-180s if new frames arrived.
        interval = max(60.0, min(180.0, count / 250.0))
        due = final or (
            count and count > last_reported_frames and (
                not last
                or (not first and (ngame or 0) >= 20)
                or time.monotonic() - last > interval
            )
        )
        if due:
            info = dict(
                status='已收尾' if final else '采集中',
                events=total,
                collectorCPU=round(overhead, 3),
                bytes=sum(x.stat().st_size for x in root.glob('*.tsv')),
                requested=snapshots,
            )
            for kind, payload in db.execute(
                "select kind,data from events where session=? and source='ue' and kind in ('B','X')", (sid,)
            ):
                row = unpack(payload)
                if kind == 'B':
                    info.update(
                        build='Shipping' if int(row[3]) else 'Development / 非 Shipping',
                        cpu=row[4], gpu=row[5], engine=row[6],
                    )
                else:
                    info['exitUE'] = True
            note(db, sid, info)
            result = report(db, sid, root / 'report.html', route=root / 'route.jsonl')
            print(json.dumps({k: result[k] for k in ('id', 'n', 'game', 'p50', 'p95', 'gpu')}, ensure_ascii=False), flush=True)
            first = first or bool(ngame and ngame >= 20)
            last = time.monotonic()
            last_reported_frames = count
        overhead += time.process_time() - cpu
        if final:
            (root / 'finished').touch()
            break
        time.sleep(0.5 if done else 1.5)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('action', choices=['start', 'watch', 'recover', 'import', 'merge', 'report', 'export', 'list'])
    p.add_argument('item', nargs='?')
    p.add_argument('--home', type=Path, default=HOME)
    p.add_argument('--parent', type=int, default=0)
    p.add_argument('--game', type=Path)
    p.add_argument('--version')
    p.add_argument('--out', type=Path)
    args = p.parse_args()
    if args.action in ('start', 'watch') and args.game is None:
        args.version, args.game = loom_instance(args.version or 'default')
    elif not args.version:
        args.version = 'unknown'
    home = args.home.resolve()
    home.mkdir(exist_ok=True, parents=True)
    if args.action == 'start':
        root = home / (time.strftime('run-%Y%m%d-%H%M%S-') + uuid.uuid4().hex[:8])
        root.mkdir()
        with (root / 'session.log').open('w', encoding='utf8') as log:
            subprocess.Popen(
                [sys.executable, '-B', str(Path(__file__).resolve()), 'watch', root.name, '--home', str(home),
                 '--parent', str(args.parent or os.getppid()), '--game', str(args.game.resolve()),
                 '--version', args.version],
                stdin=subprocess.DEVNULL, stdout=log, stderr=log, start_new_session=os.name != 'nt',
                creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0),
            )
        (home / 'latest.txt').write_text(str(root / 'report.html'), encoding='utf8')
        print(root)
        return
    db = connect(home / 'sessions.sqlite')
    if args.action == 'list':
        for sid, ts in db.execute('select id,created from sessions order by created desc'):
            print(sid, time.ctime(ts))
        return
    if args.action == 'merge':
        if not args.item:
            p.error('merge requires a source sqlite path')
        merged, skipped = merge_db(db, Path(args.item))
        print(json.dumps(dict(merged=merged, skipped=skipped), ensure_ascii=False))
        return
    sid = args.item
    if args.action == 'import':
        sid = legacy(db, args.item)
    if not sid:
        row = db.execute('select id from sessions order by created desc limit 1').fetchone()
        if not row:
            p.error('no sessions in database')
        sid = row[0]
    if Path(sid).name != sid or sid in ('.', '..'):
        p.error('invalid session id')
    root = home / sid
    root.mkdir(exist_ok=True)
    if args.action == 'watch':
        return watch(db, root, args.parent, args.game, args.version)
    if args.action == 'recover':
        note(db, sid, {'status': '日志恢复'})
        while ingest(db, sid, root):
            pass
    target = args.out or root / ('share.html' if args.action == 'export' else 'report.html')
    info = report(db, sid, target, args.action == 'export', route=root / 'route.jsonl')
    print(target, info['game'], info['p95'], info['gpu'])


if __name__ == '__main__':
    main()
