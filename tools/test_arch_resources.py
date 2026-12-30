import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from architecture.resources import BASELINE, SIGNALS, SIGNAL_THREADS, LedgerError, profile_sha256, validate


def profile(kinds=None, checkpoints=None, pools=None, natural=False):
    return {"schema": "voxglint-resource-profile-v1",
            "required_kinds": kinds or {"shm_lease": {"acquired": 1, "retired": 1}},
            "required_checkpoints": checkpoints or ["initial", "end"],
            "resident_pools": pools or {}, "require_natural": natural}


class Fixture:
    def __init__(self, p=None):
        self.profile = p or profile()
        self.events = []
        self.resources = {}
        self.witness = 0
        self.trace = {"schema": "voxglint-resource-ledger-v1", "capture_kind": "synthetic",
                      "baseline": BASELINE, "candidate": BASELINE, "run_id": "fixture-1",
                      "profile_sha256": profile_sha256(self.profile), "events": self.events}

    def add(self, op, thread="GT", **fields):
        self.events.append({"seq": len(self.events) + 1, "time_ns": len(self.events) * 100,
                            "thread": thread, "op": op, **fields})

    def session(self, name="S", generation=1):
        self.add("session_open", session=name)
        self.add("scene_enter", session=name, scene=generation)
        self.add("viewport_enter", session=name, viewport=generation)

    def acquire(self, id, kind="shm_lease", scope="session", storage=None, context=None, **kw):
        if context is None:
            context = {"session": "S"}
            if scope in {"scene", "viewport"}:
                context[scope] = 1
        self.add("acquire", id=id, kind=kind, owner="owner", scope=scope,
                 context=context, storage=storage or id, bytes=32, **kw)
        self.resources[id] = [kind, "in_use"]

    def action(self, op, id, thread="GT", **kw):
        self.add(op, thread=thread, id=id, owner="owner", **kw)
        if op == "retire_request":
            self.resources[id][1] = "pending_retirement"
        if op == "complete":
            self.resources[id][1] = "returned_or_destroyed"
        if op == "abandon":
            self.resources[id][1] = "connection_abandoned"

    def signal(self, id, signal, thread=None):
        self.witness += 1
        self.action("signal", id, thread or sorted(SIGNAL_THREADS[signal])[0],
                    signal=signal, witness=f"witness-{self.witness}")

    def retire(self, id, pre_worker=False):
        self.action("last_use", id)
        self.action("retire_request", id)
        for signal in SIGNALS[self.resources[id][0]]:
            if pre_worker and signal == "worker_complete":
                continue
            self.signal(id, signal)
        self.action("complete", id)

    def counts(self):
        return {"acquired": len(self.resources), **{s: sum(v[1] == s for v in self.resources.values())
                for s in ("returned_or_destroyed", "connection_abandoned", "in_use", "pending_retirement")}}

    def checkpoint(self, name):
        self.add("checkpoint", name=name, observed_counts=self.counts())

    def finish(self, session="S"):
        if session is not None:
            self.add("session_close", session=session)
        self.checkpoint("end")
        self.add("drain_start")
        self.add("finish", observed_counts=self.counts(), dropped_events=0,
                 timeout_ns=1000, drain_complete=True)
        return self

    def event(self, op, id=None, signal=None):
        return next(e for e in self.events if e["op"] == op and (id is None or e.get("id") == id)
                    and (signal is None or e.get("signal") == signal))

    def reindex(self):
        for i, e in enumerate(self.events):
            e["seq"], e["time_ns"] = i + 1, i * 100

    def insert_before(self, current, new):
        self.events.insert(self.events.index(current), {**new})
        self.reindex()

    def remove(self, event):
        self.events.remove(event)
        self.reindex()


def good_shm():
    f = Fixture()
    f.session()
    f.checkpoint("initial")
    f.acquire("lease")
    f.action("use_begin", "lease", use="read")
    f.action("use_end", "lease", use="read")
    f.retire("lease")
    return f.finish()


