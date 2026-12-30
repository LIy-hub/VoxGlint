"""P0 resource ledger verifier, schema v1. This checks evidence, not instrumentation.

Run with the same frozen capture profile for A/B. A synthetic or native-declared
fixture is never a certificate of actual UE/GPU behavior.
"""
from __future__ import annotations

import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import sys

BASELINE = "ef956056f5e521341ee90e022f8057ef6e52989f"
# Required completion observations, in causal order after last CPU use.
# The collector must emit them at the real completion observation point.
SIGNALS = {
    "shm_lease": ("return_queued", "return_sent", "producer_receipt"),
    "decode_job": ("worker_complete",),
    "atlas_read": ("worker_complete", "file_closed"),
    "atlas_texture": ("rt_release", "gpu_fence"),
    "atlas_binding": ("rt_release",),
    "cpu_hud_slot": ("cpu_upload_complete",),
    "gpu_hud_slot": ("rt_release", "gpu_fence"),
    "gpu_hud_pool": ("rt_release", "gpu_fence", "handle_closed"),
    "raster_view": ("rt_release", "gpu_fence"),
    "water_view": ("rt_release", "gpu_fence"),
    "clipmap_page": ("worker_complete",),
    "clipmap_allocation": ("rt_release", "gpu_fence"),
    "os_handle": ("handle_closed",),
    "worker_pool": ("worker_complete",),
}
SCOPES = {
    "shm_lease": {"session"}, "decode_job": {"scene"}, "atlas_read": {"scene"},
    "atlas_texture": {"actor", "scene"}, "atlas_binding": {"scene"},
    "cpu_hud_slot": {"viewport"}, "gpu_hud_slot": {"viewport"},
    "gpu_hud_pool": {"viewport"}, "raster_view": {"scene"}, "water_view": {"scene"},
    "clipmap_page": {"scene"}, "clipmap_allocation": {"scene", "actor"},
    "os_handle": {"session", "viewport", "actor"}, "worker_pool": {"actor", "module"},
}
REVISIONED = {"decode_job", "atlas_read", "clipmap_page"}
THREADS = {"GT", "RT", "RHI", "GPU", "worker", "Fabric", "observer"}
SIGNAL_THREADS = {
    "return_queued": {"GT"}, "return_sent": {"GT"}, "producer_receipt": {"Fabric"},
    "worker_complete": {"worker", "GT", "observer"}, "file_closed": {"worker", "GT"},
    "rt_release": {"RT", "RHI"}, "gpu_fence": {"GT", "RT", "RHI", "GPU", "observer"},
    "cpu_upload_complete": {"RT", "RHI", "GT"}, "handle_closed": {"GT", "RT", "RHI", "worker", "Fabric"},
}
STATES = ("returned_or_destroyed", "connection_abandoned", "in_use", "pending_retirement")


class LedgerError(ValueError):
    pass


def require(ok, message):
    if not ok:
        raise LedgerError(message)


def ident(x):
    return isinstance(x, str) and bool(x) and x.strip() == x


def integer(x, minimum=0):
    return type(x) is int and x >= minimum


def keys(obj, required, optional=()):
    require(isinstance(obj, dict), "expected object")
    missing = set(required) - obj.keys()
    extra = obj.keys() - set(required) - set(optional)
    require(not missing and not extra, f"missing fields {sorted(missing)}; unexpected fields {sorted(extra)}")


def unique_json(pairs):
    obj = {}
    for key, val in pairs:
        require(key not in obj, f"duplicate JSON key {key}")
        obj[key] = val
    return obj


def read_json(path):
    def bad_number(s):
        raise LedgerError(f"non-finite JSON number: {s}")

    return json.loads(Path(path).read_text(encoding="utf-8"), object_pairs_hook=unique_json,
                      parse_constant=bad_number)


def scope_fields(scope):
    return {
        "session": ("session",), "scene": ("session", "scene"),
        "viewport": ("session", "viewport"), "actor": (), "module": (),
    }[scope]


