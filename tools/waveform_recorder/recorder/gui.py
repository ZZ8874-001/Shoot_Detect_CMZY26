"""PySide6 + pyqtgraph 主窗口（计划 §9）。

主线程只处理控件、绘图与状态显示；J-Link/协议在 RecorderService 控制器线程执行，
共享目录 I/O 在存档线程执行。默认界面不提供手动触发、复位、烧录、发射开关或任意地址写入。
"""

from __future__ import annotations

import socket
import time
from pathlib import Path
from typing import Any, Callable

import numpy as np
from PySide6 import QtCore, QtGui, QtWidgets
import pyqtgraph as pg

from . import protocol as P
from .archive import FsOps, Settings, SettingsStore, validate_annotation
from .errors import AnnotationError, LockHeldError, RecorderToolError, StorageError
from .firmware_image import FirmwareImageError, default_firmware_dir, load_firmware_image
from .jlink_backend import SWD_SPEEDS_KHZ, PylinkBackend
from .layout import LayoutError, load_layout
from .paths import ToolPaths
from .session import (
    RecorderService,
    ST_ANNOTATING,
    ST_DISCONNECTED,
    ST_IDLE,
    ST_READING,
    ST_RECOVERABLE_ERROR,
    ST_RELEASING,
    ST_SAVING,
    ST_WAITING,
)
from .version import TOOL_VERSION

STATE_LABELS = {
    ST_DISCONNECTED: "未连接",
    ST_IDLE: "空闲（可开始会话）",
    ST_WAITING: "等待单发/WARMUP",
    ST_READING: "读取并校验中",
    ST_SAVING: "保存到共享目录",
    ST_ANNOTATING: "待人工标注",
    ST_RELEASING: "释放并准备下一发",
    ST_RECOVERABLE_ERROR: "可恢复错误（等待重试）",
}


class EventBridge(QtCore.QObject):
    # object 类型直接传递 Python 载荷（含 numpy 数组/大整数），避免 QVariant 转换截断。
    event = QtCore.Signal(str, object)