def good_decode():
    p = profile({"decode_job": {"acquired": 1, "retired": 1}})
    f = Fixture(p)
    f.session()
    f.checkpoint("initial")
    f.add("revision", session="S", scene=1, key="section:0:0:0", revision=1)
    f.acquire("job", kind="decode_job", scope="scene", key="section:0:0:0", revision=1)
    f.action("use_begin", "job", thread="worker", use="owned_payload")
    f.action("use_end", "job", thread="worker", use="owned_payload")
    f.signal("job", "worker_complete", "worker")
    f.action("publish", "job", target={"session": "S", "scene": 1})
    f.retire("job", pre_worker=True)
    return f.finish()


class ResourceLedgerTests(unittest.TestCase):
    def assertRejected(self, f, pattern):
        with self.assertRaisesRegex(LedgerError, pattern):
            validate(f.trace, f.profile)

    def test_shm_success(self):
        f = good_shm()
        r = validate(f.trace, f.profile)
        self.assertEqual(r["status"], "trace_valid")
        self.assertFalse(r["runtime_verified"])
        self.assertEqual(r["counts"]["returned_or_destroyed"], 1)

    def test_current_worker_can_publish_once(self):
        f = good_decode()
        self.assertEqual(validate(f.trace, f.profile)["coverage"]["decode_job"]["retired"], 1)

    def test_worker_completion_no_active_borrow(self):
        f = good_decode()
        e = f.event("use_end", "job")
        f.remove(e)
        self.assertRejected(f, "completion while borrowed")

    def test_worker_cannot_read_after_worker_completion(self):
        f = good_decode()
        e = f.event("use_begin", "job")
        f.insert_before(f.event("publish", "job"), e)
        self.assertRejected(f, "worker use after completion")

    def test_new_acquire_after_drain(self):
        f = good_shm()
        e = f.event("acquire", "lease").copy()
        e["id"] = "late"
        f.insert_before(f.event("finish"), e)
        self.assertRejected(f, "after final drain start")

    def test_no_worker_borrowed_shm(self):
        f = good_shm()
        f.event("use_begin", "lease")["thread"] = "worker"
        self.assertRejected(f, "borrowed SHM")

    def test_no_double_return(self):
        f = good_shm()
        e = f.event("signal", "lease", "producer_receipt")
        f.insert_before(f.event("complete", "lease"), e)
        self.assertRejected(f, "duplicate signal")

    def test_no_duplicate_retirement_request(self):
        f = good_shm()
        e = f.event("retire_request", "lease")
        f.insert_before(f.event("signal", "lease"), e)
        self.assertRejected(f, "duplicate retirement")

    def test_no_return_on_only_queued_ack(self):
        f = good_shm()
        f.remove(f.event("signal", "lease", "return_sent"))
        f.remove(f.event("signal", "lease", "producer_receipt"))
        self.assertRejected(f, "lacks actual completion")

    def test_no_new_session_ack(self):
        f = good_shm()
        e = f.event("signal", "lease", "return_sent")
        f.insert_before(e, {"op": "session_close", "thread": "GT", "session": "S"})
        f.insert_before(e, {"op": "session_open", "thread": "GT", "session": "S2"})
        self.assertRejected(f, "inactive session")

    def test_valid_abandon_and_same_scene_on_reconnect(self):
        f = Fixture()
        f.session()
        f.checkpoint("initial")
        f.acquire("lease")
        f.action("last_use", "lease")
        f.action("retire_request", "lease")
        f.add("session_close", session="S")
        f.action("abandon", "lease", witness="mapping-closed")
        f.session("T")
        f.acquire("lease2", context={"session": "T"})
        f.retire("lease2")
        f.finish("T")
        r = validate(f.trace, f.profile)
        self.assertEqual(r["counts"]["connection_abandoned"], 1)

    def test_abandon_not_allowed_open_session(self):
        f = good_shm()
        e = f.event("signal", "lease")
        f.insert_before(e, {"op": "abandon", "thread": "GT", "id": "lease", "owner": "owner",
                            "witness": "abandon"})
        self.assertRejected(f, "closed connection")

    def test_abandon_gpu_not_allowed(self):
        p = profile({"gpu_hud_slot": {"acquired": 1, "retired": 1}})
        f = Fixture(p)
        f.session(); f.checkpoint("initial")
        f.acquire("slot", "gpu_hud_slot", "viewport")
        f.action("last_use", "slot"); f.action("retire_request", "slot")
        f.add("session_close", session="S")
        f.action("abandon", "slot", witness="closed")
        f.finish(None)
        self.assertRejected(f, "only allowed")

    def test_no_decode_publication_after_scene_change(self):
        f = good_decode()
        f.insert_before(f.event("publish", "job"), {"op": "scene_enter", "thread": "GT",
                        "session": "S", "scene": 2})
        self.assertRejected(f, "stale")

    def test_no_decode_publication_after_revision_change(self):
        f = good_decode()
        f.insert_before(f.event("publish", "job"), {"op": "revision", "thread": "GT", "session": "S",
                        "scene": 1, "key": "section:0:0:0", "revision": 2})
        self.assertRejected(f, "stale section")

    def test_no_decode_publication_before_completion(self):
        f = good_decode()
        f.remove(f.event("signal", "job", "worker_complete"))
        self.assertRejected(f, "before worker completion")

    def test_no_duplicate_decode_result(self):
        f = good_decode()
        f.insert_before(f.event("last_use", "job"), f.event("publish", "job"))
        self.assertRejected(f, "duplicate result")

    def test_late_old_worker_can_finish_without_publish(self):
        f = good_decode()
        f.remove(f.event("publish", "job"))
        f.insert_before(f.event("signal", "job"), {"op": "session_close", "thread": "GT", "session": "S"})
        f.insert_before(f.event("signal", "job"), {"op": "session_open", "thread": "GT", "session": "T"})
        f.event("session_close")  # first one is the old closure
        [e for e in f.events if e["op"] == "session_close"][-1]["session"] = "T"
        self.assertEqual(validate(f.trace, f.profile)["counts"]["returned_or_destroyed"], 1)

    def test_gpu_fence_required(self):
        p = profile({"gpu_hud_slot": {"acquired": 1, "retired": 1}})
        f = Fixture(p); f.session(); f.checkpoint("initial")
        f.acquire("slot", "gpu_hud_slot", "viewport")
        f.retire("slot"); f.finish()
        self.assertTrue(validate(f.trace, f.profile))
        f.remove(f.event("signal", "slot", "gpu_fence"))
        self.assertRejected(f, "lacks actual completion")

    def test_gpu_storage_reuse_after_only_rt_release(self):
        p = profile({"gpu_hud_slot": {"acquired": 1, "retired": 1}})
        f = Fixture(p); f.session(); f.checkpoint("initial")
        f.acquire("slot", "gpu_hud_slot", "viewport")
        f.retire("slot"); f.finish()
        e = copy.copy(f.event("acquire", "slot")); e["id"] = "slot2"
        f.insert_before(f.event("signal", "slot", "gpu_fence"), e)
        self.assertRejected(f, "storage reused")

    def test_no_cross_owner_release(self):
        f = good_shm(); f.event("complete", "lease")["owner"] = "other"
        self.assertRejected(f, "non-owner")

    def test_no_finish_with_missing_coverage(self):
        f = Fixture(); f.session(); f.checkpoint("initial"); f.finish()
        self.assertRejected(f, "missing required resource coverage")

    def test_no_missing_checkpoint(self):
        f = good_shm(); f.remove(f.event("checkpoint"))
        self.assertRejected(f, "missing mandatory checkpoints")

    def test_no_empty_trace(self):
        f = Fixture()
        self.assertRejected(f, "missing event trace")

    def test_no_event_drop(self):
        f = good_shm(); f.event("finish")["dropped_events"] = 1
        self.assertRejected(f, "lost capture")

    def test_no_undrained(self):
        f = Fixture(); f.session(); f.checkpoint("initial")
        f.acquire("lease"); f.finish()
        self.assertRejected(f, "undrained resources")

    def test_no_finish_without_drain_start(self):
        f = good_shm(); f.remove(f.event("drain_start"))
        self.assertRejected(f, "drain start missing")

    def test_drain_deadline(self):
        f = good_shm(); f.event("finish")["timeout_ns"] = 10
        self.assertRejected(f, "exceeded timeout")

    def test_no_lifetime_reuse(self):
        f = good_shm()
        e = f.event("finish")
        for op in ("actor_open", "actor_close", "actor_open"):
            f.insert_before(e, {"op": op, "thread": "GT", "lifetime": "Actor1"})
        self.assertRejected(f, "identity reused")

    def test_no_inventory_mismatch(self):
        f = good_shm(); f.event("finish")["observed_counts"]["in_use"] = 1
        self.assertRejected(f, "inventory mismatch")

    def test_no_profile_change(self):
        f = good_shm(); f.profile["required_checkpoints"] = ["other"]
        self.assertRejected(f, "profile mismatch")

    def test_synthetic_not_natural(self):
        f = good_shm(); f.profile["require_natural"] = True
        f.trace["profile_sha256"] = profile_sha256(f.profile)
        self.assertRejected(f, "synthetic capture")

    def test_native_declared_not_runtime_certification(self):
        f = good_shm(); f.trace["capture_kind"] = "native_declared"
        r = validate(f.trace, f.profile)
        self.assertFalse(r["runtime_verified"])

    def test_unpaired_use(self):
        f = good_shm(); f.remove(f.event("use_end", "lease"))
        self.assertRejected(f, "while borrowed")

    def test_no_reused_witness(self):
        f = good_shm()
        f.event("signal", "lease", "producer_receipt")["witness"] = f.event("signal", "lease")["witness"]
        self.assertRejected(f, "witness missing or reused")

    def test_no_sequence_gap(self):
        f = good_shm(); f.event("acquire")["seq"] += 1
        self.assertRejected(f, "sequence gap")

    def test_profile_pool_limit_and_baseline(self):
        p = profile(pools={"global": {"kind": "worker_pool", "owner": "owner", "scope": "module",
                                       "baseline_count": 1, "max_count": 1, "max_bytes": 32,
                                       "reason": "process-lifetime shared workers"}})
        f = Fixture(p); f.session()
        f.add("module_open", lifetime="module-generation-1")
        f.acquire("resident", "worker_pool", "module", context={"lifetime": "module-generation-1"},
                  pool="global")
        f.checkpoint("initial"); f.acquire("lease"); f.retire("lease"); f.finish()
        self.assertEqual(validate(f.trace, p)["resident_pools"]["global"]["observed_count"], 1)
        p["resident_pools"]["global"]["baseline_count"] = 0
        f.trace["profile_sha256"] = profile_sha256(p)
        self.assertRejected(f, "baseline count")

    def test_cli_success_and_failure(self):
        f = good_shm()
        with tempfile.TemporaryDirectory() as directory:
            trace = Path(directory) / "trace.json"; p = Path(directory) / "profile.json"
            p.write_text(json.dumps(f.profile), encoding="utf-8")
            cmd = [sys.executable, str(Path(__file__).parent / "architecture" / "resources.py"),
                   str(trace), "--profile", str(p)]
            trace.write_text(json.dumps(f.trace), encoding="utf-8")
            self.assertEqual(subprocess.run(cmd, capture_output=True).returncode, 0)
            trace.write_text('{"schema":1,"schema":2}', encoding="utf-8")
            bad = subprocess.run(cmd, capture_output=True)
            self.assertEqual(bad.returncode, 1)
            self.assertIn(b"duplicate JSON key", bad.stderr)


if __name__ == "__main__":
    unittest.main()
