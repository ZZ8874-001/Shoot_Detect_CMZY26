"""离屏测试：会话引擎状态机、READY读取/重试、持久化恢复、中断/复位/重连语义。"""
from __future__ import annotations

import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import support  # noqa: E402

from recorder import protocol as P  # noqa: E402
from recorder import ram as R  # noqa: E402
from recorder.archive import ArchiveStore, FsOps, SessionLog  # noqa: E402
from recorder.errors import (  # noqa: E402
    AnnotationError,
    BackendUnavailableError,
    RecorderToolError,
    RevisionConflictError,
    StorageUnavailableError,
    TargetDisconnectedError,
)
from recorder.paths import ToolPaths  # noqa: E402
from recorder.session import (  # noqa: E402
    RecorderEngine,
    RecorderService,
    ST_ANNOTATING,
    ST_DISCONNECTED,
    ST_IDLE,
    ST_RECOVERABLE_ERROR,
    ST_WAITING,
)


class EngineTestBase(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="wr engine "))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.clock = support.FakeClock()
        self.manifest = support.make_manifest()

    def make_engine(self, backend=None, ops=None, log=None):
        backend = backend or support.FakeBackend(self.manifest, mcu_uid="112233445566778899aabbcc")
        paths = ToolPaths(self.root, "TESTPC")
        paths.ensure_runtime_dirs()
        ops = ops or FsOps()
        archive = ArchiveStore(paths, ops)
        self.events: list[tuple[str, dict]] = []
        log = log or SessionLog(paths, self.clock, ops)
        engine = RecorderEngine(
            tool_root=self.root, manifest=self.manifest, layout_path="synthetic",
            backend=backend, clock=self.clock, archive=archive, log=log, log_paths=paths,
            emit=lambda ev, payload: self.events.append((ev, dict(payload))),
        )
        return engine, backend, archive, paths, ops

    def event_names(self):
        return [e for e, _ in self.events]

    def files(self):
        root = self.root / "captures"
        if not root.exists():
            return []
        return sorted(p for p in root.rglob("*") if p.is_file())

    def json_files(self):
        return [p for p in self.files() if p.suffix == ".json" and p.name != "session.json"]

    def npz_files(self):
        return [p for p in self.files() if p.suffix == ".npz"]