class Ledger:
    def __init__(self, profile):
        keys(profile, {"schema", "required_kinds", "required_checkpoints", "resident_pools", "require_natural"})
        require(profile["schema"] == "voxglint-resource-profile-v1", "unsupported profile schema")
        require(type(profile["require_natural"]) is bool, "require_natural must be boolean")
        require(isinstance(profile["required_kinds"], dict) and profile["required_kinds"],
                "profile must require at least one resource kind")
        for kind, limits in profile["required_kinds"].items():
            require(kind in SIGNALS, f"unknown required kind {kind}")
            keys(limits, {"acquired", "retired"})
            require(integer(limits["acquired"], 1) and integer(limits["retired"], 1)
                    and limits["retired"] <= limits["acquired"], "invalid coverage minima")
        require(isinstance(profile["required_checkpoints"], list) and profile["required_checkpoints"]
                and all(ident(x) for x in profile["required_checkpoints"])
                and len(set(profile["required_checkpoints"])) == len(profile["required_checkpoints"]),
                "invalid required checkpoints")
        require(isinstance(profile["resident_pools"], dict), "invalid pools")
        for pool, p in profile["resident_pools"].items():
            require(ident(pool), "invalid pool")
            keys(p, {"kind", "owner", "scope", "baseline_count", "max_count", "max_bytes", "reason"})
            require(p["kind"] in SCOPES and p["scope"] in {"actor", "module"}
                    and p["scope"] in SCOPES[p["kind"]] and ident(p["owner"]) and ident(p["reason"])
                    and integer(p["baseline_count"]) and integer(p["max_count"], 1)
                    and p["baseline_count"] <= p["max_count"] and integer(p["max_bytes"], 1),
                    "invalid resident pool limits")
        self.profile = profile
        self.resources = {}
        self.slots = {}
        self.sessions = set()
        self.active_session = None
        self.scene = None
        self.viewport = None
        self.revisions = {}
        self.checkpoints = {}
        self.issued_witnesses = set()
        self.actors = set()
        self.modules = set()
        self.used_lifetimes = {"actor": set(), "module": set()}
        self.complete = False
        self.drain_started = None
        self.previous_timestamp = -1
        self.next_seq = 1

    def counts(self):
        states = Counter(x["state"] for x in self.resources.values())
        counts = {"acquired": len(self.resources), **{k: states[k] for k in STATES}}
        require(counts["acquired"] == sum(counts[k] for k in STATES), "internal accounting mismatch")
        return counts

    def current(self, r):
        c = r["context"]
        if r["scope"] == "actor":
            return c["lifetime"] in self.actors
        if r["scope"] == "module":
            return c["lifetime"] in self.modules
        return (self.active_session == c["session"]
                and (r["scope"] != "scene" or self.scene == c["scene"])
                and (r["scope"] != "viewport" or self.viewport == c["viewport"]))

    def resource(self, e):
        require(ident(e.get("id")) and e["id"] in self.resources, "unknown resource")
        r = self.resources[e["id"]]
        require(ident(e.get("owner")) and e["owner"] == r["owner"], "non-owner operation")
        require(r["state"] in {"in_use", "pending_retirement"}, "operation after terminal state")
        return r

    def witness(self, e):
        require(ident(e["witness"]) and e["witness"] not in self.issued_witnesses,
                "completion witness missing or reused")
        self.issued_witnesses.add(e["witness"])

    def free(self, r, state):
        r["state"] = state
        require(self.slots[r["storage"]] == r["id"], "storage owner mismatch")
        del self.slots[r["storage"]]

    def context(self, e, scope):
        fields = scope_fields(scope) + (("lifetime",) if scope in {"actor", "module"} else ())
        require(isinstance(e, dict) and set(e) == set(fields)
                and all(ident(e[k]) if k in {"session", "lifetime"} else integer(e[k], 1)
                        for k in fields), "invalid scope context")
        return e.copy()

    def event(self, e):
        common = {"seq", "time_ns", "thread", "op"}
        require(not self.complete, "events after finish")
        require(isinstance(e, dict) and common <= e.keys(), "missing event fields")
        require(integer(e["seq"], 1) and e["seq"] == self.next_seq, "event sequence gap or duplicate")
        require(integer(e["time_ns"]) and e["time_ns"] >= self.previous_timestamp,
                "non-monotonic event capture clock")
        require(isinstance(e["thread"], str) and e["thread"] in THREADS, "unknown thread")
        self.next_seq += 1
        self.previous_timestamp = e["time_ns"]
        op = e["op"]
        if op in {"session_open", "session_close"}:
            keys(e, common | {"session"})
            require(e["thread"] == "GT" and ident(e["session"]), "bad session event")
            s = e["session"]
            if op == "session_open":
                require(self.active_session is None and s not in self.sessions, "session reuse or overlap")
                self.sessions.add(s)
                self.active_session = s
                self.scene = self.viewport = None
            else:
                require(self.active_session == s, "wrong closing session")
                # Mapping must not close while anyone is borrowing it.
                require(not any(r["kind"] == "shm_lease" and r["context"]["session"] == s and r["uses"]
                                for r in self.resources.values()), "mapping closed while SHM borrowed")
                self.active_session = self.scene = self.viewport = None
            return
        if op in {"scene_enter", "viewport_enter"}:
            field = op.split("_")[0]
            keys(e, common | {"session", field})
            require(e["thread"] == "GT" and self.active_session is not None
                    and e["session"] == self.active_session and integer(e[field], 1), "bad generation event")
            last = getattr(self, field)
            require(last is None or e[field] > last, "local generation reuse or regression")
            setattr(self, field, e[field])
            return
        if op in {"actor_open", "actor_close", "module_open", "module_close"}:
            keys(e, common | {"lifetime"})
            role, action = op.split("_")
            lifetimes = self.actors if role == "actor" else self.modules
            require(e["thread"] == "GT" and ident(e["lifetime"]), "bad lifetime event")
            if action == "open":
                require(e["lifetime"] not in self.used_lifetimes[role], "lifetime identity reused")
                lifetimes.add(e["lifetime"])
                self.used_lifetimes[role].add(e["lifetime"])
            else:
                require(e["lifetime"] in lifetimes, "unknown lifetime close")
                lifetimes.remove(e["lifetime"])
            return
        if op == "revision":
            keys(e, common | {"session", "scene", "key", "revision"})
            require(e["thread"] == "GT" and self.active_session is not None and self.scene is not None
                    and e["session"] == self.active_session and e["scene"] == self.scene
                    and ident(e["key"]) and integer(e["revision"], 1), "bad revision update")
            key = (e["session"], e["scene"], e["key"])
            require(e["revision"] > self.revisions.get(key, 0), "non-increasing revision")
            self.revisions[key] = e["revision"]
            return
        if op == "acquire":
            keys(e, common | {"id", "kind", "owner", "scope", "context", "storage", "bytes"},
                 {"key", "revision", "pool"})
            require(all(ident(e[k]) for k in ("id", "kind", "owner", "scope", "storage")),
                    "invalid resource identity")
            require(e["kind"] in SCOPES and e["scope"] in SCOPES[e["kind"]], "kind/scope mismatch")
            require(self.drain_started is None, "new resource after final drain start")
            require(integer(e["bytes"]), "invalid byte count")
            require(e["id"] not in self.resources and e["storage"] not in self.slots,
                    "resource identity reused or storage reused before completion")
            ctx = self.context(e["context"], e["scope"])
            r = {**e, "context": ctx, "state": "in_use", "uses": set(),
                 "last_use": False, "signals": [], "published": False}
            require(self.current(r), "acquire on stale scope")
            if e["kind"] in REVISIONED:
                require(ident(e.get("key")) and integer(e.get("revision"), 1)
                        and self.revisions.get((ctx["session"], ctx["scene"], e["key"])) == e["revision"],
                        "acquire without current revision")
            else:
                require("key" not in e and "revision" not in e, "revision on non-revisioned resource")
            if "pool" in e:
                require(ident(e["pool"]) and e["pool"] in self.profile["resident_pools"], "undeclared pool")
                p = self.profile["resident_pools"][e["pool"]]
                require(all(p[k] == e[k] for k in ("owner", "scope", "kind")), "pool membership mismatch")
            self.resources[e["id"]] = r
            self.slots[e["storage"]] = e["id"]
            self.pool_limits()
            return
        if op in {"transfer", "use_begin", "use_end", "last_use", "retire_request", "signal", "complete",
                  "abandon", "publish"}:
            extra = {
                "transfer": {"new_owner"}, "use_begin": {"use"}, "use_end": {"use"},
                "last_use": set(), "retire_request": set(), "signal": {"signal", "witness"},
                "complete": set(), "abandon": {"witness"}, "publish": {"target"},
            }[op]
            keys(e, common | {"id", "owner"} | extra)
            r = self.resource(e)
            if op == "transfer":
                require(r["state"] == "in_use" and not r["uses"] and not r["last_use"]
                        and self.current(r) and ident(e["new_owner"]) and e["new_owner"] != r["owner"]
                        and "pool" not in r, "invalid ownership transfer")
                r["owner"] = e["new_owner"]
            elif op == "use_begin":
                require(ident(e["use"]) and e["use"] not in r["uses"] and not r["last_use"]
                        and r["state"] == "in_use" and self.current(r), "invalid new use")
                require(r["kind"] != "shm_lease" or e["thread"] in {"GT", "Fabric"},
                        "worker or GPU borrowed SHM; detached copy required")
                require(e["thread"] != "worker" or "worker_complete" not in r["signals"],
                        "worker use after completion")
                r["uses"].add(e["use"])
            elif op == "use_end":
                require(ident(e["use"]) and e["use"] in r["uses"], "end without matching begin")
                r["uses"].remove(e["use"])
            elif op == "last_use":
                require(not r["uses"] and not r["last_use"], "last-use while borrowed or repeated")
                r["last_use"] = True
            elif op == "retire_request":
                require(r["state"] == "in_use", "duplicate retirement request")
                r["state"] = "pending_retirement"
            elif op == "signal":
                # Completion of a worker can precede GT consumption/publication.
                # All disposal/return signals still require retirement plus last use.
                if e["signal"] == "worker_complete":
                    require(not r["uses"], "worker completion while borrowed")
                    require(r["kind"] != "worker_pool" or r["state"] == "pending_retirement",
                            "pool completion before retirement")
                else:
                    require(r["state"] == "pending_retirement" and r["last_use"] and not r["uses"],
                            "signal before retirement or last use")
                required = SIGNALS[r["kind"]]
                n = len(r["signals"])
                require(n < len(required) and e["signal"] == required[n], "wrong, missing, or duplicate signal")
                require(e["thread"] in SIGNAL_THREADS[e["signal"]], "signal from wrong observation thread")
                # A queued/sent return has no validity after the old connection is retired.
                if r["kind"] == "shm_lease":
                    require(self.active_session == r["context"]["session"], "SHM acknowledgement on inactive session")
                self.witness(e)
                r["signals"].append(e["signal"])
            elif op == "complete":
                require(r["state"] == "pending_retirement" and r["last_use"] and not r["uses"]
                        and tuple(r["signals"]) == SIGNALS[r["kind"]], "retirement lacks actual completion signals")
                self.free(r, "returned_or_destroyed")
            elif op == "abandon":
                require(r["kind"] == "shm_lease" and r["state"] == "pending_retirement"
                        and r["context"]["session"] in self.sessions
                        and self.active_session != r["context"]["session"]
                        and not r["uses"] and r["last_use"]
                        and "producer_receipt" not in r["signals"] and e["thread"] == "GT",
                        "abandon only allowed for old closed connection's non-returned SHM lease")
                self.witness(e)
                self.free(r, "connection_abandoned")
            elif op == "publish":
                require(r["kind"] != "shm_lease" and r["state"] == "in_use" and not r["last_use"] and self.current(r)
                        and r["context"] == e["target"] and e["thread"] == "GT",
                        "stale or unauthorized publication")
                if r["kind"] in REVISIONED:
                    require("worker_complete" in r["signals"] and not r["published"],
                            "publication before worker completion or duplicate result")
                    r["published"] = True
                    ctx = r["context"]
                    require(self.revisions[(ctx["session"], ctx["scene"], r["key"])] == r["revision"],
                            "stale section/request/page revision publication")
            return
        if op == "checkpoint":
            keys(e, common | {"name", "observed_counts"})
            require(ident(e["name"]) and e["name"] not in self.checkpoints, "checkpoint reused")
            require(isinstance(e["observed_counts"], dict)
                    and all(integer(x) for x in e["observed_counts"].values())
                    and self.counts() == e["observed_counts"],
                    "external inventory disagrees with event ledger")
            self.checkpoints[e["name"]] = {**self.counts(), "time_ns": e["time_ns"],
                "resident_counts": {name: self.pool_count(name) for name in self.profile["resident_pools"]}}
            self.pool_limits()
            return
        if op == "drain_start":
            keys(e, common)
            require(self.drain_started is None and self.active_session is None, "bad final drain start")
            self.drain_started = e["time_ns"]
            return
        if op == "finish":
            keys(e, common | {"observed_counts", "dropped_events", "timeout_ns", "drain_complete"})
            require(e["drain_complete"] is True and integer(e["timeout_ns"], 1)
                    and integer(e["dropped_events"]) and e["dropped_events"] == 0,
                    "incomplete drain or lost capture events")
            require(self.drain_started is not None and e["time_ns"] - self.drain_started <= e["timeout_ns"],
                    "drain start missing or drain exceeded timeout")
            require(isinstance(e["observed_counts"], dict)
                    and all(integer(x) for x in e["observed_counts"].values())
                    and self.counts() == e["observed_counts"], "final inventory mismatch")
            require(set(self.profile["required_checkpoints"]) <= self.checkpoints.keys(),
                    "missing mandatory checkpoints")
            ordered = [self.checkpoints[k]["time_ns"] for k in self.profile["required_checkpoints"]]
            require(all(a < b for a, b in zip(ordered, ordered[1:])), "checkpoint order or time separation invalid")
            first = self.checkpoints[self.profile["required_checkpoints"][0]]
            for pool, spec in self.profile["resident_pools"].items():
                require(first["resident_counts"][pool] == spec["baseline_count"],
                        "resident baseline count disagrees with first checkpoint " + pool)
            require(self.active_session is None, "connection still open at final drain")
            unresolved = [r["id"] for r in self.resources.values()
                          if r["state"] in {"in_use", "pending_retirement"}
                          and not (r["state"] == "in_use" and "pool" in r and not r["uses"]
                                   and not r["last_use"] and self.current(r))]
            require(not unresolved, "undrained resources: " + ", ".join(sorted(unresolved)))
            for kind, minima in self.profile["required_kinds"].items():
                items = [r for r in self.resources.values() if r["kind"] == kind]
                retired = sum(r["state"] == "returned_or_destroyed" for r in items)
                require(len(items) >= minima["acquired"] and retired >= minima["retired"],
                        "missing required resource coverage " + kind)
            self.pool_limits()
            self.complete = True
            return
        raise LedgerError(f"unknown operation {op!r}")

    def pool_count(self, name):
        return sum(r.get("pool") == name and r["state"] == "in_use" for r in self.resources.values())

    def pool_limits(self):
        for name, p in self.profile["resident_pools"].items():
            resources = [r for r in self.resources.values() if r.get("pool") == name
                         and r["state"] in {"in_use", "pending_retirement"}]
            require(len(resources) <= p["max_count"] and sum(r["bytes"] for r in resources) <= p["max_bytes"],
                    "resident pool upper bound exceeded " + name)


