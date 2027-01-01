"""离屏 GUI 冒烟测试：假 J-Link 后端 + 线程化服务，验证逐发闭环与控件状态。"""
from __future__ import annotations

import json
import os
import shutil
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
sys.path.insert(0, str(Path(__file__).resolve().parent))
import support  # noqa: E402

from PySide6 import QtWidgets  # noqa: E402

from recorder import protocol as P  # noqa: E402
from recorder.archive import Settings  # noqa: E402
from recorder.gui import RecorderWindow  # noqa: E402
from recorder.session import ST_ANNOTATING, ST_IDLE, ST_WAITING  # noqa: E402

_APP = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])


def pump_until(pred, timeout=8.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        QtWidgets.QApplication.processEvents()
        if pred():
            return True
        time.sleep(0.003)
    QtWidgets.QApplication.processEvents()
    return bool(pred())


class GuiOffscreenTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="wr gui 离屏 "))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.manifest = support.make_manifest()
        self.backend = support.FakeBackend(self.manifest)
        self.settings = Settings(dll_path="C:/fake/JLink_x64.dll", probe_serial="FAKE0001",
                                 speed_khz=4000, trigger_config=dict(P.DEFAULT_TRIGGER_CONFIG))
        self.window = RecorderWindow(
            self.root, backend_factory=lambda s: self.backend, manifest=self.manifest,
            layout_path="synthetic", settings=self.settings, poll_interval=0.005)
        self.addCleanup(self._cleanup_window)

    def _cleanup_window(self):
        try:
            if self.window.service is not None:
                self.window.service.shutdown(timeout=3.0)
        except Exception:
            pass
        self.window.deleteLater()
        QtWidgets.QApplication.processEvents()

    def _capture_files(self):
        root = self.root / "captures"
        return sorted(root.rglob("*.json")) if root.exists() else []

    def test_per_shot_loop_offscreen(self):
        w = self.window
        # 未连接时开始会话不可用
        self.assertFalse(w.start_btn.isEnabled())
        w._on_connect()
        self.assertTrue(pump_until(lambda: w.state == ST_IDLE), f"state={w.state}")
        self.assertIn("112233445566778899aabbcc", w.identity_label.text())
        self.assertTrue(w.start_btn.isEnabled())
        # 开始会话 → ARM → WAITING
        w.speed_edit.setText("99")  # 旧输入在开始时必须被清空
        w._on_start()
        self.assertTrue(pump_until(lambda: w.state == ST_WAITING and self.backend.state == P.STATE_WARMUP))
        self.assertEqual(w.speed_edit.text(), "")
        self.backend.advance(P.STATE_ARMED, warmup=10000, post=0, sample_count=10016)
        self.assertTrue(pump_until(lambda: w.progress.value() == 10000))
        # 触发完成 → READY → 自动读取/保存 → 待标注（不自动再布防）
        ordered = self.backend.complete_ready()
        self.assertTrue(pump_until(lambda: w.state == ST_ANNOTATING and w.current_display is not None),
                        f"state={w.state}")
        self.assertEqual(sum(1 for r in self.backend.requests if r["opcode"] == P.OP_ARM), 1)
        self.assertIn("待人工标注", w.state_label.text())
        xs, ys = w.curve.getData()
        self.assertEqual(len(xs), 2000)  # 默认后窗15ms -> 500+1500
        self.assertEqual(float(xs[500]), 0.0)  # 触发线固定在索引500
        self.assertEqual(float(ys[0]), 2048.0)
        self.assertEqual(float(ys[500]), 2248.0)
        self.assertTrue(any("pending" in w.capture_label.text() or "待标注" in w.capture_label.text()
                            or "标注 pending" in w.capture_label.text() for _ in [0]))
        # 纵轴切换为差分电压：换算 (code-2048)*VDDA/2048，不改变原始数组
        w.y_mode.setCurrentIndex(1)
        QtWidgets.QApplication.processEvents()
        _, ys_mv = w.curve.getData()
        self.assertAlmostEqual(float(ys_mv[0]), 0.0, places=6)
        self.assertAlmostEqual(float(ys_mv[500]), 200 * 3300 / 2048, places=3)
        # 非法弹速：拒绝并提示，不释放、不改变文件
        json_files = [p for p in self._capture_files() if p.name != "session.json"]
        self.assertEqual(len(json_files), 1)
        before = json_files[0].read_bytes()
        with mock.patch.object(QtWidgets.QMessageBox, "warning", return_value=None) as warn:
            for bad in ("", "0", "-5", "nan", "inf"):
                w.speed_edit.setText(bad)
                w._on_confirm(True, True)
                QtWidgets.QApplication.processEvents()
                self.assertEqual(w.state, ST_ANNOTATING)
            self.assertGreaterEqual(warn.call_count, 5)
        self.assertEqual(json_files[0].read_bytes(), before)
        self.assertNotIn(P.OP_RELEASE, [r["opcode"] for r in self.backend.requests])
        # 有效 + 继续：先提交标注，再 RELEASE，随后自动下一发 ARM（速度框清空）
        w.speed_edit.setText("12.5")
        w.notes_edit.setText("第一发")
        w._on_confirm(True, True)
        self.assertTrue(pump_until(lambda: w.state == ST_WAITING and
                                   sum(1 for r in self.backend.requests if r["opcode"] == P.OP_ARM) == 2))
        self.assertEqual(w.speed_edit.text(), "")
        doc = json.loads(json_files[0].read_text(encoding="utf-8"))
        self.assertEqual(doc["annotation"]["status"], "valid")
        self.assertEqual(doc["annotation"]["reference_speed_mps"], 12.5)
        self.assertEqual(doc["annotation"]["annotation_revision"], 1)
        # 第二发：invalid 允许空弹速并结束会话
        ordered2 = self.backend.complete_ready()
        self.assertTrue(pump_until(lambda: w.state == ST_ANNOTATING and w.pending_json_path is not None))
        self.assertEqual(len([p for p in self._capture_files() if p.name != "session.json"]), 2)
        w.speed_edit.clear()
        w._on_confirm(False, False)
        self.assertTrue(pump_until(lambda: w.state == ST_IDLE and self.backend.state == P.STATE_IDLE))
        docs = [json.loads(p.read_text(encoding="utf-8"))
                for p in self._capture_files() if p.name != "session.json"]
        self.assertEqual(sorted(d["annotation"]["status"] for d in docs), ["invalid", "valid"])
        self.assertEqual(sum(1 for d in docs if d["annotation"]["reference_speed_mps"] is None), 1)
        self.assertEqual(w.records_list.count(), 2)
        self.assertTrue(w.start_btn.isEnabled())
        # 再开一轮并在等待中“停止会话”：取消等待并回 IDLE，不新增文件
        w._on_start()
        self.assertTrue(pump_until(lambda: w.state == ST_WAITING and self.backend.state == P.STATE_WARMUP))
        w._on_stop_session()
        self.assertTrue(pump_until(lambda: w.state == ST_IDLE and self.backend.state == P.STATE_IDLE))
        self.assertEqual(len([p for p in self._capture_files() if p.name != "session.json"]), 2)
        # 关闭窗口：服务线程收尾退出
        w.close()
        self.assertTrue(pump_until(lambda: w.service is None or w.service._thread is None or
                                   not w.service._thread.is_alive(), timeout=4.0))

    def test_arm_failure_shows_missing_qualification(self):
        w = self.window
        w._on_connect()
        self.assertTrue(pump_until(lambda: w.state == ST_IDLE))
        self.backend.set_qualification(P.QUALIFICATION_REQUIRED & ~(P.QUALIFICATION_BITS[2][1]))
        w._on_start()
        self.assertTrue(pump_until(lambda: "LIGHT_CAL" in w.qual_label.text()))
        self.assertEqual(w.state, ST_IDLE)
        self.assertEqual(w.qual_label.text().count("LIGHT_CAL"), 1)

    def test_missing_dll_reports_error_and_keeps_window(self):
        # 默认设置（DLL 路径为空）下窗口必须正常打开；连接失败在窗口日志中显示且回到未连接。
        root = Path(tempfile.mkdtemp(prefix="wr gui nodll "))
        self.addCleanup(shutil.rmtree, root, True)
        win = RecorderWindow(root, manifest=self.manifest, layout_path="synthetic",
                             settings=Settings(dll_path="", trigger_config=dict(P.DEFAULT_TRIGGER_CONFIG)),
                             poll_interval=0.01)
        self.addCleanup(win.deleteLater)
        self.addCleanup(lambda: win.service.shutdown(timeout=3.0) if win.service else None)
        self.assertTrue(win.connect_btn.isEnabled())
        win._on_connect()
        self.assertTrue(pump_until(lambda: "连接失败" in win.message_view.toPlainText()), win.message_view.toPlainText())
        self.assertEqual(win.state, "DISCONNECTED")
        self.assertTrue(win.connect_btn.isEnabled())

    def test_layout_error_blocks_writes_but_allows_retry(self):
        # 无清单时服务不创建（禁止任何 RAM 写入）；但“连接”按钮可点击以重新加载清单
        root = Path(tempfile.mkdtemp(prefix="wr gui nolayout "))
        self.addCleanup(shutil.rmtree, root, True)
        win = RecorderWindow(root, manifest=None, settings=Settings(), poll_interval=0.01)
        try:
            self.assertIsNone(win.service)
            self.assertTrue(win.connect_btn.isEnabled())
            self.assertIn("布局清单", win.info_label.text())
            win._on_connect()
            QtWidgets.QApplication.processEvents()
            self.assertIsNone(win.service)
            self.assertIn("布局清单加载失败", win.message_view.toPlainText())
            # 放入唯一清单后再点“连接”：应加载清单并创建服务（随后因空DLL路径按连接失败显示）
            support.write_manifest_file(root / "firmware" / ("0.6.0-test-" + "ab" * 6) / "recorder_layout.json")
            win._on_connect()
            self.assertTrue(pump_until(lambda: win.manifest is not None))
            self.assertIsNotNone(win.service)
            self.assertTrue(pump_until(lambda: "连接失败" in win.message_view.toPlainText()))
        finally:
            if win.service is not None:
                win.service.shutdown(timeout=3.0)
            win.deleteLater()
            QtWidgets.QApplication.processEvents()

    def test_stale_layout_setting_falls_back_and_is_cleared(self):
        root = Path(tempfile.mkdtemp(prefix="wr gui stale "))
        self.addCleanup(shutil.rmtree, root, True)
        new_manifest = support.write_manifest_file(root / "firmware" / ("0.6.0-test-" + "ab" * 6) / "recorder_layout.json")
        stale = str(root / "firmware" / "0.6.0-old-deadbeef" / "recorder_layout.json")
        settings = Settings(layout_path=stale, trigger_config=dict(P.DEFAULT_TRIGGER_CONFIG))
        win = RecorderWindow(root, manifest=None, settings=settings, poll_interval=0.01)
        self.addCleanup(win.deleteLater)
        self.addCleanup(lambda: win.service.shutdown(timeout=3.0) if win.service else None)
        self.assertIsNotNone(win.manifest)
        self.assertEqual(Path(win.layout_path).resolve(), new_manifest.resolve())
        self.assertEqual(win.layout_edit.text(), "")
        self.assertEqual(win.settings.layout_path, "")
        self.assertIsNotNone(win.service)
        self.assertTrue(win.connect_btn.isEnabled())
        self.assertIn("原布局清单路径已失效", win.message_view.toPlainText())
        stored = json.loads((win.paths.settings_file).read_text(encoding="utf-8"))
        self.assertEqual(stored["layout_path"], "")


if __name__ == "__main__":
    unittest.main()