class FlowTests(EngineTestBase):
    def test_full_shot_annotation_continue_and_end(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self.assertEqual(engine.state, ST_IDLE)
        cfg = P.TriggerConfig(post_ms=5, dc_shift=12, rms_points=16, min_rms=16, noise_mult_q8=1024, confirm_points=2)
        self.assertTrue(engine.start_session(cfg))
        self.assertEqual(engine.state, ST_WAITING)
        self.assertEqual(backend.state, P.STATE_WARMUP)
        self.assertEqual(engine.active_capture_id, 1)
        first_nonce = engine.active_nonce
        self.assertNotEqual(first_nonce, 0)
        # WARMUP -> ARMED 进度
        backend.advance(P.STATE_ARMED, warmup=10000, post=0, sample_count=10016)
        st = engine.poll()
        self.assertEqual(engine.state, ST_WAITING)
        self.assertTrue(any(e == "status" for e in self.event_names()))
        # 触发完成 -> READY：读取、校验、提交 NPZ/JSON，进入 ANNOTATING；不自动重新布防
        ordered = backend.complete_ready(window_first=1000, first_tick=90000)
        n_arm = sum(1 for r in backend.requests if r["opcode"] == P.OP_ARM)
        engine.poll()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(sum(1 for r in backend.requests if r["opcode"] == P.OP_ARM), n_arm)
        jsons = self.json_files()
        npzs = self.npz_files()
        self.assertEqual(len(jsons), 1)
        self.assertEqual(len(npzs), 1)
        doc = json.loads(jsons[0].read_text(encoding="utf-8"))
        self.assertEqual(doc["annotation"]["status"], "pending")
        self.assertEqual(doc["identity"]["capture_no"], 1)
        self.assertEqual(doc["identity"]["nonce"], str(first_nonce))
        self.assertEqual(doc["identity"]["capture_id"], 1)
        self.assertEqual(doc["waveform"]["n_points"], 1000)
        self.assertEqual(doc["waveform"]["trigger_index"], 500)
        self.assertEqual(doc["source"]["window_first"], "1000")
        self.assertEqual(doc["source"]["trigger_abs"], "1500")
        self.assertEqual(doc["source"]["first_tick"], "90000")
        self.assertEqual(doc["adc_power"]["vdda_mv"], 3300)
        self.assertEqual(doc["integrity"]["min_code"], 2048)
        self.assertEqual(doc["integrity"]["max_code"], 2248)
        self.assertTrue(doc["storage"]["waveform_committed"])
        self.assertEqual(doc["storage"]["storage_state"], "pending_annotation")
        with np.load(npzs[0], allow_pickle=False) as data:
            arr = data["adc_raw"]
            self.assertEqual(arr.dtype, np.dtype("<u2"))
            self.assertTrue(np.array_equal(arr, ordered))
        # 待标注期间禁止再布防
        with self.assertRaises(RecorderToolError):
            engine.start_session(cfg)
        # 无效弹速：engine 抛 AnnotationError，状态/文件不变
        before = jsons[0].read_bytes()
        for bad in ("", "0", "-1", "nan", "inf"):
            with self.assertRaises(AnnotationError):
                engine.confirm_annotation("valid", bad, "", True)
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(jsons[0].read_bytes(), before)
        # 有效并继续：先提交标注，再 RELEASE，再自动 ARM（新 nonce/新 seq）
        engine.confirm_annotation("valid", "12.5", "第一发", True)
        self.assertEqual(engine.state, ST_WAITING)
        self.assertEqual(backend.state, P.STATE_WARMUP)
        self.assertEqual(engine.active_capture_id, 2)
        self.assertNotEqual(engine.active_nonce, first_nonce)
        self.assertEqual([r["opcode"] for r in backend.requests], [P.OP_ARM, P.OP_RELEASE, P.OP_ARM])
        seqs = [r["seq"] for r in backend.requests]
        self.assertEqual(seqs, sorted(set(seqs)))
        doc1 = json.loads(jsons[0].read_text(encoding="utf-8"))
        self.assertEqual(doc1["annotation"]["status"], "valid")
        self.assertEqual(doc1["annotation"]["reference_speed_mps"], 12.5)
        self.assertEqual(doc1["annotation"]["annotation_revision"], 1)
        self.assertEqual(doc1["annotation"]["notes"], "第一发")
        self.assertTrue(doc1["storage"]["annotation_committed"])
        self.assertEqual(archive.verify_pair(jsons[0])["kind"], "annotated")
        # 第二发：极值/波形不同 + 标注 invalid（允许无弹速）并结束
        ordered2 = np.full(1000, 2100, dtype="<u2")
        ordered2[500:520] = 1900
        backend.complete_ready(ordered=ordered2)
        engine.poll()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 2)
        engine.confirm_annotation("invalid", None, "误触发", False)
        self.assertEqual(engine.state, ST_IDLE)
        self.assertEqual(backend.state, P.STATE_IDLE)
        self.assertFalse(engine.session_active)
        self.assertIn("session_ended", self.event_names())
        doc2 = json.loads(self.json_files()[1].read_text(encoding="utf-8"))
        self.assertEqual(doc2["annotation"]["status"], "invalid")
        self.assertIsNone(doc2["annotation"]["reference_speed_mps"])
        self.assertEqual(doc2["identity"]["capture_no"], 2)
        # 弹速不自动带入下一发：第二发 JSON/标注从空开始（pending→invalid 空），会话日志完整
        sessions = [p for p in self.files() if p.name == "session.json"]
        self.assertEqual(len(sessions), 1)
        sdoc = json.loads(sessions[0].read_text(encoding="utf-8"))
        self.assertEqual(len(sdoc["captures"]), 2)
        logs = list((self.root / "logs").rglob("*.jsonl"))
        self.assertEqual(len(logs), 1)
        log_events = [json.loads(line)["event"] for line in logs[0].read_text(encoding="utf-8").splitlines()]
        for expected in ("session_start", "arm_request", "arm_ok", "saved", "annotated", "release_request",
                         "released"):
            self.assertIn(expected, log_events)

    def test_storage_failure_keeps_ready_and_retries(self):
        ops = support.FaultyFsOps()
        engine, backend, archive, paths, _ = self.make_engine(ops=ops)
        engine.connect()
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        backend.complete_ready()
        ops.fail_new_writes = 1
        engine.poll()
        self.assertEqual(engine.state, ST_RECOVERABLE_ERROR)
        self.assertEqual(engine.recoverable["phase"], "save")
        self.assertEqual(backend.state, P.STATE_READY)
        self.assertEqual(self.json_files(), [])
        self.assertNotIn(P.OP_RELEASE, [r["opcode"] for r in backend.requests])
        self.assertIsNotNone(engine.pending_in_memory)
        engine.retry()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 1)
        # 标注替换失败：保持 ANNOTATING 与 revision，重试成功后才 RELEASE
        ops.fail_replace = 1
        with self.assertRaises(StorageUnavailableError):
            engine.confirm_annotation("valid", 9.5, "", False)
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertNotIn(P.OP_RELEASE, [r["opcode"] for r in backend.requests])
        engine.confirm_annotation("valid", 9.5, "", False)
        self.assertEqual(engine.state, ST_IDLE)
        doc = json.loads(self.json_files()[0].read_text(encoding="utf-8"))
        self.assertEqual(doc["annotation"]["annotation_revision"], 1)
        self.assertEqual(doc["annotation"]["reference_speed_mps"], 9.5)

    def test_cancel_wait_and_stop_semantics(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        cfg = P.TriggerConfig(post_ms=5)
        self.assertTrue(engine.start_session(cfg))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        self.assertTrue(engine.cancel_wait())
        self.assertEqual(engine.state, ST_IDLE)
        self.assertEqual(backend.state, P.STATE_IDLE)
        self.assertEqual(self.json_files(), [])
        self.assertIn("attempt_cancelled", self.event_names())
        self.assertEqual([r["opcode"] for r in backend.requests], [P.OP_ARM, P.OP_CANCEL, P.OP_RELEASE])
        # 空闲时的取消等待应抛出可读错误
        with self.assertRaises(RecorderToolError):
            engine.cancel_wait()
        # POST 阶段“停止会话”：当前一发收完保存后结束；默认 cancel scope=0 返回 BUSY
        self.assertTrue(engine.start_session(cfg))
        backend.advance(P.STATE_POST, post=120, sample_count=10120)
        engine.poll()
        res = engine.stop_session()
        self.assertEqual(res["action"], "finish_current")
        self.assertTrue(engine.stop_after_shot)
        self.assertFalse(engine.cancel_wait())  # BUSY
        self.assertIn("cancel_busy_post", self.event_names())
        self.assertEqual(engine.state, ST_WAITING)
        backend.complete_ready()
        engine.poll()
        self.assertEqual(engine.state, ST_ANNOTATING)
        engine.confirm_annotation("valid", 10.0, "", True)  # 即使点“继续”，停止请求优先
        self.assertEqual(engine.state, ST_IDLE)
        self.assertFalse(engine.session_active)
        self.assertEqual(backend.state, P.STATE_IDLE)
        self.assertEqual(sum(1 for r in backend.requests if r["opcode"] == P.OP_ARM), 2)

    def test_abort_current_scope_post_and_confirm(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        cfg = P.TriggerConfig(post_ms=5)
        self.assertTrue(engine.start_session(cfg))
        backend.advance(P.STATE_POST, post=77, sample_count=10077)
        engine.poll()
        self.assertTrue(engine.abort_current())
        self.assertEqual(backend.state, P.STATE_ABORTED)
        self.assertEqual(backend.reason, P.REASON_CANCELLED)
        self.assertEqual(backend.requests[-1]["scope"], P.CANCEL_POST)
        self.assertIsNotNone(engine.orphan_abort)
        self.assertEqual(engine.orphan_abort["reason"], P.REASON_CANCELLED)
        self.assertEqual(engine.state, ST_IDLE)
        self.assertEqual(self.json_files(), [])
        with self.assertRaises(RecorderToolError):
            engine.start_session(cfg)
        self.assertTrue(engine.confirm_abort_release())
        self.assertIsNone(engine.orphan_abort)
        self.assertEqual(backend.state, P.STATE_IDLE)
        self.assertEqual(engine.state, ST_IDLE)

    def test_unexpected_abort_requires_human_confirm(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.abort(P.REASON_SEGMENT, sample_count=321)
        engine.poll()
        self.assertEqual(engine.state, ST_IDLE)
        self.assertEqual(engine.orphan_abort["reason"], P.REASON_SEGMENT)
        self.assertEqual(engine.orphan_abort["sample_count"], 321)
        self.assertEqual(self.json_files(), [])
        self.assertIn("aborted", self.event_names())
        aborted_ev = [p for e, p in self.events if e == "aborted"][0]
        self.assertEqual(aborted_ev["reason_name"], "SEGMENT")
        with self.assertRaises(RecorderToolError):
            engine.start_session(P.TriggerConfig(post_ms=5))
        self.assertTrue(engine.confirm_abort_release())
        self.assertEqual(backend.state, P.STATE_IDLE)
        logs = list((self.root / "logs").rglob("*.jsonl"))
        lines = [json.loads(x) for x in logs[0].read_text(encoding="utf-8").splitlines()]
        self.assertTrue(any(x["event"] == "attempt_aborted" and x.get("reason") == P.REASON_SEGMENT for x in lines))


class ReadRecoveryTests(EngineTestBase):
    def _prep_ready(self, engine, backend):
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        backend.complete_ready()

    def test_crc_failure_three_attempts_then_retry(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self._prep_ready(engine, backend)
        backend.corrupt_ring_attempts = 3
        engine.poll()
        self.assertEqual(engine.state, ST_RECOVERABLE_ERROR)
        self.assertEqual(engine.recoverable["phase"], "read")
        self.assertEqual(backend.state, P.STATE_READY)
        self.assertNotIn(P.OP_RELEASE, [r["opcode"] for r in backend.requests])
        self.assertEqual(self.json_files(), [])
        engine.retry()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 1)
        doc = json.loads(self.json_files()[0].read_text(encoding="utf-8"))
        self.assertGreaterEqual(doc["integrity"]["host_read_attempts"], 1)
        with np.load(self.npz_files()[0], allow_pickle=False) as data:
            self.assertTrue(np.array_equal(data["adc_raw"], backend.last_ordered))

    def test_torn_descriptor_and_short_read_are_retried(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self._prep_ready(engine, backend)
        backend.tear_publish_seq = 2
        backend.short_reads = 1
        # 直接走 read_ready：撕裂发布序号/短读在内部有限重试后仍能成功
        res = R.read_ready(backend, self.manifest, engine.active_nonce,
                           engine.active_capture_id, self.clock)
        self.assertTrue(res.verified)
        self.assertEqual(res.descriptor.crc32, backend.freeze["f_crc32"])
        self.assertTrue(np.array_equal(res.samples, backend.last_ordered))
        engine.poll()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 1)

    def test_reset_mid_capture_detected(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        backend.reset()
        engine.poll()
        self.assertEqual(engine.state, ST_IDLE)
        self.assertIn("attempt_lost", self.event_names())
        self.assertIn("possible_reset", self.event_names())
        self.assertEqual(self.json_files(), [])

    def test_connection_loss_resync_then_read(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        backend.unplugged = True
        with self.assertRaises(TargetDisconnectedError):
            engine.poll()
        backend.unplugged = False
        engine.on_backend_error(TargetDisconnectedError("USB 拔出"))
        self.assertEqual(engine.state, ST_RECOVERABLE_ERROR)
        self.assertEqual(engine.recoverable["phase"], "connection")
        # 重连期间板端收满：resync 只重查身份与状态，再按 READY 读取
        backend.complete_ready()
        engine.resync()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 1)
        doc = json.loads(self.json_files()[0].read_text(encoding="utf-8"))
        self.assertEqual(doc["identity"]["nonce"], str(engine.active_nonce))

    def test_recover_ready_on_connect_and_existing_pending(self):
        # 板上已有未知 READY（例如上一份 GUI 崩溃）
        backend = support.FakeBackend(self.manifest)
        backend.active_config = P.TriggerConfig(post_ms=5)
        backend.capture_counter = 5
        backend.current_nonce = 0xCAFEBABE12345678
        backend.current_capture_id = 5
        ordered = backend.complete_ready()
        engine, backend2, archive, paths, _ = self.make_engine(backend=backend)
        engine.connect()
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(len(self.json_files()), 1)
        doc = json.loads(self.json_files()[0].read_text(encoding="utf-8"))
        self.assertTrue(doc["identity"]["recovered"])
        self.assertIsNone(doc["time"]["armed_pc_utc"])
        self.assertIn("recovered", doc["time"]["arm_time_note"])
        self.assertEqual(doc["identity"]["nonce"], str(0xCAFEBABE12345678))
        self.assertEqual(doc["identity"]["capture_id"], 5)
        with self.assertRaises(RecorderToolError):
            engine.start_session(P.TriggerConfig(post_ms=5))
        engine.confirm_annotation("valid", 8.0, "恢复", False)
        self.assertEqual(engine.state, ST_IDLE)
        self.assertEqual(backend.state, P.STATE_IDLE)
        # 第二份 GUI（新引擎、同工具根）再次发现同一 READY：复用已归档的待标注/已标注 JSON，不重复写文件
        backend.current_nonce = 0xCAFEBABE12345678
        backend.current_capture_id = 6
        backend.capture_counter = 6
        backend.state = P.STATE_WARMUP
        backend.complete_ready()
        files_before = self.files()
        backend.reads.clear()
        engine2, _, _, _, _ = self.make_engine(backend=backend)
        engine2.connect()
        self.assertEqual(engine2.state, ST_ANNOTATING)
        # 新 key（capture_id=6）不存在于归档 → 新增一份 recovered 记录
        self.assertEqual(len([p for p in self.json_files() if p.name != "session.json"]), 2)
        engine2.confirm_annotation("invalid", None, "", False)
        self.assertIsInstance(backend2, support.FakeBackend)

    def test_existing_pending_reused_without_new_files(self):
        backend = support.FakeBackend(self.manifest)
        backend.active_config = P.TriggerConfig(post_ms=5)
        backend.capture_counter = 2
        backend.current_nonce = 0x1234
        backend.current_capture_id = 2
        backend.complete_ready()
        engine, _, _, _, _ = self.make_engine(backend=backend)
        engine.connect()
        self.assertEqual(engine.state, ST_ANNOTATING)
        count_before = len(self.files())
        ring_reads_before = sum(1 for a, _ in backend.reads if self.manifest.ring_address <= a < self.manifest.struct_address)
        # 模拟又一份 GUI：同一 READY 未标注，应复用归档记录而非新建
        engine2, _, _, _, _ = self.make_engine(backend=backend)
        engine2.connect()
        self.assertEqual(engine2.state, ST_ANNOTATING)
        self.assertEqual(len(self.files()), count_before)
        ring_reads_after = sum(1 for a, _ in backend.reads if self.manifest.ring_address <= a < self.manifest.struct_address)
        self.assertEqual(ring_reads_after, ring_reads_before)  # 未重新读取波形
        self.assertEqual(engine2.pending_capture["existing"], True)
        engine2.confirm_annotation("valid", 7.5, "", False)
        self.assertEqual(backend.state, P.STATE_IDLE)


class GateTests(EngineTestBase):
    def test_arm_rejected_when_qualification_missing_or_busy(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        backend.set_qualification(P.QUALIFICATION_REQUIRED & ~(1 << 2))
        self.assertFalse(engine.start_session(P.TriggerConfig(post_ms=5)))
        self.assertEqual(engine.state, ST_IDLE)
        failed = [p for e, p in self.events if e == "arm_failed"][-1]
        self.assertEqual(failed["result"], P.RESULT_NOT_READY)
        self.assertIn("LIGHT_CAL", failed["missing"])
        # 目标已有未释放窗口：ARM 返回 BUSY
        backend.set_qualification(P.QUALIFICATION_REQUIRED)
        backend.state = P.STATE_READY
        backend.current_nonce = 0x55
        backend.current_capture_id = 9
        self.assertFalse(engine.start_session(P.TriggerConfig(post_ms=5)))
        failed = [p for e, p in self.events if e == "arm_failed"][-1]
        self.assertEqual(failed["result"], P.RESULT_BUSY)

    def test_invalid_trigger_parameters_rejected_locally(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        bad = P.TriggerConfig(post_ms=61)
        with self.assertRaises(AnnotationError):
            engine.start_session(bad)
        self.assertEqual(backend.requests, [])
        self.assertEqual(engine.state, ST_IDLE)

    def test_engine_reports_annotation_revision_conflict(self):
        engine, backend, archive, paths, _ = self.make_engine()
        engine.connect()
        self.assertTrue(engine.start_session(P.TriggerConfig(post_ms=5)))
        backend.advance(P.STATE_ARMED, warmup=10000)
        engine.poll()
        backend.complete_ready()
        engine.poll()
        jp = self.json_files()[0]
        # 外部并发修改 revision
        doc = archive.load_document(jp)
        doc["annotation"]["annotation_revision"] = 5
        jp.write_text(json.dumps(doc), encoding="utf-8")
        with self.assertRaises(RevisionConflictError):
            engine.confirm_annotation("valid", 5.0, "", False)
        self.assertEqual(engine.state, ST_ANNOTATING)
        self.assertEqual(backend.state, P.STATE_READY)


class ServiceTests(unittest.TestCase):
    def test_backend_created_lazily_and_connect_failure_is_reported(self):
        root = Path(tempfile.mkdtemp(prefix="wr service "))
        self.addCleanup(shutil.rmtree, root, True)
        manifest = support.make_manifest()
        calls = []

        def factory(settings):
            calls.append(settings)
            raise BackendUnavailableError("未找到 J-Link DLL：''")

        events = []
        service = RecorderService(
            tool_root=root, manifest=manifest, layout_path="synthetic", backend_factory=factory,
            settings=__import__("recorder.archive", fromlist=["Settings"]).Settings(),
            clock=support.FakeClock(), poll_interval=0.005,
            emit=lambda ev, payload: events.append((ev, payload)))
        try:
            # 构造服务/窗口时不应创建后端（此前默认空 DLL 路径会在此抛异常导致窗口关闭）
            self.assertEqual(calls, [])
            service.start()
            with self.assertRaises(BackendUnavailableError):
                service.connect(timeout=3.0)
            self.assertEqual(len(calls), 1)
            self.assertEqual(service.engine.state, ST_DISCONNECTED)
            self.assertIsNone(service.engine.backend)
            self.assertTrue(any(ev == "error" and p.get("phase") == "connect" and "连接失败" in p.get("message", "")
                                for ev, p in events))
            # 连接失败后窗口应可再次点击连接（状态回到 DISCONNECTED）
            with self.assertRaises(BackendUnavailableError):
                service.connect(timeout=3.0)
            self.assertEqual(len(calls), 2)
        finally:
            service.shutdown(timeout=3.0)


if __name__ == "__main__":
    unittest.main()
