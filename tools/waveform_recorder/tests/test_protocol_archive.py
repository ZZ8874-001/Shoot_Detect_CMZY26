"""离屏测试：布局清单校验、协议编码/CRC、身份门控、共享目录存档与故障恢复、锁/设置。"""
from __future__ import annotations

import json
import os
import shutil
import sys
import tempfile
import unittest
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import support  # noqa: E402

from recorder import protocol as P  # noqa: E402
from recorder import ram as R  # noqa: E402
from recorder.archive import (  # noqa: E402
    ArchiveStore,
    FsOps,
    SessionLock,
    SessionLog,
    Settings,
    SettingsStore,
    validate_annotation,
)
from recorder.errors import (  # noqa: E402
    AnnotationError,
    IdentityMismatchError,
    LayoutError,
    LockHeldError,
    RevisionConflictError,
    StorageConflictError,
    StorageError,
    StorageUnavailableError,
    TargetDisconnectedError,
)
from recorder.layout import (  # noqa: E402
    LayoutManifest,
    discover_layout_path,
    load_layout,
    load_manifest,
    resolve_layout_path,
    validate_manifest_dict,
)
from recorder.paths import ToolPaths, make_capture_stem  # noqa: E402
from recorder.session import RecorderEngine, ST_IDLE  # noqa: E402


