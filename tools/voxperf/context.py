"""Join by the published MC camera sample, never by the arrival time of a UE frame."""
from bisect import bisect_right
from math import dist, isfinite

from .model import union
from .store import unpack


class Nearby:
    def __init__(self, db, sid):
        self.times, self.raw, self.samples = [], [], []
        for (data,) in db.execute("select data from events where session=? and source='mc' and kind='N' order by seq", (sid,)):
            r = unpack(data)
            try:
                xyz = list(map(float, r[3:6]))
                if len(r) != 19 or not all(map(isfinite, xyz + [float(r[14])])):
                    continue
                sample = dict(missing=int(r[10]), glass=int(r[11]), front=int(r[12]),
                              lights=int(r[13]), nearest=round(float(r[14]), 2),
                              blocks=r[15], types=r[16], colors=r[17], scan=round(int(r[18])/1e6, 3))
                self.raw.append((int(r[1]), r[2], xyz, sample))
            except (ValueError, IndexError):
                continue
        self.raw.sort(key=lambda x: x[0])
        self.times = [r[0] for r in self.raw]
        self.samples = [r[3] for r in self.raw]

    def attach(self, f, link):
        if not link or not self.times or not f.get('xyz'):
            return
        stamp = link[1]
        i = bisect_right(self.times, stamp + 1000000) - 1
        if i < 0:
            return
        t, scene, xyz, sample = self.raw[i]
        if scene != str(f['scene']) or stamp-t > 800000000 or dist(xyz, f['xyz']) > 3.5:
            return
        f['ctx'] = i
        f['age'] = round((stamp-t)/1e6, 1)


def intervals(f):
    lanes = {'GT': 0, 'RT': 1, 'Graphics': 2}
    spans = [[e['id'], round(e['start'], 3), round(e['end'], 3), lanes[e['lane']]]
             for e in f['events'] if e['lane'] in lanes and e['end'] >= e['start']]
    rt = next(((a, b) for k, a, b, _ in spans if k == 'rtSpan'), None)
    gt = [(a, b) for _, a, b, lane in spans if lane == 0]
    if rt and gt:
        f['overlapMs'] = round(union((max(a, rt[0]), min(b, rt[1])) for a, b in gt
                                     if min(b, rt[1]) > max(a, rt[0])), 3)
    return spans


def read_route(path):
    import json
    events = []
    if path and path.is_file():
        with path.open(encoding='utf8') as src:
            for line in src:
                try:
                    e = json.loads(line)
                    if e['pose'] in (0, 1, 2) and len(e['requested']) == 2:
                        events.append([int(e['frame']), int(e['pose']), int(e['cycle']), *map(int, e['requested'])])
                except (KeyError, ValueError, TypeError):
                    continue
    return sorted(events)