class RecorderWindow(QtWidgets.QMainWindow):
    def __init__(
        self,
        tool_root: str | Path,
        *,
        backend_factory: Callable[[Settings], Any] | None = None,
        clock=None,
        ops: FsOps | None = None,
        manifest=None,
        layout_path: str | None = None,
        settings: Settings | None = None,
        settings_store: SettingsStore | None = None,
        poll_interval: float = 0.1,
        service: RecorderService | None = None,
    ):
        super().__init__()
        self.tool_root = Path(tool_root).resolve()
        self.paths = ToolPaths(self.tool_root, socket.gethostname())
        self.ops = ops or FsOps()
        self.settings_store = settings_store or SettingsStore(self.paths, self.ops)
        self.settings = settings or self.settings_store.load()
        self.manifest = manifest
        self.layout_path = layout_path or self.settings.layout_path or ""
        self.layout_error = ""
        self.service: RecorderService | None = service
        self._poll_interval = float(poll_interval)
        self.state = ST_DISCONNECTED
        self.last_status: dict | None = None
        self.trigger_config = P.TriggerConfig.from_dict(
            self.settings.trigger_config or dict(P.DEFAULT_TRIGGER_CONFIG)
        )
        self.current_display: dict | None = None  # {"document":..., "samples":...}
        self.pending_json_path: str | None = None  # 当前标注目标（live pending 或手动载入的归档）
        self.pending_is_live = False
        self.orphan_abort: dict | None = None
        self.session_records: list[dict] = []
        self.recovery_entries: list[dict] = []
        self._futures: list[tuple[Any, Callable | None]] = []
        self._bridge = EventBridge(self)
        self._bridge.event.connect(self._on_event)
        self._busy = False
        self._flashing = False

        self._build_ui()
        self._load_manifest()
        self._apply_settings_to_ui()
        self._ensure_service(backend_factory, clock, poll_interval)
        self._timer = QtCore.QTimer(self)
        self._timer.timeout.connect(self._poll_futures)
        self._timer.start(30)
        self._update_controls()

    # ------------------------------------------------------------------ UI
    def _build_ui(self) -> None:
        self.setWindowTitle(f"单发弹丸波形录制工具 {TOOL_VERSION}")
        central = QtWidgets.QWidget(self)
        self.setCentralWidget(central)
        outer = QtWidgets.QVBoxLayout(central)

        self.info_label = QtWidgets.QLabel("未连接")
        self.info_label.setWordWrap(True)
        outer.addWidget(self.info_label)

        top = QtWidgets.QHBoxLayout()
        outer.addLayout(top, 1)

        left = QtWidgets.QVBoxLayout()

        # 连接设置
        conn_box = QtWidgets.QGroupBox("连接设置（只 attach，不烧录/不复位/不 halt）")
        conn = QtWidgets.QGridLayout(conn_box)
        conn.addWidget(QtWidgets.QLabel("JLink_x64.dll 绝对路径"), 0, 0)
        self.dll_edit = QtWidgets.QLineEdit()
        conn.addWidget(self.dll_edit, 0, 1)
        dll_btn = QtWidgets.QPushButton("浏览…")
        dll_btn.clicked.connect(self._browse_dll)
        conn.addWidget(dll_btn, 0, 2)
        conn.addWidget(QtWidgets.QLabel("探针序列号"), 1, 0)
        self.serial_combo = QtWidgets.QComboBox()
        self.serial_combo.setEditable(True)
        conn.addWidget(self.serial_combo, 1, 1)
        probe_btn = QtWidgets.QPushButton("刷新探针")
        probe_btn.clicked.connect(self._refresh_probes)
        conn.addWidget(probe_btn, 1, 2)
        conn.addWidget(QtWidgets.QLabel("SWD 速率 (kHz)"), 2, 0)
        self.speed_combo = QtWidgets.QComboBox()
        for speed in SWD_SPEEDS_KHZ:
            self.speed_combo.addItem(str(speed), speed)
        conn.addWidget(self.speed_combo, 2, 1)
        conn.addWidget(QtWidgets.QLabel("布局清单 recorder_layout.json"), 3, 0)
        self.layout_edit = QtWidgets.QLineEdit()
        conn.addWidget(self.layout_edit, 3, 1)
        lay_btn = QtWidgets.QPushButton("浏览…")
        lay_btn.clicked.connect(self._browse_layout)
        conn.addWidget(lay_btn, 3, 2)
        conn_btns = QtWidgets.QHBoxLayout()
        self.connect_btn = QtWidgets.QPushButton("连接")
        self.connect_btn.clicked.connect(self._on_connect)
        self.reconnect_btn = QtWidgets.QPushButton("重新连接")
        self.reconnect_btn.clicked.connect(self._on_reconnect)
        self.disconnect_btn = QtWidgets.QPushButton("断开")
        self.disconnect_btn.clicked.connect(self._on_disconnect)
        conn_btns.addWidget(self.connect_btn)
        conn_btns.addWidget(self.reconnect_btn)
        conn_btns.addWidget(self.disconnect_btn)
        conn.addLayout(conn_btns, 4, 0, 1, 3)
        self.identity_label = QtWidgets.QLabel("目标身份：—")
        self.identity_label.setWordWrap(True)
        conn.addWidget(self.identity_label, 5, 0, 1, 3)
        left.addWidget(conn_box)

        # 触发设置
        trig_box = QtWidgets.QGroupBox("触发设置（仅影响下一次 ARM；等待/录制中修改不改变当前发）")
        tg = QtWidgets.QGridLayout(trig_box)
        self.post_spin = QtWidgets.QSpinBox()
        self.post_spin.setRange(5, 60)
        self.dc_spin = QtWidgets.QSpinBox()
        self.dc_spin.setRange(8, 16)
        self.rms_combo = QtWidgets.QComboBox()
        for v in (4, 8, 16):
            self.rms_combo.addItem(str(v), v)
        self.min_rms_spin = QtWidgets.QSpinBox()
        self.min_rms_spin.setRange(1, 2048)
        self.noise_spin = QtWidgets.QDoubleSpinBox()
        self.noise_spin.setDecimals(3)
        self.noise_spin.setRange(1.0, 16.0)
        self.noise_spin.setSingleStep(1.0 / 256.0)
        self.confirm_spin = QtWidgets.QSpinBox()
        self.confirm_spin.setRange(1, 16)
        rows = [
            ("后窗 ms (5..60)", self.post_spin, "DC IIR 移位 (8..16)", self.dc_spin),
            ("RMS 窗口点数 (4/8/16)", self.rms_combo, "最小 RMS 门限 (码 1..2048)", self.min_rms_spin),
            ("噪声倍率 (1.0..16.0, Q8)", self.noise_spin, "连续越限点数 (1..16)", self.confirm_spin),
        ]
        for r, (l1, w1, l2, w2) in enumerate(rows):
            tg.addWidget(QtWidgets.QLabel(l1), r, 0)
            tg.addWidget(w1, r, 1)
            tg.addWidget(QtWidgets.QLabel(l2), r, 2)
            tg.addWidget(w2, r, 3)
        self.trigger_summary = QtWidgets.QLabel("")
        tg.addWidget(self.trigger_summary, 3, 0, 1, 4)
        left.addWidget(trig_box)

        # 会话控制
        sess_box = QtWidgets.QGroupBox("会话控制")
        sb = QtWidgets.QGridLayout(sess_box)
        self.start_btn = QtWidgets.QPushButton("开始会话")
        self.start_btn.clicked.connect(self._on_start)
        self.cancel_btn = QtWidgets.QPushButton("取消等待")
        self.cancel_btn.clicked.connect(self._on_cancel_wait)
        self.stop_btn = QtWidgets.QPushButton("停止会话")
        self.stop_btn.clicked.connect(self._on_stop_session)
        self.abort_btn = QtWidgets.QPushButton("中止当前录制…")
        self.abort_btn.clicked.connect(self._on_abort_current)
        self.confirm_abort_btn = QtWidgets.QPushButton("确认中止并释放")
        self.confirm_abort_btn.clicked.connect(self._on_confirm_abort)
        self.retry_btn = QtWidgets.QPushButton("重试")
        self.retry_btn.clicked.connect(self._on_retry)
        sb.addWidget(self.start_btn, 0, 0)
        sb.addWidget(self.cancel_btn, 0, 1)
        sb.addWidget(self.stop_btn, 0, 2)
        sb.addWidget(self.abort_btn, 0, 3)
        sb.addWidget(self.confirm_abort_btn, 1, 0, 1, 2)
        sb.addWidget(self.retry_btn, 1, 2, 1, 2)
        self.state_label = QtWidgets.QLabel("状态：未连接")
        self.progress = QtWidgets.QProgressBar()
        self.progress.setRange(0, 10000)
        self.progress.setFormat("%v / %m")
        self.qual_label = QtWidgets.QLabel("资格：—")
        self.qual_label.setWordWrap(True)
        sb.addWidget(self.state_label, 2, 0, 1, 4)
        sb.addWidget(self.progress, 3, 0, 1, 4)
        sb.addWidget(self.qual_label, 4, 0, 1, 4)
        left.addWidget(sess_box)

        # 可选固件烧录（显式确认才执行；不影响录制流程默认的只 attach 权限）
        flash_box = QtWidgets.QGroupBox("固件烧录（可选，仅空闲/未连接状态）")
        fl = QtWidgets.QVBoxLayout(flash_box)
        flash_note = QtWidgets.QLabel(
            "合法固件：release/<版本>/Shoot_Detect_CMZY26.hex，或 artifacts/ 下 .bin/.elf"
            "（本工具也接受 .elf，按应用区 PT_LOAD 解析）。显式确认后停止/复位目标并擦写应用区 112 KiB"
            "（0x08000000..0x0801C000），保留设置区（0x0801C000）与校准 A/B 区（0x0801D000..0x08020000）；"
            "烧录后需重新连接，并确认布局清单与新固件配套。")
        flash_note.setWordWrap(True)
        self.flash_btn = QtWidgets.QPushButton("烧录固件…")
        self.flash_btn.clicked.connect(self._on_flash)
        self.flash_label = QtWidgets.QLabel("未烧录")
        self.flash_label.setWordWrap(True)
        fl.addWidget(flash_note)
        fl.addWidget(self.flash_btn)
        fl.addWidget(self.flash_label)
        left.addWidget(flash_box)

        # 状态/错误区
        err_box = QtWidgets.QGroupBox("状态与错误")
        eb = QtWidgets.QVBoxLayout(err_box)
        self.message_view = QtWidgets.QPlainTextEdit()
        self.message_view.setReadOnly(True)
        self.message_view.setMaximumBlockCount(500)
        eb.addWidget(self.message_view)
        left.addWidget(err_box, 1)
        top.addLayout(left, 2)

        right = QtWidgets.QVBoxLayout()

        # 波形显示
        wave_box = QtWidgets.QGroupBox("上一发原始波形（时间顺序，未滤波/未降采样；时间零点为触发样本）")
        wl = QtWidgets.QVBoxLayout(wave_box)
        wave_ctrl = QtWidgets.QHBoxLayout()
        self.y_mode = QtWidgets.QComboBox()
        self.y_mode.addItems(["ADC 原始码", "差分电压 mV"])
        self.y_mode.currentIndexChanged.connect(self._replot)
        self.reset_view_btn = QtWidgets.QPushButton("恢复全窗")
        self.reset_view_btn.clicked.connect(self._reset_plot)
        self.export_csv_btn = QtWidgets.QPushButton("导出 CSV…")
        self.export_csv_btn.clicked.connect(self._on_export_csv)
        self.wave_label = QtWidgets.QLabel("尚无波形")
        wave_ctrl.addWidget(QtWidgets.QLabel("纵轴"))
        wave_ctrl.addWidget(self.y_mode)
        wave_ctrl.addWidget(self.reset_view_btn)
        wave_ctrl.addWidget(self.export_csv_btn)
        wave_ctrl.addWidget(self.wave_label, 1)
        wl.addLayout(wave_ctrl)
        self.plot = pg.PlotWidget()
        self.plot.setLabel("bottom", "触发相对时间 (µs)")
        self.plot.setLabel("left", "ADC 码")
        self.plot.showGrid(x=True, y=True, alpha=0.25)
        self.plot.addLegend()
        self.curve = self.plot.plot([], [], pen=pg.mkPen(color=(0, 160, 255), width=1), name="adc_raw")
        self.trigger_line = pg.InfiniteLine(pos=0, angle=90, pen=pg.mkPen((255, 80, 80), width=1))
        self.plot.addItem(self.trigger_line)
        wl.addWidget(self.plot, 1)
        right.addWidget(wave_box, 3)

        # 标注区
        ann_box = QtWidgets.QGroupBox("人工标注（每发弹速输入框初始为空；保存标注成功后才 RELEASE）")
        al = QtWidgets.QGridLayout(ann_box)
        self.capture_label = QtWidgets.QLabel("当前无待标注录制")
        self.capture_label.setWordWrap(True)
        al.addWidget(self.capture_label, 0, 0, 1, 4)
        al.addWidget(QtWidgets.QLabel("参考弹速 (m/s，有限正数)"), 1, 0)
        self.speed_edit = QtWidgets.QLineEdit()
        self.speed_edit.setPlaceholderText("valid 必填；invalid 可留空")
        al.addWidget(self.speed_edit, 1, 1)
        al.addWidget(QtWidgets.QLabel("备注（误触发/截尾/测速不可信说明）"), 1, 2)
        self.notes_edit = QtWidgets.QLineEdit()
        al.addWidget(self.notes_edit, 1, 3)
        self.valid_continue_btn = QtWidgets.QPushButton("确认有效并继续")
        self.invalid_continue_btn = QtWidgets.QPushButton("确认无效并继续")
        self.valid_end_btn = QtWidgets.QPushButton("确认有效并结束")
        self.invalid_end_btn = QtWidgets.QPushButton("确认无效并结束")
        self.valid_continue_btn.clicked.connect(lambda: self._on_confirm(True, True))
        self.invalid_continue_btn.clicked.connect(lambda: self._on_confirm(False, True))
        self.valid_end_btn.clicked.connect(lambda: self._on_confirm(True, False))
        self.invalid_end_btn.clicked.connect(lambda: self._on_confirm(False, False))
        al.addWidget(self.valid_continue_btn, 2, 0)
        al.addWidget(self.invalid_continue_btn, 2, 1)
        al.addWidget(self.valid_end_btn, 2, 2)
        al.addWidget(self.invalid_end_btn, 2, 3)
        right.addWidget(ann_box)

        # 会话记录 + 恢复扫描
        lists = QtWidgets.QHBoxLayout()
        rec_box = QtWidgets.QGroupBox("会话记录（点击查看；重试/历史不改变录制身份）")
        rl = QtWidgets.QVBoxLayout(rec_box)
        self.records_list = QtWidgets.QListWidget()
        self.records_list.itemDoubleClicked.connect(self._on_record_activated)
        self.records_list.itemClicked.connect(self._on_record_activated)
        rl.addWidget(self.records_list)
        lists.addWidget(rec_box)
        scan_box = QtWidgets.QGroupBox("共享目录恢复扫描（历史待标注/孤立/损坏/临时文件）")
        sl = QtWidgets.QVBoxLayout(scan_box)
        self.scan_list = QtWidgets.QListWidget()
        self.scan_list.itemDoubleClicked.connect(self._on_scan_activated)
        sl.addWidget(self.scan_list)
        scan_btns = QtWidgets.QHBoxLayout()
        scan_refresh = QtWidgets.QPushButton("重新扫描")
        scan_refresh.clicked.connect(lambda: self._submit("scan_now"))
        scan_load = QtWidgets.QPushButton("载入所选记录")
        scan_load.clicked.connect(lambda: self._on_scan_activated(self.scan_list.currentItem()))
        scan_btns.addWidget(scan_refresh)
        scan_btns.addWidget(scan_load)
        sl.addLayout(scan_btns)
        lists.addWidget(scan_box)
        right.addLayout(lists)
        top.addLayout(right, 3)

        status = self.statusBar()
        self.save_path_label = QtWidgets.QLabel("保存根目录：" + str(self.paths.captures_root))
        status.addWidget(self.save_path_label)

    # ------------------------------------------------------------- 初始化
    def _load_manifest(self) -> None:
        if self.manifest is not None:
            return
        configured = (self.settings.layout_path or "").strip()
        try:
            manifest, resolved = load_layout(self.tool_root, configured or None)
            self.manifest = manifest
            self.layout_path = str(resolved)
            self.layout_error = ""
            self._discard_stale_layout_setting(configured, resolved)
        except LayoutError as exc:
            self.layout_error = str(exc)
            self.layout_path = configured

    def _discard_stale_layout_setting(self, configured: str, resolved: Path) -> None:
        """显式配置路径失效而回退到自动发现时，清理旧设置并在界面/日志提示。"""
        if not configured:
            return
        cfg_path = Path(configured)
        if not cfg_path.is_absolute():
            cfg_path = self.tool_root / cfg_path
        try:
            same = cfg_path.resolve() == Path(resolved).resolve()
        except OSError:
            same = False
        if not same:
            self.settings.layout_path = ""
            self.layout_edit.setText("")
            try:
                self.settings_store.save(self.settings)
            except Exception:
                pass
            self._message(f"原布局清单路径已失效（{configured}），已改用自动发现的清单：{resolved}")

    def _apply_settings_to_ui(self) -> None:
        s = self.settings
        if self.manifest is not None and (s.layout_path or "").strip():
            self._discard_stale_layout_setting(s.layout_path.strip(), Path(self.layout_path))
        self.dll_edit.setText(s.dll_path)
        self.serial_combo.setCurrentText(s.probe_serial)
        idx = self.speed_combo.findData(int(s.speed_khz))
        if idx >= 0:
            self.speed_combo.setCurrentIndex(idx)
        self.layout_edit.setText(s.layout_path)
        cfg = self.trigger_config
        self.post_spin.setValue(cfg.post_ms)
        self.dc_spin.setValue(cfg.dc_shift)
        ridx = self.rms_combo.findData(cfg.rms_points)
        if ridx >= 0:
            self.rms_combo.setCurrentIndex(ridx)
        self.min_rms_spin.setValue(cfg.min_rms)
        self.noise_spin.setValue(cfg.noise_mult_q8 / 256.0)
        self.confirm_spin.setValue(cfg.confirm_points)
        self._update_trigger_summary()
        if self.manifest is not None:
            self.info_label.setText(
                f"固件 {self.manifest.firmware_version} ({self.manifest.firmware_build}) · 工具 {TOOL_VERSION} · "
                f"清单 {self.manifest.build_id} · 采样率 {self.manifest.sample_hz} Hz · 前窗 "
                f"{self.manifest.pre_points} 点 · 后窗 {self.manifest.post_ms_min}..{self.manifest.post_ms_max} ms · "
                f"保存根目录 {self.paths.captures_root}"
            )
        else:
            self.info_label.setText(f"布局清单错误：{self.layout_error} · 工具 {TOOL_VERSION}")

    def _ensure_service(self, backend_factory, clock, poll_interval) -> None:
        if self.service is not None:
            return
        if self.manifest is None:
            return
        if backend_factory is None:
            backend_factory = lambda s: PylinkBackend(s.dll_path, s.probe_serial or None, int(s.speed_khz))
        self.service = RecorderService(
            tool_root=self.tool_root, manifest=self.manifest, layout_path=self.layout_path,
            backend_factory=backend_factory, settings=self.settings, clock=clock, ops=self.ops,
            emit=lambda event, payload: self._bridge.event.emit(event, payload),
            poll_interval=poll_interval,
        )
        self.service.start()

    # ---------------------------------------------------------- 线程桥接
    def _submit(self, name: str, *args: Any, on_done: Callable | None = None, **kwargs: Any) -> None:
        if self.service is None:
            self._message("未加载布局清单或服务未初始化")
            return
        try:
            fut = self.service.submit(name, *args, **kwargs)
        except Exception as exc:
            self._message(f"提交命令失败：{exc}")
            return
        self._futures.append((fut, on_done))

    def _poll_futures(self) -> None:
        remaining = []
        for fut, cb in self._futures:
            if fut.done():
                try:
                    result = fut.result()
                    if cb is not None:
                        cb(result)
                except Exception as exc:
                    if self._flashing:
                        self._flashing = False
                        self._update_controls()
                    self._message(f"命令失败：{exc}")
            else:
                remaining.append((fut, cb))
        self._futures = remaining

    def _wait_future(self, timeout: float = 10.0) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            QtWidgets.QApplication.processEvents()
            self._poll_futures()
            if not self._futures:
                return True
            time.sleep(0.005)
        return False

    def _message(self, text: str) -> None:
        self.message_view.appendPlainText(time.strftime("%H:%M:%S ") + text)

    # --------------------------------------------------------- 触发配置
    def _read_trigger_config(self) -> P.TriggerConfig:
        return P.TriggerConfig(
            post_ms=int(self.post_spin.value()),
            dc_shift=int(self.dc_spin.value()),
            rms_points=int(self.rms_combo.currentData()),
            min_rms=int(self.min_rms_spin.value()),
            noise_mult_q8=int(round(self.noise_spin.value() * 256.0)),
            confirm_points=int(self.confirm_spin.value()),
        )

    def _update_trigger_summary(self) -> None:
        cfg = self._read_trigger_config()
        n = cfg.expected_points()
        self.trigger_summary.setText(
            f"本次点数为 {n} 点（前窗 500 + 后窗 {cfg.post_points()}）；触发线固定在保存数组索引 500"
            f"（时间零点为触发样本）"
        )

    # ----------------------------------------------------------- 事件处理
    def _on_event(self, event: str, payload: dict) -> None:
        if event == "state":
            self.state = payload.get("state", self.state)
            self._message(f"状态 → {STATE_LABELS.get(self.state, self.state)}")
        elif event == "status":
            self._handle_status(payload.get("status", {}))
        elif event == "connected":
            ident = payload.get("identity", {})
            sw = payload.get("software", {})
            self.identity_label.setText(
                f"目标：{self.manifest.firmware_version if self.manifest else '?'} · MCU UID {ident.get('mcu_uid', '')} · "
                f"探针 {sw.get('probe_serial', '?')} · DLL {sw.get('dll_version', '?')} · {sw.get('swd_khz', '?')} kHz"
            )
            self._message("已连接并通过身份验证")
            if sw:
                self._update_info_line()
        elif event == "scan":
            self._fill_scan(payload.get("entries", []))
        elif event == "arm_request":
            self._message(f"发送 ARM seq={payload.get('seq')} nonce=0x{payload.get('nonce')}")
        elif event == "waiting":
            self._message(f"已布防：等待单发（{payload.get('state', '')}）尝试 #{payload.get('attempt_no')}")
            self.speed_edit.clear()
            self.notes_edit.clear()
            self.wave_label.setText("等待新一发（上图保留上一发波形，不是当前发）" if self.current_display else "尚无波形")
        elif event == "arm_failed":
            missing = payload.get("missing") or []
            self._message(payload.get("message", "ARM 被拒绝"))
            self.qual_label.setText("缺少资格：" + ("、".join(missing) if missing else "—"))
        elif event == "capture_ready":
            self._on_capture_ready(payload)
        elif event == "saving":
            self._message(f"保存第 {payload.get('capture_no')} 发：{Path(payload.get('json_path', '')).name}")
        elif event == "annotated":
            doc = payload.get("document", {})
            ann = doc.get("annotation", {})
            ident = doc.get("identity", {})
            no = ident.get("capture_no", "?")
            self._message(f"第 {no} 发标注已保存：{ann.get('status')}，弹速 {ann.get('reference_speed_mps')}，"
                          f"revision {ann.get('annotation_revision')}")
            self._update_records_list()
        elif event == "released":
            self._message(f"RELEASE 成功：nonce=0x{payload.get('nonce')} id={payload.get('capture_id')}")
            self._clear_pending()
        elif event == "session_ended":
            self._message("会话结束（未自动重新布防）")
        elif event == "attempt_cancelled":
            self._message(f"已取消等待（{payload.get('description')}，已收 {payload.get('sample_count')} 点）")
            self._clear_pending()
        elif event == "cancel_busy_post":
            self._message(payload.get("message", "当前一发完成后停止"))
            self._message("提示：如需明确丢弃尚未完成的后窗，请用“中止当前录制…”（会确认）")
        elif event == "cancel_too_late":
            self._message(payload.get("message", "窗口已冻结/READY，不能取消"))
        elif event == "cancel_expired":
            self._message(f"取消返回 {payload.get('result_name')}，已重查状态")
        elif event == "cancel_race":
            self._message("取消请求与板端状态竞争，下一次轮询将按实际状态处理（不会丢弃已触发窗口）")
        elif event == "aborted":
            self.orphan_abort = payload
            self._message(f"录制中止：{payload.get('reason_name')}（{payload.get('description')}），"
                          f"已收 {payload.get('sample_count')} 点；请确认后 RELEASE")
            self._clear_pending()
        elif event == "aborted_unknown":
            self.orphan_abort = payload
            self._message(f"发现板上已中止录制：{payload.get('reason_name')}（{payload.get('description')}）；请确认后 RELEASE")
        elif event == "aborted_released":
            self.orphan_abort = None
            self._message("中止录制已 RELEASE")
        elif event == "abort_accepted":
            self._message("中止请求已受理")
        elif event == "abort_too_late":
            self._message(payload.get("message", "窗口已冻结/READY，不能中止"))
        elif event == "abort_expired":
            self._message(f"中止返回 {payload.get('result_name')}，已重查状态")
        elif event == "stop_after_current":
            self._message(payload.get("message", "当前一发完成后结束会话"))
        elif event == "stop_idle":
            self._message(payload.get("message", "当前空闲"))
        elif event == "attempt_lost":
            self._message(payload.get("message", "原任务丢失"))
            self._clear_pending()
        elif event == "possible_reset":
            self._message("检测到 heartbeat 回退：目标可能已复位；旧任务视为丢失，不会拼接到新文件")
        elif event == "ack_timeout":
            self._message(f"命令 seq={payload.get('seq')} Ack 超时，正在重查状态（不盲目重发）")
        elif event == "target_busy_unknown":
            self._message(payload.get("message", "目标上有未知录制"))
        elif event == "reading":
            self._message("发现 READY，开始一致读取（分块≤512半字，校验物理 CRC）")
        elif event == "flash_start":
            self._flashing = True
            self.progress.setRange(0, 100)
            self.progress.setValue(0)
            self.flash_label.setText(f"正在烧录：{payload.get('summary', '')}")
            self._message(f"开始烧录固件：{payload.get('summary', '')}")
        elif event == "flash_progress":
            percent = max(0, min(100, int(payload.get("percent", 0))))
            self.progress.setRange(0, 100)
            self.progress.setValue(percent)
            self.flash_label.setText(f"烧录中：{payload.get('phase', '')} {percent}%")
        elif event == "flash_done":
            self._flashing = False
            self.progress.setRange(0, 100)
            self.progress.setValue(100)
            self.flash_label.setText("烧录完成，等待重新连接")
            self.identity_label.setText("目标身份：—")
            self._message(f"烧录完成：{payload.get('summary', '')}。目标已复位运行新固件；"
                          "请重新连接（点击“连接”）并确认布局清单与新固件配套（不一致会被身份校验拒绝）。")
        elif event == "flash_failed":
            self._flashing = False
            self.flash_label.setText("烧录失败")
            self._message(f"烧录失败：{payload.get('message', '')}")
        elif event == "error":
            self._message(f"错误[{payload.get('phase')}]：{payload.get('message')}")
        elif event == "archived_loaded":
            self._show_document(payload.get("document", {}), payload.get("samples"))
            self.pending_json_path = payload.get("json_path")
            self.pending_is_live = False
            self._update_capture_label(payload.get("document", {}))
            self._message(f"已载入归档记录（仅查看/更新标注）：{payload.get('json_path')}")
        elif event == "archived_annotated":
            doc = payload.get("document", {})
            self._show_document(doc, self.current_display["samples"] if self.current_display else None)
            self._update_records_list()
            self._message(f"归档记录标注已更新：{doc.get('annotation', {}).get('status')} rev "
                          f"{doc.get('annotation', {}).get('annotation_revision')}")
        elif event == "csv_exported":
            self._message(f"CSV 导出：{payload.get('json_path')}")
        elif event == "disconnected":
            self._message("已断开")
            self.identity_label.setText("目标身份：—")
        self._update_controls()

    def _update_info_line(self) -> None:
        if self.manifest is None:
            return
        cfg = self.trigger_config
        self.info_label.setText(
            f"固件 {self.manifest.firmware_version} ({self.manifest.firmware_build}) · 工具 {TOOL_VERSION} · "
            f"清单 {self.manifest.build_id} · 采样率 {self.manifest.sample_hz} Hz · 当前设定第 "
            f"{cfg.expected_points()} 点（后窗 {cfg.post_ms} ms） · 保存根目录 {self.paths.captures_root}"
        )

    def _handle_status(self, st: dict) -> None:
        self.last_status = st
        if self.state == ST_WAITING:
            post_ms = self.trigger_config.post_ms
            post_points = post_ms * 100
            if st.get("state") in (P.STATE_WARMUP, P.STATE_ARMED):
                self.progress.setRange(0, self.manifest.warmup_points if self.manifest else 10000)
                self.progress.setValue(int(st.get("progress_warmup", 0)))
            elif st.get("state") == P.STATE_POST:
                self.progress.setRange(0, post_points)
                self.progress.setValue(int(st.get("progress_post", 0)))
        if "qualification" in st:
            missing = P.qualification_names(P.QUALIFICATION_REQUIRED & ~int(st["qualification"]))
            self.qual_label.setText("当前缺少资格：" + ("、".join(missing) if missing else "无（全部合格）"))
        self._update_controls()

    # ------------------------------------------------------------ 控件状态
    def _update_controls(self) -> None:
        connected = self.state != ST_DISCONNECTED
        has_service = self.service is not None
        busy = self._flashing
        # 清单未加载时也允许点击“连接”：点击会重新尝试加载布局清单并创建服务（不产生任何写入）。
        self.connect_btn.setEnabled(not connected and not busy)
        self.reconnect_btn.setEnabled(has_service and connected and not busy)
        self.disconnect_btn.setEnabled(has_service and connected and not busy)
        waiting = self.state == ST_WAITING
        self.start_btn.setEnabled(connected and self.state == ST_IDLE and self.orphan_abort is None
                                  and self.pending_json_path is None and not self._busy and not busy)
        self.cancel_btn.setEnabled(waiting and not busy)
        self.stop_btn.setEnabled(connected and self.state != ST_IDLE and not busy)
        self.abort_btn.setEnabled(waiting and not busy)
        self.confirm_abort_btn.setEnabled(self.orphan_abort is not None and not busy)
        self.confirm_abort_btn.setVisible(self.orphan_abort is not None)
        self.retry_btn.setEnabled(self.state == ST_RECOVERABLE_ERROR and
                                  (self.service is not None) and not busy)
        self.retry_btn.setVisible(self.state == ST_RECOVERABLE_ERROR)
        can_flash = (has_service and not busy and self.state in (ST_DISCONNECTED, ST_IDLE)
                     and not self.pending_is_live and self.orphan_abort is None)
        self.flash_btn.setEnabled(can_flash)
        self.export_csv_btn.setEnabled(self.current_display is not None and not busy)
        annotatable = self.pending_json_path is not None and not busy
        for btn in (self.valid_continue_btn, self.invalid_continue_btn,
                    self.valid_end_btn, self.invalid_end_btn):
            btn.setEnabled(annotatable)
        live = self.state == ST_ANNOTATING and self.pending_is_live and self.pending_json_path
        self.valid_end_btn.setText("确认有效并结束")
        self.invalid_end_btn.setText("确认无效并结束")
        if live:
            self.valid_end_btn.setText("确认有效并结束")
        st_text = STATE_LABELS.get(self.state, self.state)
        self.state_label.setText(f"状态：{st_text}")

    # --------------------------------------------------------- 控制动作
    def _collect_connection_settings(self) -> Settings:
        s = self.settings
        s.dll_path = self.dll_edit.text().strip()
        s.probe_serial = self.serial_combo.currentText().strip()
        s.speed_khz = int(self.speed_combo.currentData())
        s.layout_path = self.layout_edit.text().strip()
        s.trigger_config = self._read_trigger_config().as_dict()
        self.trigger_config = self._read_trigger_config()
        try:
            if self.service is not None:
                self.service.settings = s
            self.settings_store.save(s)
        except Exception as exc:
            self._message(f"保存设置失败：{exc}")
        return s

    def _on_connect(self) -> None:
        self._collect_connection_settings()
        if self.manifest is None:
            self._load_manifest()
            if self.manifest is None:
                self._message(f"布局清单加载失败：{self.layout_error}；禁止连接写命令")
                return
            self._ensure_service(None, None, self._poll_interval)
            self._apply_settings_to_ui()
        if self.service is None:
            self._message("服务未初始化")
            return
        self._submit("connect")

    def _on_reconnect(self) -> None:
        self._collect_connection_settings()
        self._submit("reconnect")

    def _can_flash(self) -> bool:
        return (self.service is not None and not self._flashing and
                self.state in (ST_DISCONNECTED, ST_IDLE) and not self.pending_is_live and
                self.orphan_abort is None)

    def _on_flash(self) -> None:
        if not self._can_flash():
            self._message("当前状态不允许烧录：仅未连接或空闲且无待标注/中止确认时可烧录固件")
            return
        start_dir = default_firmware_dir(self.tool_root)
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "选择固件镜像 (HEX/BIN/ELF，如 release/<版本>/Shoot_Detect_CMZY26.hex)",
            str(start_dir), "固件镜像 (*.hex *.bin *.elf);;所有文件 (*)")
        if not path:
            return
        try:
            image = load_firmware_image(path)
        except FirmwareImageError as exc:
            self._message(f"固件镜像无效（{Path(path).name}）：{exc}")
            QtWidgets.QMessageBox.warning(self, "固件镜像无效", f"{Path(path).name}：{exc}")
            return
        ans = QtWidgets.QMessageBox.question(
            self, "确认烧录固件",
            "即将烧录固件并复位目标：\n\n" + image.summary + "\n\n"
            "• 仅擦写应用区 112 KiB（0x08000000..0x0801C000）；不写设置区(0x0801C000)与校准A/B区。\n"
            "• 当前目标 RAM 窗口/未保存状态会丢失；烧录后需重新连接并做身份核对。\n"
            "• 请确认烧写镜像与之后使用的布局清单来自同一 ELF 构建。\n\n"
            "确认开始烧录？",
            QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No, QtWidgets.QMessageBox.No)
        if ans != QtWidgets.QMessageBox.Yes:
            return
        self._flashing = True
        self.flash_label.setText("准备烧录…")
        self._update_controls()
        self._submit("flash_firmware", image, on_done=self._on_flash_done)
        self._message(f"已提交烧录：{image.summary}")

    def _on_flash_done(self, _result) -> None:
        self._flashing = False
        self._update_controls()

    def _on_disconnect(self) -> None:
        self._submit("disconnect")

    def _on_start(self) -> None:
        cfg = self._read_trigger_config()
        self.trigger_config = cfg
        self._collect_connection_settings()
        self.speed_edit.clear()
        self.notes_edit.clear()
        self._submit("start_session", cfg)

    def _on_cancel_wait(self) -> None:
        self._submit("cancel_wait")

    def _on_stop_session(self) -> None:
        self._submit("stop_session")

    def _on_abort_current(self) -> None:
        ans = QtWidgets.QMessageBox.question(
            self, "中止当前录制",
            "中止当前录制会丢弃尚未完成/已触发但未冻结的窗口，并记入 attempt 日志（不会删除已 READY 的波形）。\n"
            "确认发送 CANCEL(scope=1) 吗？",
            QtWidgets.QMessageBox.Yes | QtWidgets.QMessageBox.No, QtWidgets.QMessageBox.No)
        if ans == QtWidgets.QMessageBox.Yes:
            self._submit("abort_current")

    def _on_confirm_abort(self) -> None:
        self._submit("confirm_abort_release")

    def _on_retry(self) -> None:
        if self.state == ST_RECOVERABLE_ERROR and self.engine_recoverable_phase() == "connection":
            self._on_reconnect()
        else:
            self._submit("retry")

    def engine_recoverable_phase(self) -> str | None:
        if self.service is None:
            return None
        try:
            rec = self.service.engine.recoverable or {}
            return rec.get("phase")
        except Exception:
            return None

    # ----------------------------------------------------------- 标注动作
    def _on_confirm(self, valid: bool, continue_session: bool) -> None:
        if self.pending_json_path is None:
            self._message("当前没有可标注的录制")
            return
        try:
            status = "valid" if valid else "invalid"
            _, speed, notes = validate_annotation(status, self.speed_edit.text(), self.notes_edit.text())
        except AnnotationError as exc:
            self._message(f"标注输入无效：{exc}")
            QtWidgets.QMessageBox.warning(self, "标注无效", str(exc))
            return
        if self.pending_is_live and self.state == ST_ANNOTATING:
            self._submit("confirm_annotation", status, speed, notes, continue_session)
        else:
            self._submit("annotate_archived", self.pending_json_path, status, speed, notes)
        self.speed_edit.clear()

    # ---------------------------------------------------------- 显示/记录
    def _on_capture_ready(self, payload: dict) -> None:
        doc = payload.get("document", {})
        samples = payload.get("samples")
        self._show_document(doc, samples)
        self.pending_json_path = payload.get("json_path")
        self.pending_is_live = True
        self.speed_edit.clear()
        self.notes_edit.clear()
        ident = doc.get("identity", {})
        rec = "（恢复自 READY 窗口，布防 PC 时间未知）" if payload.get("recovered") else ""
        self._message(f"第 {payload.get('capture_no')} 发已保存待标注（{Path(str(payload.get('json_path'))).name}）{rec}")
        self._update_capture_label(doc)
        self._update_records_list()
        self.records_list.setCurrentRow(self.records_list.count() - 1)

    def _update_capture_label(self, doc: dict) -> None:
        ident = doc.get("identity", {})
        wave = doc.get("waveform", {})
        ann = doc.get("annotation", {})
        integ = doc.get("integrity", {})
        warn = "；".join(integ.get("warnings", [])) if integ.get("warnings") else "无"
        self.capture_label.setText(
            f"发号 #{ident.get('capture_no')} · capture {str(ident.get('capture_uuid', ''))[:8]} · "
            f"nonce 0x{int(str(ident.get('nonce', '0'))):016x} · id {ident.get('capture_id')} · "
            f"点数 {wave.get('n_points')} · 触发索引 {wave.get('trigger_index')} · "
            f"标注 {ann.get('status')} rev{ann.get('annotation_revision')} · 极值 {integ.get('min_code')}/{integ.get('max_code')} · "
            f"警告 {warn}"
            + (" · [恢复]" if ident.get("recovered") else "")
        )

    def _show_document(self, doc: dict, samples) -> None:
        if samples is None:
            return
        arr = np.ascontiguousarray(np.asarray(samples, dtype="<u2"))
        self.current_display = {"document": doc, "samples": arr}
        ident = doc.get("identity", {})
        self.wave_label.setText(
            f"当前显示：第 {ident.get('capture_no')} 发 · {arr.size} 点 · 标注 {doc.get('annotation', {}).get('status')}"
        )
        self._update_capture_label(doc)
        self._replot()
        self._reset_plot()

    def _replot(self) -> None:
        if not self.current_display:
            self.curve.setData([], [])
            return
        doc = self.current_display["document"]
        arr = self.current_display["samples"]
        wave = doc.get("waveform", {})
        adc = doc.get("adc_power", {})
        trigger_index = int(wave.get("trigger_index", 500))
        x = (np.arange(arr.size, dtype=np.float64) - trigger_index) * 10.0
        if self.y_mode.currentIndex() == 0:
            y = arr.astype(np.float64)
            self.plot.setLabel("left", "ADC 码")
        else:
            zero = float(adc.get("zero_code", 2048))
            vdda = float(adc.get("vdda_mv", 0))
            y = (arr.astype(np.float64) - zero) * vdda / zero
            self.plot.setLabel("left", "差分电压 (mV)")
        self.curve.setData(x, y)

    def _reset_plot(self) -> None:
        self.plot.enableAutoRange()
        self.plot.autoRange()

    def _update_records_list(self) -> None:
        self.records_list.clear()
        texts = []
        for rec in self.session_records:
            texts.append(rec["text"])
        if self.pending_json_path and self.pending_is_live and self.current_display:
            ident = self.current_display["document"].get("identity", {})
            ann = self.current_display["document"].get("annotation", {})
            text = (f"#{ident.get('capture_no')} {ann.get('status')} "
                    f"speed={ann.get('reference_speed_mps')} rev{ann.get('annotation_revision')} "
                    f"{Path(self.pending_json_path).name}")
            # 更新或追加当前发记录
            replaced = False
            for i, rec in enumerate(self.session_records):
                if rec.get("json_path") == self.pending_json_path:
                    self.session_records[i]["text"] = text
                    texts[i] = text
                    replaced = True
                    break
            if not replaced:
                self.session_records.append({"text": text, "json_path": self.pending_json_path})
                texts.append(text)
        for text in texts:
            self.records_list.addItem(text)

    def _fill_scan(self, entries: list[dict]) -> None:
        self.recovery_entries = entries
        self.scan_list.clear()
        for entry in entries:
            kind = entry.get("kind")
            path = entry.get("json_path") or entry.get("npz_path") or entry.get("path") or ""
            extra = ""
            if kind in ("pending_annotation", "annotated"):
                ident = entry.get("document", {}).get("identity", {}) if entry.get("document") else {}
                ann = entry.get("document", {}).get("annotation", {}) if entry.get("document") else {}
                extra = f"#{ident.get('capture_no')} {ann.get('status')} speed={ann.get('reference_speed_mps')}"
            elif entry.get("problems"):
                extra = "；".join(entry["problems"])
            self.scan_list.addItem(f"[{kind}] {extra} {Path(str(path)).name}")

    def _on_record_activated(self, item) -> None:
        if item is None or self.pending_is_live and self.state == ST_ANNOTATING:
            return
        row = self.records_list.row(item)
        if 0 <= row < len(self.session_records):
            self._submit("load_archived_for_annotation", self.session_records[row]["json_path"])

    def _on_scan_activated(self, item) -> None:
        if item is None:
            return
        row = self.scan_list.row(item)
        if not (0 <= row < len(self.recovery_entries)):
            return
        entry = self.recovery_entries[row]
        if entry.get("kind") in ("pending_annotation", "annotated") and entry.get("json_path"):
            self._submit("load_archived_for_annotation", entry["json_path"])
        else:
            self._message(f"该记录为 {entry.get('kind')}，不能直接标注：{entry.get('problems') or entry.get('path') or ''}")

    def _on_export_csv(self) -> None:
        if not self.current_display:
            self._message("当前没有可导出的波形")
            return
        json_path = self.pending_json_path
        if not json_path and self.service is not None:
            # 当前显示来自会话记录时使用其 json 路径
            for rec in self.session_records:
                if rec.get("json_path"):
                    json_path = rec["json_path"]
                    break
        if not json_path:
            self._message("当前波形尚未提交 JSON，无法导出 CSV")
            return
        self._submit("export_csv", json_path)

    def _clear_pending(self) -> None:
        self.pending_json_path = None
        self.pending_is_live = False
        self._update_controls()

    # ------------------------------------------------------------- 浏览
    def _browse_dll(self) -> None:
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "选择 64 位 SEGGER JLink_x64.dll", self.dll_edit.text() or "", "DLL (*.dll);;所有文件 (*)")
        if path:
            self.dll_edit.setText(path)

    def _browse_layout(self) -> None:
        path, _ = QtWidgets.QFileDialog.getOpenFileName(
            self, "选择 recorder_layout.json", self.layout_edit.text() or str(self.paths.firmware_dir),
            "布局清单 (*.json);;所有文件 (*)")
        if path:
            self.layout_edit.setText(path)

    def _refresh_probes(self) -> None:
        dll = self.dll_edit.text().strip()
        try:
            probes = PylinkBackend.list_probes(dll)
        except Exception as exc:
            self._message(f"枚举探针失败：{exc}")
            return
        current = self.serial_combo.currentText()
        self.serial_combo.clear()
        self.serial_combo.addItems(probes)
        if current:
            self.serial_combo.setCurrentText(current)

    # ------------------------------------------------------------- 关闭
    def closeEvent(self, event: QtGui.QCloseEvent) -> None:
        if self.service is not None:
            try:
                self.service.shutdown(timeout=6.0)
            except Exception:
                pass
        super().closeEvent(event)


def run_gui(tool_root: Path, *, lock=None, backend_factory=None, clock=None,
            manifest=None, layout_path=None, settings=None, ops=None) -> int:
    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])
    pg.setConfigOptions(antialias=False)
    window = RecorderWindow(tool_root, backend_factory=backend_factory, clock=clock,
                            ops=ops, manifest=manifest, layout_path=layout_path, settings=settings)
    window.show()
    try:
        return int(app.exec())
    finally:
        if lock is not None:
            lock.release()