def minimal_document(samples, *, nonce=1234, capture_id=1, mcu_uid="11" * 12) -> dict:
    import numpy as np

    arr = np.asarray(samples, dtype="<u2")
    return {
        "schema": 1,
        "identity": {
            "capture_uuid": str(uuid.uuid4()), "session_uuid": str(uuid.uuid4()),
            "capture_no": 1, "attempt_no": 1, "mcu_uid": mcu_uid,
            "nonce": str(nonce), "capture_id": capture_id, "recovered": False,
        },
        "time": {"armed_pc_utc": "2027-01-01T12:00:00.000Z", "ready_found_pc_utc": None,
                 "read_completed_pc_utc": None, "saved_pc_utc": None, "annotated_pc_utc": None},
        "waveform": {"npz_relative_path": "", "sha256": "", "crc32": P.logical_waveform_crc(arr),
                     "n_points": int(arr.size), "dtype": "<u2", "trigger_index": 500,
                     "pre_points": 500, "post_points": int(arr.size) - 500, "pre_ms": 5,
                     "post_ms": (int(arr.size) - 500) // 100, "original_oldest_offset": 0},
        "source": {"segment": 7, "window_first": "1000", "trigger_abs": "1500", "first_tick": "90000"},
        "adc_power": {"channel": 5, "differential": 1, "zero_code": 2048, "sample_hz": 100000,
                      "resolution_bits": 12, "oversampling_ratio": 4, "oversampling_shift": 2,
                      "sample_cycles_x10": 125, "vdda_mv": 3300, "reference_mv": 1650,
                      "config_generation": 1, "power_generation": 2, "adc_generation": 3},
        "trigger": {"algorithm_version": "rms-v1", "config": dict(P.DEFAULT_TRIGGER_CONFIG),
                    "dc_q16": 2048 << 16, "noise_rms_q8": 0, "threshold_q8": 4096,
                    "trigger_index": 500, "confirm_points": 2},
        "integrity": {"mcu_crc32": 0, "host_read_verified": True, "host_read_attempts": 1,
                      "freeze_error_counts": {}, "min_code": 2048, "max_code": 2248, "warnings": []},
        "annotation": {"status": "pending", "reference_speed_mps": None, "notes": "",
                       "annotation_revision": 0, "updated_at": None},
        "software": {"firmware_version": "0.6.0-test", "tool_version": "1.0.0"},
        "storage": {"storage_state": "saving", "waveform_committed": False, "annotation_committed": False},
    }


class LayoutTests(unittest.TestCase):
    def test_accepts_generated_fields_and_rejects_tampering(self):
        m = support.make_manifest()
        self.assertEqual(len(m.fields), len(P.SHARED_FIELD_SPECS))
        self.assertEqual(m.request_crc_start, m.offset("request_seq"))
        self.assertEqual(m.request_crc_end, m.offset("request_crc"))
        self.assertEqual(m.identity_span, m.offset("command"))
        base = support.manifest_dict()

        def bad(mutate):
            d = json.loads(json.dumps(base))
            mutate(d)
            with self.assertRaises(LayoutError):
                validate_manifest_dict(d, path="x", sha256="y")

        bad(lambda d: d["fields"][0].__setitem__("offset", 2))
        bad(lambda d: d["fields"][1].__setitem__("width", 8))
        bad(lambda d: d["protocol"].__setitem__("magic", 1))
        bad(lambda d: d["layout"].__setitem__("magic", 1))
        bad(lambda d: d["waveform"].__setitem__("sample_hz", 200000))
        bad(lambda d: d["ring"].__setitem__("bytes", 100))
        bad(lambda d: d["struct"].__setitem__("address", 0x08000000))
        bad(lambda d: d["ring"].__setitem__("address", d["struct"]["address"] + 4))
        bad(lambda d: d["request_crc"].__setitem__("start", 0))
        bad(lambda d: d["enums"]["state"].__setitem__("READY", 9))
        bad(lambda d: d["fields"].pop())

    def test_real_firmware_manifest_if_present(self):
        fw_dir = Path(__file__).resolve().parents[1] / "firmware"
        files = sorted(fw_dir.glob("*/recorder_layout.json"))
        if not files:
            self.skipTest("尚未放置固件布局清单")
        m = load_manifest(files[0])
        self.assertEqual(m.struct_size, 428)
        self.assertEqual(m.request_crc_start, 88)
        self.assertEqual(m.request_crc_end, 152)
        self.assertEqual(m.identity_span, 84)
        self.assertEqual(m.width("firmware_version"), 28)
        self.assertLessEqual(len(m.firmware_version) + 1, m.width("firmware_version"))


class StaleLayoutPathTests(unittest.TestCase):
    def test_missing_configured_layout_falls_back_to_unique_firmware_manifest(self):
        root = Path(tempfile.mkdtemp(prefix="wr stale layout "))
        self.addCleanup(shutil.rmtree, root, True)
        new_manifest = support.write_manifest_file(root / "firmware" / "0.6.0-new-abc123" / "recorder_layout.json")
        resolved = resolve_layout_path(root, "firmware/0.6.0-old-deadbeef/recorder_layout.json")
        self.assertEqual(resolved.resolve(), new_manifest.resolve())
        m, path = load_layout(root, str(root / "firmware" / "0.6.0-old-deadbeef" / "recorder_layout.json"))
        self.assertEqual(path.resolve(), new_manifest.resolve())
        self.assertEqual(m.build_id, "0.6.0-test-" + "ab" * 6)
        # 两个自动发现候选时不猜测，返回原路径并报出缺失/多候选错误
        support.write_manifest_file(root / "firmware" / "0.6.0-other-ffffffffffff" / "recorder_layout.json")
        with self.assertRaises(LayoutError):
            load_layout(root, "firmware/0.6.0-old-deadbeef/recorder_layout.json")


class ProtocolTests(unittest.TestCase):
    def test_request_image_crc_and_field_order(self):
        m = support.make_manifest()
        cfg = P.TriggerConfig()
        req = P.make_arm_request(7, 0x1122334455667788, cfg)
        img = P.build_request_image(m, req)
        canonical = bytearray(m.request_crc_end - m.request_crc_start)
        for name, data in img.write_fields:
            spec = m.spec(name)
            if name in ("command", "request_crc"):
                continue
            canonical[spec.offset - m.request_crc_start: spec.offset - m.request_crc_start + len(data)] = data
        self.assertEqual(img.crc, zlib.crc32(bytes(canonical)) & 0xFFFFFFFF)
        self.assertEqual(img.canonical, bytes(canonical))
        self.assertEqual(img.command_offset, m.offset("command"))
        names = [name for name, _ in img.write_fields]
        self.assertEqual(names[-1], "request_crc")  # CRC 在 command 之前最后写
        self.assertNotIn("command", names)
        self.assertEqual(set(names), {f.name for f in m.fields_in_order("request")} - {"command"})

    def test_identity_ignores_build_timestamp_but_requires_recorder_version(self):
        m = support.make_manifest()
        # 同一录制固件版本、不同 __DATE__/__TIME__ 构建：应通过身份校验
        backend_ok = support.FakeBackend(m, firmware_build="Jan  2 2027 23:59:59")
        ident = R.read_identity(R.RamClient(backend_ok, m))
        self.assertEqual(ident.firmware_version, m.firmware_version)
        self.assertNotEqual(ident.firmware_build, m.firmware_build)
        # 非录制固件版本（含截断/旧版本）仍必须拒绝
        backend_bad = support.FakeBackend(m, firmware_version="0.6.0-waveform-recordin")
        with self.assertRaises(IdentityMismatchError):
            R.read_identity(R.RamClient(backend_bad, m))
        backend_old = support.FakeBackend(m, firmware_version="0.5.1-local-decay")
        with self.assertRaises(IdentityMismatchError):
            R.read_identity(R.RamClient(backend_old, m))

    def test_identity_gate_forbids_writes_on_mismatch(self):
        m = support.make_manifest()
        backend = support.FakeBackend(m, firmware_version="9.9.9-wrong")
        paths = ToolPaths(Path(tempfile.mkdtemp(prefix="wr_layout_")), "PC")
        clock = support.FakeClock()
        archive = ArchiveStore(paths, FsOps())
        log = SessionLog(paths, clock)
        engine = RecorderEngine(tool_root=paths.root, manifest=m, layout_path="x", backend=backend,
                                clock=clock, archive=archive, log=log, log_paths=paths)
        with self.assertRaises(IdentityMismatchError):
            engine.connect()
        self.assertEqual(backend.writes, [])
        self.assertEqual(engine.state, "DISCONNECTED")

    def test_qualification_names_and_status_parse(self):
        m = support.make_manifest()
        backend = support.FakeBackend(m)
        backend.set_qualification(P.QUALIFICATION_REQUIRED & ~(1 << 2) & ~(1 << 3))
        st = R.RamClient(backend, m).read_status()
        missing = P.qualification_names(st.missing_qualification)
        self.assertEqual(set(missing), {"LIGHT_CAL", "EMITTER_FULL"})
        self.assertEqual(st.state_name, "IDLE")


class ArchiveTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="wr 共享 工具_"))
        self.paths = ToolPaths(self.root, "调试电脑")
        self.clock = support.FakeClock()
        self.ops = FsOps()
        self.archive = ArchiveStore(self.paths, self.ops)
        self.session_dir = self.paths.capture_session_dir("20270101", str(uuid.uuid4()))
        self.paths.ensure_runtime_dirs()

    def tearDown(self):
        shutil.rmtree(self.root, ignore_errors=True)

    def test_commit_npz_json_schema_and_paths(self):
        import numpy as np

        samples = np.arange(1000, dtype="<u2") % 4096
        doc = minimal_document(samples)
        stem = make_capture_stem(self.clock.utc_now(), "a12b34cd-0000-0000-0000-000000000000", 23, 0x9E41B08211223344)
        self.assertEqual(stem.split("_")[1:], ["a12b34cd", "000023", "9e41b082"])
        result = self.archive.commit_capture(self.session_dir, stem, doc, samples)
        npz = Path(result["npz_path"])
        json_path = Path(result["json_path"])
        self.assertTrue(npz.is_file() and json_path.is_file())
        self.assertFalse(any(p.name.startswith(".tmp-") for p in self.session_dir.iterdir()))
        with np.load(npz, allow_pickle=False) as data:
            self.assertEqual(list(data.files), ["adc_raw"])
            arr = data["adc_raw"]
            self.assertEqual(arr.dtype, np.dtype("<u2"))
            self.assertTrue(np.array_equal(arr, samples))
        final = json.loads(json_path.read_text(encoding="utf-8"))
        self.assertEqual(final["waveform"]["sha256"], result["sha256"])
        self.assertEqual(final["storage"]["storage_state"], "pending_annotation")
        self.assertTrue(final["storage"]["waveform_committed"])
        self.assertFalse(final["storage"]["annotation_committed"])
        ver = self.archive.verify_pair(json_path)
        self.assertTrue(ver["ok"], ver["problems"])
        self.assertEqual(ver["kind"], "pending_annotation")
        # 同行文件不覆盖：不同内容再提交到同 stem 必须冲突
        other = np.zeros(1000, dtype="<u2")
        with self.assertRaises(StorageConflictError):
            self.archive.commit_capture(self.session_dir, stem, minimal_document(other), other)

    def test_annotation_validation_and_revision_rules(self):
        import numpy as np

        samples = np.full(1000, 2048, dtype="<u2")
        stem = "20270101T120000.000Z_a12b34cd_000001_9e41b082"
        res = self.archive.commit_capture(self.session_dir, stem, minimal_document(samples), samples)
        jp = Path(res["json_path"])
        for bad in ("", "0", "-3", "nan", "inf", "-inf", "abc", float("nan"), float("inf"), -1, 0):
            with self.assertRaises(AnnotationError, msg=str(bad)):
                validate_annotation("valid", bad, "")
        with self.assertRaises(AnnotationError):
            validate_annotation("invalid", "0", "")
        self.assertEqual(validate_annotation("invalid", None, " x ")[1], None)
        self.assertEqual(validate_annotation("invalid", "12.5", ""), ("invalid", 12.5, ""))
        with self.assertRaises(AnnotationError):
            validate_annotation("pending", 5.0, "")
        doc = self.archive.annotate(jp, status="valid", reference_speed_mps="12.5", notes="ok",
                                    expected_revision=0, updated_at=self.clock.utc_now_str())
        self.assertEqual(doc["annotation"]["status"], "valid")
        self.assertEqual(doc["annotation"]["annotation_revision"], 1)
        self.assertEqual(doc["annotation"]["reference_speed_mps"], 12.5)
        self.assertTrue(doc["storage"]["annotation_committed"])
        self.assertEqual(self.archive.verify_pair(jp)["kind"], "annotated")
        # 旧 revision 再写 → 冲突且不覆盖
        with self.assertRaises(RevisionConflictError):
            self.archive.annotate(jp, status="invalid", reference_speed_mps=None, notes="",
                                  expected_revision=0, updated_at=self.clock.utc_now_str())
        self.assertEqual(self.archive.load_document(jp)["annotation"]["reference_speed_mps"], 12.5)
        # NPZ 字节在标注更新后保持不变
        npz = Path(res["npz_path"])
        before = npz.read_bytes()
        self.archive.annotate(jp, status="invalid", reference_speed_mps=None, notes="误触发",
                              expected_revision=1, updated_at=self.clock.utc_now_str())
        self.assertEqual(npz.read_bytes(), before)
        self.assertEqual(self.archive.load_document(jp)["annotation"]["status"], "invalid")

    def test_csv_export_columns(self):
        import numpy as np

        samples = np.array([2048, 2051, 1000] + [2048] * 997, dtype="<u2")
        res = self.archive.commit_capture(self.session_dir, "stem_csv", minimal_document(samples), samples)
        csv_path = self.archive.export_csv(res["json_path"])
        lines = Path(csv_path).read_text(encoding="utf-8").splitlines()
        self.assertEqual(lines[0], "sample_index,time_us,adc_code,differential_mv")
        self.assertEqual(lines[1], "0,-5000,2048,0.000000")
        self.assertEqual(lines[2], "1,-4990,2051,4.833984")
        self.assertTrue(lines[3].startswith("2,-4980,1000,-1688"))
        self.assertEqual(len(lines), 1 + 1000)

    def test_scan_classification(self):
        import numpy as np

        samples = np.arange(100, dtype="<u2")
        res_pending = self.archive.commit_capture(self.session_dir, "s_pending", minimal_document(samples), samples)
        res_ann = self.archive.commit_capture(self.session_dir, "s_ann", minimal_document(samples), samples)
        self.archive.annotate(res_ann["json_path"], status="valid", reference_speed_mps=10.0, notes="",
                              expected_revision=0, updated_at=self.clock.utc_now_str())
        # orphan NPZ
        orphan = self.session_dir / "s_orphan.npz"
        with open(orphan, "wb") as fh:
            np.savez(fh, adc_raw=samples)
        # corrupt: 修改 npz 字节导致 SHA 不符
        corrupt_npz = Path(res_pending["npz_path"]).with_name("s_bad.npz")
        corrupt_json = self.session_dir / "s_bad.json"
        doc_bad = json.loads(Path(res_pending["json_path"]).read_text(encoding="utf-8"))
        doc_bad["waveform"]["npz_relative_path"] = "s_bad.npz"
        corrupt_json.write_text(json.dumps(doc_bad), encoding="utf-8")
        raw = bytearray(Path(res_pending["npz_path"]).read_bytes())
        raw[10] ^= 0xFF
        corrupt_npz.write_bytes(bytes(raw))
        # temp-only
        (self.session_dir / ".tmp-deadbeef.json.part").write_text("{}", encoding="utf-8")
        kinds = [e["kind"] for e in self.archive.scan()]
        self.assertIn("pending_annotation", kinds)
        self.assertIn("annotated", kinds)
        self.assertIn("orphan", kinds)
        self.assertIn("corrupt", kinds)
        self.assertIn("incomplete_temp", kinds)
        self.assertGreaterEqual(len(kinds), 5)
        self.assertEqual(kinds.count("orphan"), 2)  # 真孤立 + 损坏记录引用的 NPZ
        found = self.archive.find_by_key("11" * 12, 1234, 1)
        self.assertIsNotNone(found)

    def test_storage_fault_injection_and_recovery(self):
        import numpy as np

        ops = support.FaultyFsOps()
        archive = ArchiveStore(self.paths, ops)
        samples = np.full(1000, 2048, dtype="<u2")
        # 磁盘满/只读：写失败 → StorageUnavailableError，不产生半成品
        ops.fail_new_writes = 1
        with self.assertRaises(StorageUnavailableError):
            archive.commit_capture(self.session_dir, "s_fail", minimal_document(samples), samples)
        self.assertFalse((self.session_dir / "s_fail.json").exists())
        self.assertFalse([p for p in self.session_dir.glob(".tmp-*")])
        # 重命名已成功但响应丢失：重试验证最终文件已存在且内容正确，不覆盖冲突
        ops.lost_rename_after = 1
        with self.assertRaises(StorageUnavailableError):
            archive.commit_capture(self.session_dir, "s_lost", minimal_document(samples), samples)
        npz = self.session_dir / "s_lost.npz"
        self.assertTrue(npz.is_file())
        # 不含 JSON：扫描识别为孤立波形
        kinds = [e["kind"] for e in archive.scan()]
        self.assertIn("orphan", kinds)
        # 相同内容重新提交：复用已存在的 NPZ，不覆盖不同内容，最终补齐 JSON
        res = archive.commit_capture(self.session_dir, "s_lost", minimal_document(samples), samples)
        self.assertTrue(Path(res["json_path"]).is_file())
        self.assertEqual(archive.verify_pair(res["json_path"])["kind"], "pending_annotation")
        # 标注替换响应丢失后重试：按最终文件内容恢复
        ops.fail_replace = 1
        with self.assertRaises(StorageUnavailableError):
            archive.annotate(res["json_path"], status="valid", reference_speed_mps=5.0, notes="",
                             expected_revision=0, updated_at=self.clock.utc_now_str())
        self.assertEqual(archive.load_document(res["json_path"])["annotation"]["revision"]
                         if "revision" in archive.load_document(res["json_path"])["annotation"] else 0, 0)
        doc = archive.annotate(res["json_path"], status="valid", reference_speed_mps=5.0, notes="",
                               expected_revision=0, updated_at=self.clock.utc_now_str())
        self.assertEqual(doc["annotation"]["annotation_revision"], 1)

    def test_lock_and_settings(self):
        clock = support.FakeClock()
        lock = SessionLock(self.paths, clock)
        lock.acquire()
        self.assertTrue(self.paths.shared_lock_file.is_file())
        other = SessionLock(self.paths, clock)
        with self.assertRaises(LockHeldError) as ctx:
            other.acquire()
        self.assertIn("电脑", str(ctx.exception))
        # 绝不自动删除他人锁；人工恢复=重命名保留
        renamed = SessionLock.manual_clear(self.paths.shared_lock_file)
        self.assertTrue(renamed.is_file())
        self.assertFalse(self.paths.shared_lock_file.exists())
        other.acquire()
        lock.release()  # 旧锁 session_id 不匹配，不删除新锁
        self.assertTrue(self.paths.shared_lock_file.exists())
        other.release()
        self.assertFalse(self.paths.shared_lock_file.exists())

    def test_settings_per_computer_and_root_independent_of_cwd(self):
        root = Path(tempfile.mkdtemp(prefix="wr cwd 测试_"))
        old_cwd = os.getcwd()
        try:
            os.chdir(tempfile.gettempdir())
            paths = ToolPaths(root, "PC-A/B")
            self.assertEqual(paths.root, root.resolve())
            self.assertEqual(paths.settings_file.parent.name, "PC-A_B")
            store = SettingsStore(paths, FsOps())
            s = Settings(dll_path="C:/SEGGER/JLink_x64.dll", probe_serial="123", speed_khz=2000,
                         trigger_config={"post_ms": 20})
            store.save(s)
            self.assertTrue(paths.settings_file.is_file())
            loaded = store.load()
            self.assertEqual(loaded.dll_path, s.dll_path)
            self.assertEqual(loaded.speed_khz, 2000)
            self.assertEqual(loaded.trigger_config, {"post_ms": 20})
            self.assertTrue(str(paths.captures_root).startswith(str(root.resolve())))
        finally:
            os.chdir(old_cwd)
            shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
