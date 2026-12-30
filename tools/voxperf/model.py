"""Intervals are milliseconds in named clocks. No causal edges from timestamp proximity."""
import math
from collections import defaultdict, deque, Counter
from statistics import median, fmean


def percentile(values, p):
    v = sorted(x for x in values if x is not None and math.isfinite(x))
    return v[max(0, math.ceil(len(v) * p / 100) - 1)] if v else None


class Histogram:
    """Mergeable fixed-width histogram. Percentiles use nearest-rank on bin edges."""

    def __init__(self, width=0.1, limit=250.0):
        self.width = width
        self.limit = limit
        self.bins = [0] * (int(limit / width) + 2)
        self.n = 0
        self.overflow = 0

    def add(self, value):
        if value is None or not math.isfinite(value) or value < 0:
            return
        self.n += 1
        if value >= self.limit:
            self.overflow += 1
            self.bins[-1] += 1
        else:
            self.bins[int(value / self.width)] += 1

    def merge(self, other):
        if self.width != other.width or self.limit != other.limit:
            raise ValueError('histogram mismatch')
        self.n += other.n
        self.overflow += other.overflow
        self.bins = [a + b for a, b in zip(self.bins, other.bins)]
        return self

    def percentile(self, p):
        if not self.n:
            return None
        rank = max(1, math.ceil(self.n * p / 100))
        seen = 0
        for i, count in enumerate(self.bins):
            seen += count
            if seen >= rank:
                return self.limit if i == len(self.bins) - 1 else (i + 1) * self.width
        return self.limit


def window(rows, lo=94, hi=96):
    if not 0 <= lo <= hi <= 100:
        raise ValueError('percentile window')
    if not rows:
        return []
    a, b = (percentile([r['ms'] for r in rows], p) for p in (lo, hi))
    return [r for r in rows if a <= r['ms'] <= b]


def union(spans):
    total = 0
    end = -math.inf
    for a, b in sorted(spans):
        total += max(0, b - max(a, end))
        end = max(b, end)
    return total


def analyze(nodes, edges, sink=None, inferred=False):
    """Longest observed branch in a single execution, with explicit completion endpoint.
    Exclusive work fragments must be non-overlapping on dependency chains.
    Wait nodes linked to a signal count only the remaining exposed suffix.
    """
    by = {x['id']: x for x in nodes}
    if len(nodes) != len(by):
        raise ValueError('duplicate event')
    children, pred, succ = (defaultdict(list) for _ in range(3))
    issues, valid = [], []
    for x in nodes:
        if x['end'] < x['start']:
            raise ValueError('negative interval')
        if x.get('parent'):
            children[x['parent']].append(x)
    for e in edges:
        a, b = e['a'], e['b']
        if e.get('inferred') and not inferred:
            continue
        if a not in by or b not in by or not e.get('proof'):
            issues.append('断链或缺少证据 ' + a + '→' + b)
            continue
        x, y = by[a], by[b]
        if x['clock'] != y['clock']:
            issues.append('时钟未校准 ' + a + '→' + b)
            continue
        if e.get('resource') and x.get('write') != y.get('read'):
            issues.append('资源版本不符')
            continue
        pred[b].append(a)
        succ[a].append(b)
        valid.append(e)
    degree = {k: len(pred[k]) for k in by}
    q = deque(k for k in by if not degree[k])
    order = []
    while q:
        u = q.popleft()
        order.append(u)
        for v in succ[u]:
            degree[v] -= 1
            if not degree[v]:
                q.append(v)
    if len(order) != len(by):
        return dict(issues=issues + ['依赖环'], path=[], edges=valid, weights={}, slack={}, busy={}, overlap={})
    weights, finish, prev, busy = {}, {}, {}, defaultdict(list)
    for k in order:
        x = by[k]
        a, b = x['start'], x['end']
        if pred[k]:
            release = max(by[j]['end'] for j in pred[k])
            if release > a and (not x.get('wait') or release > b):
                issues.append('重叠依赖需拆分 ' + k)
            a = min(b, max(a, release))
        sub = [(max(a, c['start']), min(b, c['end'])) for c in children[k]
               if (c['clock'], c['lane']) == (x['clock'], x['lane'])]
        weights[k] = max(0, b - a - union(sub))
        if not x.get('wait') and not x.get('span'):
            busy[x['clock'], x['lane']].append((a, b))
        prev[k] = max(pred[k], key=finish.get, default=None)
        finish[k] = weights[k] + finish.get(prev[k], 0)
    end = sink
    path = []
    if end in by and not issues:
        while end is not None:
            path.append(end)
            end = prev[end]
    tail = {}
    for k in reversed(order):
        if k == sink:
            tail[k] = 0
        else:
            tail[k] = max((weights[v] + tail[v] for v in succ[k] if v in tail), default=-math.inf)
    slack = {k: max(0, finish[sink] - finish[k] - v) for k, v in tail.items() if math.isfinite(v) and path}
    lanes = {'/'.join(k): union(v) for k, v in busy.items()}
    overlap = {}
    for clock in set(k[0] for k in busy):
        spans = [v for (c, _), v in busy.items() if c == clock]
        active = Counter()
        last = both = total = 0
        for t, d, l in sorted((t, d, i) for i, v in enumerate(spans) for a, b in v for t, d in [(a, 1), (b, -1)]):
            if len(active) > 1:
                both += t - last
            if active:
                total += t - last
            active[l] += d
            if not active[l]:
                del active[l]
            last = t
        overlap[clock] = [total, both]
    return dict(path=path[::-1], weights=weights, edges=valid, slack=slack, issues=issues, busy=lanes, overlap=overlap)


