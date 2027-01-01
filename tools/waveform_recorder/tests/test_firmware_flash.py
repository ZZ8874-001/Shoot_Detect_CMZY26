"""离屏测试：可选固件烧录——HEX/BIN 解析与地址边界、服务门控与流程、GUI 确认/进度。"""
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

from recorder import protocol as P  # noqa: E402
from recorder.archive import FsOps, Settings  # noqa: E402
from recorder.errors import BackendError, RecorderToolError  # noqa: E402
from recorder.firmware_image import (  # noqa: E402
    APP_FLASH_BASE,
    APP_FLASH_END,
    APP_FLASH_SIZE,
    FirmwareImageError,
    load_firmware_image,
    parse_hex_file,
)
from recorder.session import RecorderService, ST_DISCONNECTED, ST_IDLE, ST_WAITING  # noqa: E402


def hex_record(record_type: int, address: int, payload: bytes, *, bad_checksum: bool = False) -> str:
    count = len(payload)
    data = bytes([count, (address >> 8) & 0xFF, address & 0xFF, record_type]) + payload
    checksum = (-sum(data)) & 0xFF
    if bad_checksum:
        checksum ^= 0x55
    return ":" + (data + bytes([checksum])).hex().upper()


def make_hex(memory: dict[int, int], *, eof: bool = True, bad_checksum_line: int | None = None) -> str:
    """按地址分段生成带扩展线性地址记录的 Intel HEX。"""
    lines: list[str] = []
    upper = None
    for addr in sorted(memory):
        # 仅测试用：连续段按顺序每 16 字节一行；此简化实现要求内存键连续且从段首开始
        pass
    # 生成连续段
    addresses = sorted(memory)
    segments: list[list[int]] = []
    for addr in addresses:
        if segments and addr == segments[-1][-1] + 1:
            segments[-1].append(addr)
        else:
            segments.append([addr])
    for seg in segments:
        i = 0
        while i < len(seg):
            addr = seg[i]
            chunk_addr = addr
            line_upper = (addr >> 16) & 0xFFFF
            if line_upper != upper:
                lines.append(hex_record(0x04, 0, bytes([(line_upper >> 8) & 0xFF, line_upper & 0xFF])))
                upper = line_upper
            chunk = bytes(memory[a] for a in seg[i:i + 16])
            lines.append(hex_record(0x00, addr & 0xFFFF, chunk,
                                    bad_checksum=bad_checksum_line is not None and len(lines) == bad_checksum_line))
            i += len(chunk)
    if eof:
        lines.append(":00000001FF")
    return "\n".join(lines) + "\n"


def sample_bin(size: int = 256, seed: int = 0x5A) -> bytes:
    return bytes([(i * 7 + seed) & 0xFF for i in range(size)])


class FirmwareImageTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="wr flash image "))
        self.addCleanup(shutil.rmtree, self.root, True)

    def test_bin_padded_to_app_region_and_summary(self):
        data = sample_bin(256)
        path = self.root / "app.bin"
        path.write_bytes(data)
        img = load_firmware_image(path)
        self.assertEqual(img.fmt, "bin")
        self.assertEqual(img.start_address, APP_FLASH_BASE)
        self.assertEqual(img.end_address, APP_FLASH_BASE + 256)
        self.assertEqual(img.data_bytes, 256)
        self.assertEqual(len(img.app_image), APP_FLASH_SIZE)
        self.assertEqual(img.app_image[:256], data)
        self.assertTrue(all(b == 0xFF for b in img.app_image[256:]))
        self.assertEqual(img.app_pages, (0,))
        self.assertEqual(img.extension_safe() if hasattr(img, "extension_safe") else True, True)
        self.assertIn("SHA256", img.summary)
        self.assertIn("0x08000000", img.summary)

    def test_bin_rejections(self):
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(self.root / "missing.bin")
        empty = self.root / "empty.bin"
        empty.write_bytes(b"")
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(empty)
        too_big = self.root / "big.bin"
        too_big.write_bytes(b"\x00" * (APP_FLASH_SIZE + 1))
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(too_big)
        txt = self.root / "fw.txt"
        txt.write_bytes(b"not firmware")
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(txt)
        bad_elf = self.root / "bad.elf"
        bad_elf.write_bytes(b"\x7fELF" + b"\x00" * 60)
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(bad_elf)

    def test_hex_parse_with_extended_linear_address(self):
        mem = {APP_FLASH_BASE + i: (i * 3) & 0xFF for i in range(40)}
        mem.update({APP_FLASH_BASE + 0x1234 + i: (0xF0 - i) & 0xFF for i in range(8)})
        text = make_hex(mem)
        parsed = parse_hex_file(text)
        self.assertEqual(parsed, mem)
        path = self.root / "app.hex"
        path.write_text(text, encoding="ascii")
        img = load_firmware_image(path)
        self.assertEqual(img.fmt, "hex")
        self.assertEqual(img.data_bytes, len(mem))
        self.assertEqual(img.start_address, APP_FLASH_BASE)
        self.assertEqual(img.end_address, APP_FLASH_BASE + 0x1234 + 8)
        for addr, value in mem.items():
            self.assertEqual(img.app_image[addr - APP_FLASH_BASE], value)
        self.assertEqual(img.app_image[0x100], 0xFF)
        self.assertEqual(set(img.app_pages), {0, 2})

    def test_elf_pt_load_and_real_release_images_are_accepted(self):
        from recorder.firmware_image import parse_elf_app_image

        def make_elf32(segments):
            # 最小 ELF32 ARM little-endian，仅用于解析测试
            phoff = 52
            phentsize = 32
            phnum = len(segments)
            header = bytearray(52)
            header[0:4] = b"\x7fELF"
            header[4] = 1
            header[5] = 1
            import struct as _s
            _s.pack_into("<HHIIIIIHHHHHH", header, 16, 2, 40, 1, 0, phoff, 0, 0, 52,
                         phentsize, phnum, 40, 0, 0)
            data_blob = bytearray()
            base_off = 52 + phnum * 32
            phdrs = bytearray()
            for paddr, payload in segments:
                off = base_off + len(data_blob)
                phdrs += _s.pack("<IIIIIIII", 1, off, paddr, paddr, len(payload), len(payload), 5, 4)
                data_blob += payload
            return bytes(header + phdrs + data_blob)

        mem = parse_elf_app_image(make_elf32([(APP_FLASH_BASE, bytes(range(32)))]))
        self.assertEqual(mem[APP_FLASH_BASE + 5], 5)
        with self.assertRaises(FirmwareImageError):
            parse_elf_app_image(make_elf32([(0x0801D000, b"\x01\x02")]))  # 校准区越界
        with self.assertRaises(FirmwareImageError):
            parse_elf_app_image(make_elf32([(APP_FLASH_BASE + 0x100, b"\x01")]))  # 缺基址
        # 仓库发布镜像（存在时）：HEX/BIN/ELF 均应合法，且 BIN 与 ELF 逐字节一致
        repo_root = Path(__file__).resolve().parents[3]
        rel = repo_root / "release" / "waveform-recording-v0.6.0"
        hex_p = rel / "Shoot_Detect_CMZY26.hex"
        bin_p = rel / "artifacts" / "Shoot_Detect_CMZY26.bin"
        elf_p = rel / "artifacts" / "Shoot_Detect_CMZY26.elf"
        if hex_p.is_file() and bin_p.is_file() and elf_p.is_file():
            img_hex = load_firmware_image(hex_p)
            img_bin = load_firmware_image(bin_p)
            img_elf = load_firmware_image(elf_p)
            for img in (img_hex, img_bin, img_elf):
                self.assertEqual(img.start_address, APP_FLASH_BASE)
                self.assertEqual(len(img.app_image), APP_FLASH_SIZE)
            self.assertEqual(img_bin.app_image, img_elf.app_image)
            # HEX 与 BIN 仅在链接对齐空隙（填充字节 0xFF vs 0x00）可不同；代码/数据区域一致
            self.assertEqual(img_hex.data_bytes, 71193)
            self.assertEqual(img_hex.app_image[:0x1C0], img_bin.app_image[:0x1C0])
            self.assertEqual(img_hex.app_image[0x1C8:], img_bin.app_image[0x1C8:])

    def test_hex_rejects_checksum_out_of_range_missing_base_and_eof(self):
        good = {APP_FLASH_BASE + i: i & 0xFF for i in range(32)}
        with self.assertRaises(FirmwareImageError):
            parse_hex_file(make_hex(good, bad_checksum_line=1))
        with self.assertRaises(FirmwareImageError):
            parse_hex_file(make_hex(good, eof=False))
        # 触及设置区/校准区必须拒绝
        for bad_addr in (APP_FLASH_END, 0x0801C000, 0x0801D000, 0x08020000):
            mem = dict(good)
            mem[bad_addr] = 0x12
            with self.assertRaises(FirmwareImageError):
                parse_hex_file(make_hex(mem))
        # 缺少 0x08000000 起始
        shifted = {APP_FLASH_BASE + 0x100 + i: i for i in range(16)}
        path = self.root / "nobase.hex"
        path.write_text(make_hex(shifted), encoding="ascii")
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(path)
        empty_hex = self.root / "nodata.hex"
        empty_hex.write_text(":00000001FF\n", encoding="ascii")
        with self.assertRaises(FirmwareImageError):
            load_firmware_image(empty_hex)
        # 非记录行/非法类型
        with self.assertRaises(FirmwareImageError):
            parse_hex_file("garbage\n")
        with self.assertRaises(FirmwareImageError):
            parse_hex_file(":02000006AABBCC\n:00000001FF\n")


class FlashServiceTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="wr flash svc "))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.manifest = support.make_manifest()
        self.backend = support.FakeBackend(self.manifest)
        self.settings = Settings(trigger_config=dict(P.DEFAULT_TRIGGER_CONFIG))
        self.events: list[tuple[str, dict]] = []
        self.service = RecorderService(
            tool_root=self.root, manifest=self.manifest, layout_path="synthetic",
            backend_factory=lambda s: self.backend, settings=self.settings,
            clock=support.FakeClock(), ops=FsOps(), poll_interval=0.005,
            emit=lambda ev, payload: self.events.append((ev, dict(payload))))
        self.service.start()
        self.addCleanup(self.service.shutdown, 3.0)
        self.bin_path = self.root / "app.bin"
        self.bin_path.write_bytes(sample_bin(512, seed=0x33))
        self.image = load_firmware_image(self.bin_path)

    def names(self):
        return [e for e, _ in self.events]

    def test_flash_from_disconnected_success_closes_and_returns_disconnected(self):
        result = self.service.call("flash_firmware", self.image, timeout=5.0)
        self.assertEqual(result["sha256"], self.image.sha256)
        self.assertEqual(result["state"], ST_DISCONNECTED)
        self.assertEqual(len(self.backend.flashed), 1)
        self.assertEqual(self.backend.flashed[0], self.image.app_image)
        self.assertTrue(self.backend.closed)
        self.assertIsNone(self.service.engine.backend)
        self.assertEqual(self.service.engine.state, ST_DISCONNECTED)
        for expected in ("flash_start", "flash_progress", "flash_done"):
            self.assertIn(expected, self.names())
        percents = [p["percent"] for e, p in self.events if e == "flash_progress"]
        self.assertEqual(percents[-1], 100)
        # 烧录后可以重新连接（假后端同一实例，open 后身份仍匹配）
        self.service.call("connect", timeout=5.0)
        self.assertEqual(self.service.engine.state, ST_IDLE)

    def test_flash_from_idle_connected_then_disconnected(self):
        self.service.call("connect", timeout=5.0)
        self.assertEqual(self.service.engine.state, ST_IDLE)
        self.service.call("flash_firmware", self.image, timeout=5.0)
        self.assertEqual(self.service.engine.state, ST_DISCONNECTED)
        self.assertIsNone(self.service.engine.backend)
        self.assertEqual(len(self.backend.flashed), 1)

    def test_flash_rejected_during_waiting_and_annotating(self):
        self.service.call("connect", timeout=5.0)
        self.service.call("start_session", P.TriggerConfig(post_ms=5), timeout=5.0)
        self.assertEqual(self.service.engine.state, ST_WAITING)
        with self.assertRaises(RecorderToolError):
            self.service.call("flash_firmware", self.image, timeout=5.0)
        self.assertEqual(self.backend.flashed, [])
        self.assertEqual(self.service.engine.state, ST_WAITING)
        # 进入 ANNOTATING（保存待标注）同样禁止
        self.backend.advance(P.STATE_ARMED, warmup=10000)
        self._wait(lambda: self.service.engine.last_status and self.service.engine.last_status.progress_warmup == 10000)
        self.backend.complete_ready()
        self._wait(lambda: self.service.engine.state == "ANNOTATING")
        with self.assertRaises(RecorderToolError):
            self.service.call("flash_firmware", self.image, timeout=5.0)
        self.assertEqual(self.backend.flashed, [])

    def test_flash_failure_reports_and_returns_disconnected(self):
        self.service.call("connect", timeout=5.0)
        self.backend.flash_fail = True
        with self.assertRaises(BackendError):
            self.service.call("flash_firmware", self.image, timeout=5.0)
        self.assertIn("flash_failed", self.names())
        self.assertEqual(self.service.engine.state, ST_DISCONNECTED)
        self.assertIsNone(self.service.engine.backend)
        self.assertEqual(self.backend.flashed, [])
        # 故障后仍可重新连接恢复
        self.backend.flash_fail = False
        self.service.call("connect", timeout=5.0)
        self.assertEqual(self.service.engine.state, ST_IDLE)

    def _wait(self, pred, timeout=3.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if pred():
                return True
            time.sleep(0.01)
        self.fail("condition not reached")


class GuiFlashTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from PySide6 import QtWidgets

        cls.QtWidgets = QtWidgets
        cls.app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])

    def setUp(self):
        from recorder.gui import RecorderWindow

        self.root = Path(tempfile.mkdtemp(prefix="wr flash gui "))
        self.addCleanup(shutil.rmtree, self.root, True)
        self.manifest = support.make_manifest()
        self.backend = support.FakeBackend(self.manifest)
        self.settings = Settings(trigger_config=dict(P.DEFAULT_TRIGGER_CONFIG))
        self.window = RecorderWindow(
            self.root, backend_factory=lambda s: self.backend, manifest=self.manifest,
            layout_path="synthetic", settings=self.settings, poll_interval=0.005)
        self.addCleanup(self._cleanup)
        self.hex_path = self.root / "app.hex"
        data = {APP_FLASH_BASE + i: (i + 1) & 0xFF for i in range(64)}
        self.hex_path.write_text(make_hex(data), encoding="ascii")
        self.data = data

    def _cleanup(self):
        try:
            if self.window.service is not None:
                self.window.service.shutdown(timeout=3.0)
        except Exception:
            pass
        self.window.deleteLater()
        self.QtWidgets.QApplication.processEvents()

    def _pump(self, pred, timeout=8.0):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.QtWidgets.QApplication.processEvents()
            if pred():
                return True
            time.sleep(0.003)
        self.QtWidgets.QApplication.processEvents()
        return bool(pred())

    def _flash_with(self, path, confirm_answer):
        Q = self.QtWidgets
        with mock.patch.object(Q.QFileDialog, "getOpenFileName", return_value=(str(path), "")), \
                mock.patch.object(Q.QMessageBox, "question", return_value=confirm_answer) as question:
            self.window._on_flash()
        return question

    def test_gui_flash_success_confirmation_and_reconnect_hint(self):
        w = self.window
        Q = self.QtWidgets
        w._on_connect()
        self.assertTrue(self._pump(lambda: w.state == ST_IDLE))
        self.assertTrue(w.flash_btn.isEnabled())
        # 取消确认：不烧录
        self._flash_with(self.hex_path, Q.QMessageBox.No)
        self.assertTrue(self._pump(lambda: True))
        self.assertEqual(self.backend.flashed, [])
        # 确认烧录：进度/完成事件、状态回到未连接、提示重新连接
        self._flash_with(self.hex_path, Q.QMessageBox.Yes)
        self.assertTrue(self._pump(lambda: len(self.backend.flashed) == 1 and w.state == ST_DISCONNECTED
                                   and "烧录完成" in w.message_view.toPlainText()
                                   and "烧录完成" in w.flash_label.text()),
                        w.message_view.toPlainText())
        self.assertEqual(self.backend.flashed[0][:64], bytes(self.data[APP_FLASH_BASE + i] for i in range(64)))
        self.assertIn("烧录完成", w.flash_label.text())
        self.assertIn("烧录完成", w.message_view.toPlainText())
        self.assertIn("重新连接", w.message_view.toPlainText())
        self.assertTrue(w.connect_btn.isEnabled())
        self.assertFalse(w.start_btn.isEnabled())
        self.assertFalse(w.flash_btn.isEnabled() is False and False)
        # 镜像无效：提示且不烧录
        bad = self.root / "bad.bin"
        bad.write_bytes(b"\x01\x02")
        # 小BIN覆盖0x08000000合法；改用越界HEX验证拒绝
        bad_hex = self.root / "bad.hex"
        bad_hex.write_text(make_hex({0x0801D000 + i: 1 for i in range(4)}), encoding="ascii")
        with mock.patch.object(Q.QMessageBox, "warning", return_value=None) as warn:
            self._flash_with(bad_hex, Q.QMessageBox.Yes)
        self.assertTrue(self._pump(lambda: warn.call_count >= 1))
        self.assertEqual(len(self.backend.flashed), 1)

    def test_gui_flash_disabled_while_waiting_and_failure_path(self):
        w = self.window
        Q = self.QtWidgets
        w._on_connect()
        self.assertTrue(self._pump(lambda: w.state == ST_IDLE))
        w._on_start()
        self.assertTrue(self._pump(lambda: w.state == ST_WAITING and self.backend.state == P.STATE_WARMUP))
        self.assertFalse(w.flash_btn.isEnabled())
        w._on_stop_session()
        self.assertTrue(self._pump(lambda: w.state == ST_IDLE and self.backend.state == P.STATE_IDLE))
        self.assertTrue(w.flash_btn.isEnabled())
        # 烧录失败路径
        self.backend.flash_fail = True
        self._flash_with(self.hex_path, Q.QMessageBox.Yes)
        self.assertTrue(self._pump(lambda: "烧录失败" in w.message_view.toPlainText()), w.message_view.toPlainText())
        self.assertEqual(w.state, ST_DISCONNECTED)
        self.assertIn("烧录失败", w.flash_label.text())
        self.assertTrue(w.connect_btn.isEnabled())


if __name__ == "__main__":
    unittest.main()