def profile_sha256(profile):
    return hashlib.sha256(json.dumps(profile, sort_keys=True, separators=(",", ":"),
                                     ensure_ascii=False).encode("utf-8")).hexdigest()


def validate(trace, profile):
    keys(trace, {"schema", "capture_kind", "baseline", "candidate", "run_id", "events", "profile_sha256"})
    require(trace["profile_sha256"] == profile_sha256(profile), "capture profile mismatch")
    require(trace["schema"] == "voxglint-resource-ledger-v1", "unsupported trace schema")
    require(trace["baseline"] == BASELINE and ident(trace["run_id"]), "wrong baseline or run identity")
    require(isinstance(trace["candidate"], str) and len(trace["candidate"]) == 40
            and all(c in "0123456789abcdef" for c in trace["candidate"]), "candidate must be a full SHA")
    require(trace["capture_kind"] in {"synthetic", "native_declared"}, "unknown capture kind")
    require(isinstance(trace["events"], list) and trace["events"], "missing event trace")
    ledger = Ledger(profile)
    require(not ledger.profile["require_natural"] or trace["capture_kind"] == "native_declared",
            "synthetic capture cannot satisfy a natural-evidence profile")
    for i, event in enumerate(trace["events"], 1):
        try:
            ledger.event(event)
        except (LedgerError, KeyError, TypeError) as exc:
            raise LedgerError(f"event {i}: {exc}") from exc
    require(ledger.complete, "trace missing terminal finish")
    return {"status": "trace_valid", "capture_kind": trace["capture_kind"],
            "runtime_verified": False, "counts": ledger.counts(), "checkpoints": ledger.checkpoints,
            "run_id": trace["run_id"], "candidate": trace["candidate"], "profile_sha256": trace["profile_sha256"],
            "coverage": {k: {"acquired": sum(r["kind"] == k for r in ledger.resources.values()),
                             "retired": sum(r["kind"] == k and r["state"] == "returned_or_destroyed"
                                            for r in ledger.resources.values())} for k in SIGNALS},
            "resident_pools": {k: {**p, "observed_count": sum(
                r.get("pool") == k and r["state"] == "in_use" for r in ledger.resources.values())}
                for k, p in profile["resident_pools"].items()}}


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("trace", type=Path)
    p.add_argument("--profile", required=True, type=Path)
    a = p.parse_args(argv)
    try:
        result = validate(read_json(a.trace), read_json(a.profile))
        print(json.dumps(result, indent=2, sort_keys=True))
    except (OSError, LedgerError, KeyError, TypeError, ValueError) as exc:
        print(json.dumps({"status": "rejected", "runtime_verified": False, "error": str(exc)}),
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