def simulate_what_if(nodes, edges, sink, target_id, scale=0.5, inferred=False):
    """Recompute critical path when target_id's self work is scaled by `scale` under a fixed-schedule assumption."""
    if not 0.0 <= scale <= 1.0:
        raise ValueError('scale must be in [0, 1]')
    base = analyze(nodes, edges, sink=sink, inferred=inferred)
    if base['issues'] or not base['path'] or sink not in base['weights']:
        return dict(valid=False, issues=base['issues'], caveat='固定调度假设下的估算，当前样本缺少完整关键路径')
    by = {x['id']: x for x in nodes}
    pred = defaultdict(list)
    succ = defaultdict(list)
    for e in base['edges']:
        pred[e['b']].append(e['a'])
        succ[e['a']].append(e['b'])
    degree = {k: len(pred[k]) for k in by}
    q = deque(k for k in by if not degree[k])
    order = []
    while q:
        u = q.popleft()
        order.append(u)
        for v in succ[u]:
            degree[v] -= 1
            if not degree[v]:
                q.append(v)
    w_before = base['weights']
    w_after = dict(w_before)
    if target_id in w_after:
        w_after[target_id] = round(w_after[target_id] * scale, 6)

    def longest(w):
        fin, prv = {}, {}
        for k in order:
            p = max(pred[k], key=fin.get, default=None)
            prv[k] = p
            fin[k] = w[k] + fin.get(p, 0.0)
        p_nodes = []
        cur = sink
        while cur is not None:
            p_nodes.append(cur)
            cur = prv[cur]
        return fin[sink], p_nodes[::-1]

    before_ms, before_path = longest(w_before)
    after_ms, after_path = longest(w_after)
    return dict(
        valid=True,
        target=target_id,
        scale=scale,
        before_ms=round(before_ms, 4),
        after_ms=round(after_ms, 4),
        saved_ms=round(before_ms - after_ms, 4),
        before_path=before_path,
        after_path=after_path,
        branch_switched=before_path != after_path,
        caveat='固定调度假设下的估算（重算并行分支），实际收益需配对实验验证',
    )


def classify_cost(p95_med, typ_med, trigger_rate, cp_hit_rate=0.0):
    delta = (p95_med - typ_med) if (p95_med is not None and typ_med is not None) else 0.0
    if delta >= 0.5 and cp_hit_rate >= 0.4:
        return '高频阻塞增量'
    if trigger_rate < 0.3 and (p95_med or 0.0) >= 1.0:
        return '偶发尖峰'
    if trigger_rate >= 0.7 and (typ_med or 0.0) >= 1.0:
        return '常驻成本'
    return '常规开销'


def matched(rows, minimum=100):
    """Only compare complete, stable, matched observations. Never attribute linked changes individually."""
    groups = defaultdict(lambda: defaultdict(list))
    for r in rows:
        if r.get('stable') and r.get('match') and all(x is not None for x in r['match']):
            groups[tuple(r['match'])][r['cfg']].append(r['ms'])
    for key, buckets in groups.items():
        ready = [k for k, v in buckets.items() if len(v) >= minimum]
        for b in ready[1:]:
            a = ready[0]
            yield [a, b, len(buckets[a]), len(buckets[b]), percentile(buckets[b], 95) - percentile(buckets[a], 95)]
