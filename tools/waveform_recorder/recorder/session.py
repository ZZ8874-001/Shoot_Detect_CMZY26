"""会话引擎与线程化服务（计划 §7-§9）。

RecorderEngine 为纯同步状态机（便于离屏测试确定性驱动）；RecorderService 把引擎放到
单一控制器线程（同时是 J-Link 工作线程），并把全部共享目录 I/O 通过存档线程执行器串行化。
GUI 主线程只提交命令、接收事件，不直接调用 J-Link 或写文件。
"""

from __future__ import annotations

import concurrent.futures
import json
import queue
import secrets
import threading
import uuid
from dataclasses import dataclass, field
from typing import Any, Callable

import numpy as np

from . import protocol as P
from . import ram as R
from .archive import ArchiveStore, FsOps, SessionLock, SessionLog, Settings, SettingsStore, validate_annotation
from .clock import Clock, SystemClock
from .errors import (
    AckTimeoutError,
    AnnotationError,
    BackendError,
    IdentityMismatchError,
    ReadyReadError,
    RecorderToolError,
    RevisionConflictError,
    SessionExhaustedError,
    StorageError,
    StorageUnavailableError,
    TargetDisconnectedError,
)
from .layout import LayoutManifest
from .paths import ToolPaths, make_capture_stem
from .version import TOOL_VERSION

# GUI/会话状态（计划 §9）
ST_DISCONNECTED = "DISCONNECTED"
ST_IDLE = "IDLE"
ST_WAITING = "WAITING"
ST_READING = "READING"
ST_SAVING = "SAVING"
ST_ANNOTATING = "ANNOTATING"
ST_RELEASING = "RELEASING"
ST_RECOVERABLE_ERROR = "RECOVERABLE_ERROR"


class RecorderEngine:
    def __init__(
        self,
        *,
        tool_root: str | Any,
        manifest: LayoutManifest,
        layout_path: str,
        backend: Any,
        clock: Clock,
        archive: ArchiveStore,
        log: SessionLog,
        log_paths: ToolPaths | None = None,
        settings: Settings | None = None,
        emit: Callable[[str, dict], None] | None = None,
    ):
        self.tool_root = tool_root
        self.manifest = manifest
        self.layout_path = layout_path
        self.backend = backend
        self.clock = clock
        self.archive = archive
        self.log = log
        self.paths: ToolPaths = log_paths or archive.paths
        self.settings = settings or Settings()
        self._emit_cb = emit
        self.identity: P.Identity | None = None
        self.software = {
            "firmware_version": manifest.firmware_version,
            "firmware_build": manifest.firmware_build,
            "tool_version": TOOL_VERSION,
            "layout_sha256": manifest.sha256,
            "probe_serial": self.settings.probe_serial,
            "dll_version": getattr(backend, "dll_version", ""),
            "swd_khz": int(self.settings.speed_khz),
        }
        self.state = ST_DISCONNECTED
        self.last_status: P.Status | None = None
        self.prev_heartbeat: int | None = None
        self.session_uuid: str = ""
        self.session_date: str = ""
        self.session_dir: Any = None
        self.session_active = False
        self.session_stop_requested = False
        self.stop_after_shot = False
        self.seq = 0
        self.attempt_no = 0
        self.capture_no = 0
        self.active_nonce = 0
        self.active_capture_id = 0
        self.active_trigger_config: P.TriggerConfig | None = None
        self.armed_pc_utc: str | None = None
        self.pending_capture: dict | None = None
        self.pending_in_memory: dict | None = None
        self.last_capture_display: dict | None = None
        self.orphan_abort: dict | None = None
        self.recoverable: dict | None = None
        self.recovery_scan: list[dict] = []
        self.session_doc: dict | None = None
        self._last_poll_emit: tuple | None = None

    # -- 基础 -----------------------------------------------------------------
    def emit(self, event: str, **payload: Any) -> None:
        if self._emit_cb is not None:
            try:
                self._emit_cb(event, payload)
            except Exception:
                pass

    def _set_state(self, state: str) -> None:
        if self.state != state:
            self.state = state
            self.emit("state", state=state)
            if self.session_uuid:
                try:
                    self.log.write(self.session_uuid, "state", state=state)
                except Exception:
                    pass

    def ram(self) -> R.RamClient:
        return R.RamClient(self.backend, self.manifest)

    def _next_seq(self) -> int:
        if self.seq >= 0xFFFFFFFF:
            raise SessionExhaustedError("请求序号耗尽（不环绕复用），请结束会话并重新连接协商")
        self.seq += 1
        return self.seq

    def _send(self, req: P.Request) -> P.Status:
        """提交请求并等待 ack；超时先重查状态推断是否已执行，不盲目重发。"""
        try:
            return R.send_request(self.backend, self.manifest, req, self.clock)
        except AckTimeoutError:
            self.emit("ack_timeout", seq=req.seq, opcode=req.opcode)
            st = self.ram().read_status()
            if st.ack_seq == req.seq:
                return st
            if req.opcode == P.OP_ARM and st.state in (P.STATE_WARMUP, P.STATE_ARMED, P.STATE_POST,
                                                       P.STATE_FINALIZING, P.STATE_READY) and \
                    st.current_nonce == req.nonce:
                return st  # 命令实际已被处理
            if req.opcode == P.OP_RELEASE and st.current_capture_id == 0:
                st = P.Status(**{**st.__dict__, "result": P.RESULT_OK, "ack_seq": req.seq})
                return st
            if req.opcode == P.OP_CANCEL and st.current_nonce == req.nonce:
                if st.state == P.STATE_ABORTED:
                    return P.Status(**{**st.__dict__, "result": P.RESULT_OK, "ack_seq": req.seq})
            raise BackendError(
                f"命令 seq={req.seq} 在 2 s 内未确认，且重查状态无法确定是否已执行；已停止推进，请重新连接核对"
            )

    def _log(self, event: str, **fields: Any) -> None:
        if not self.session_uuid:
            return
        try:
            safe = {}
            for key, value in fields.items():
                if isinstance(value, (int, float, str, bool)) or value is None:
                    safe[key] = value
                else:
                    safe[key] = str(value)
            self.log.write(self.session_uuid, event, **safe)
        except Exception:
            pass

    # -- 会话文档 --------------------------------------------------------------
    def _ensure_session(self) -> None:
        if self.session_uuid and self.session_dir is not None:
            return
        now = self.clock.utc_now()
        self.session_uuid = str(uuid.uuid4())
        self.session_date = now.strftime("%Y%m%d")
        self.session_dir = self.paths.capture_session_dir(self.session_date, self.session_uuid)
        self.session_active = True
        self.session_doc = {
            "schema": 1,
            "session_uuid": self.session_uuid,
            "started_utc": self.clock.utc_now_str(),
            "computer": self.paths.computer,
            "operator": self.settings.operator,
            "tool_version": TOOL_VERSION,
            "firmware_version": self.manifest.firmware_version,
            "firmware_build": self.manifest.firmware_build,
            "layout_sha256": self.manifest.sha256,
            "mcu_uid": self.identity.mcu_uid if self.identity else "",
            "recovered": self.identity is None,
            "captures": [],
        }
        try:
            self.archive.write_session_doc(self.session_dir, self.session_doc)
        except StorageError:
            pass
        self._log("session_start", operator=self.settings.operator,
                  firmware_version=self.manifest.firmware_version)

    def _update_session_doc(self, capture_info: dict) -> None:
        if self.session_doc is None or self.session_dir is None:
            return
        self.session_doc.setdefault("captures", []).append(capture_info)
        try:
            self.archive.write_session_doc(self.session_dir, self.session_doc)
        except StorageError as exc:
            self.emit("error", phase="storage", message=f"更新 session.json 失败：{exc}", retryable=True)

    # -- 连接与恢复 -----------------------------------------------------------
    def update_backend(self, backend: Any) -> None:
        self.backend = backend
        for key in ("probe_serial", "dll_version"):
            value = getattr(backend, key, "")
            if value:
                self.software[key] = value

    def connect(self) -> dict:
        if self.backend is None:
            raise RecorderToolError("尚未创建 J-Link 后端；请检查 DLL 路径设置")
        self.emit("connecting")
        ram = self.ram()
        identity = R.read_identity(ram)
        self.identity = identity
        self.update_backend(self.backend)
        status = ram.read_status()
        self.last_status = status
        self.prev_heartbeat = status.heartbeat
        self.emit("connected", identity=identity.__dict__, status=status.__dict__,
                  software=dict(self.software))
        self._set_state(ST_IDLE)
        try:
            self.recovery_scan = self.archive.scan()
            self.emit("scan", entries=self._summarize_scan(self.recovery_scan))
        except StorageError as exc:
            self.emit("error", phase="storage", message=f"启动恢复扫描失败：{exc}", retryable=True)
        self._adopt_firmware_state(status)
        return status.__dict__

    @staticmethod
    def _summarize_scan(entries: list[dict]) -> list[dict]:
        out = []
        for entry in entries:
            doc = entry.get("document") or {}
            ident = doc.get("identity", {}) if isinstance(doc, dict) else {}
            ann = doc.get("annotation", {}) if isinstance(doc, dict) else {}
            out.append({
                "kind": entry.get("kind"),
                "json_path": entry.get("json_path"),
                "npz_path": entry.get("npz_path"),
                "path": entry.get("path"),
                "problems": entry.get("problems", []),
                "capture_no": ident.get("capture_no"),
                "nonce": ident.get("nonce"),
                "capture_id": ident.get("capture_id"),
                "annotation_status": ann.get("status"),
                "reference_speed_mps": ann.get("reference_speed_mps"),
            })
        return out

    def _adopt_firmware_state(self, status: P.Status) -> None:
        if status.state == P.STATE_READY:
            self._recover_ready(status)
        elif status.state == P.STATE_ABORTED:
            self._set_orphan_abort(status, need_confirm=True, event="aborted_unknown")
        elif status.state == P.STATE_IDLE:
            self._set_state(ST_IDLE)

    def resync(self) -> None:
        """重连/USB错误后：重读身份与状态再恢复，不盲目重发旧命令。"""
        ram = self.ram()
        identity = R.read_identity(ram)
        self.identity = identity
        status = ram.read_status()
        if self.prev_heartbeat is not None and status.heartbeat < self.prev_heartbeat:
            self.emit("possible_reset", heartbeat=status.heartbeat, previous=self.prev_heartbeat)
            self._log("possible_reset", heartbeat=status.heartbeat, previous=self.prev_heartbeat)
        self.prev_heartbeat = status.heartbeat
        self.last_status = status
        self.recoverable = None
        self.emit("connected", identity=identity.__dict__, status=status.__dict__,
                  software=dict(self.software))

        has_pending = self.pending_capture is not None
        if status.state == P.STATE_READY:
            if self.pending_capture is not None and self._matches_pending(status):
                self._set_state(ST_ANNOTATING)
            elif self.active_nonce and status.current_nonce == self.active_nonce and \
                    status.current_capture_id == self.active_capture_id and not has_pending:
                self._set_state(ST_READING)
                self._read_ready_flow(status.current_nonce, status.current_capture_id,
                                      armed_utc=self.armed_pc_utc, continue_active=True)
            else:
                if self.active_nonce and not self._matches_active(status):
                    self._log_attempt_lost(status, "resync_ready_replaced")
                if has_pending:
                    self.emit("error", phase="release",
                              message="板上 READY 窗口已变为另一发录制；上一发待标注已保存但未能 RELEASE",
                              retryable=False)
                self._recover_ready(status)
        elif status.state == P.STATE_ABORTED:
            if self.orphan_abort is None:
                self._set_orphan_abort(status, need_confirm=True, event="aborted_unknown")
            else:
                self._set_state(ST_IDLE)
        elif status.state in (P.STATE_WARMUP, P.STATE_ARMED, P.STATE_POST, P.STATE_FINALIZING):
            if self.active_nonce and status.current_nonce == self.active_nonce and \
                    status.current_capture_id == self.active_capture_id and self.pending_capture is None:
                self._set_state(ST_WAITING)
                self.emit("waiting", progress_warmup=status.progress_warmup,
                          progress_post=status.progress_post, state=status.state_name)
            else:
                self.emit("target_busy_unknown", status=status.__dict__,
                          message="目标上有未知录制正在进行；保持等待，不发送任何写命令")
                self._set_state(ST_IDLE)
        else:  # IDLE
            if has_pending:
                self._set_state(ST_ANNOTATING)
            else:
                if self.active_nonce:
                    self._log_attempt_lost(status, "resync_idle")
                    self.emit("attempt_lost", message="目标已回到 IDLE，原任务丢失（可能已复位或被外部停止）")
                self.active_nonce = 0
                self.active_capture_id = 0
                self._set_state(ST_IDLE)

    def _matches_pending(self, status: P.Status) -> bool:
        doc = self.pending_capture["document"]
        ident = doc.get("identity", {})
        try:
            return int(str(ident.get("nonce", "0"))) == status.current_nonce and \
                int(ident.get("capture_id", -1)) == status.current_capture_id
        except (ValueError, TypeError):
            return False

    def _matches_active(self, status: P.Status) -> bool:
        return (bool(self.active_nonce) and status.current_nonce == self.active_nonce and
                status.current_capture_id == self.active_capture_id)

    def _log_attempt_lost(self, st: Any, reason: str) -> None:
        """记录原任务丢失（目标复位/外部停止/被其它窗口替换），清除旧任务期望。"""
        self._log("attempt_lost", reason=reason,
                  nonce=f"{self.active_nonce:016x}", capture_id=self.active_capture_id,
                  status=getattr(st, "__dict__", str(st)))
        self.active_nonce = 0
        self.active_capture_id = 0
        self.armed_pc_utc = None
        self.session_active = False

    # -- 布防 -----------------------------------------------------------------
    def start_session(self, config: P.TriggerConfig | dict | None = None) -> bool:
        if self.state == ST_DISCONNECTED:
            raise RecorderToolError("尚未连接 J-Link")
        if self.orphan_abort is not None:
            raise RecorderToolError("板上仍有已中止录制待人工确认释放；请先确认并释放")
        if self.state == ST_ANNOTATING or self.pending_capture is not None:
            raise RecorderToolError("上一发尚未完成人工标注与释放，不能开始下一发")
        if self.state != ST_IDLE:
            raise RecorderToolError(f"当前状态 {self.state} 不可开始会话")
        if config is None:
            cfg = self.manifest.trigger_config_from_defaults()
        elif isinstance(config, P.TriggerConfig):
            cfg = config
        else:
            cfg = P.TriggerConfig.from_dict(dict(config))
        try:
            P.validate_trigger_config_against_limits(cfg, dict(self.manifest.limits))
        except ValueError as exc:
            raise AnnotationError(f"触发参数无效：{exc}") from exc
        self._ensure_session()
        self.session_active = True
        self.session_stop_requested = False
        self.stop_after_shot = False
        self.active_trigger_config = cfg
        return self._arm(cfg)

    def _arm(self, cfg: P.TriggerConfig) -> bool:
        self.attempt_no += 1
        nonce = secrets.randbits(64) or 1
        req = P.make_arm_request(self._next_seq(), nonce, cfg)
        self._log("arm_request", seq=req.seq, nonce=f"{nonce:016x}", attempt_no=self.attempt_no,
                  config=cfg.as_dict())
        self.emit("arm_request", seq=req.seq, nonce=f"{nonce:016x}", attempt_no=self.attempt_no)
        st = self._send(req)
        self.last_status = st
        if st.result == P.RESULT_OK:
            self.active_nonce = nonce
            self.active_capture_id = st.current_capture_id
            self.armed_pc_utc = self.clock.utc_now_str()
            self._log("arm_ok", seq=req.seq, capture_id=st.current_capture_id, nonce=f"{nonce:016x}")
            self._set_state(ST_WAITING)
            self.emit("waiting", progress_warmup=st.progress_warmup,
                      progress_post=st.progress_post, state=st.state_name,
                      nonce=f"{nonce:016x}", capture_id=st.current_capture_id,
                      attempt_no=self.attempt_no)
            return True
        missing = P.qualification_names(st.missing_qualification)
        self._log("arm_rejected", seq=req.seq, result=st.result_name,
                  missing=",".join(missing))
        self.emit("arm_failed", result=st.result, result_name=st.result_name,
                  missing=missing, message=self._arm_reject_message(st, missing),
                  status=st.__dict__)
        if not self.active_nonce and self.state == ST_IDLE:
            self.session_active = False
        return False

    @staticmethod
    def _arm_reject_message(st: P.Status, missing: list[str]) -> str:
        if st.result == P.RESULT_NOT_READY:
            detail = "、".join(missing) if missing else "未知资格位"
            return f"ARM 被拒绝：硬件未就绪（缺少资格：{detail}）"
        if st.result == P.RESULT_BUSY:
            return "ARM 被拒绝：录制槽忙（板上仍有未释放的窗口）"
        if st.result == P.RESULT_INVALID:
            return "ARM 被拒绝：参数无效或 nonce 被固件判为无效"
        return f"ARM 被拒绝：{st.result_name}"

    # -- 轮询 -----------------------------------------------------------------
    def poll(self) -> P.Status:
        ram = self.ram()
        st = ram.read_status()
        if self.prev_heartbeat is not None and st.heartbeat < self.prev_heartbeat:
            self.emit("possible_reset", heartbeat=st.heartbeat, previous=self.prev_heartbeat)
            self._log("possible_reset", heartbeat=st.heartbeat, previous=self.prev_heartbeat)
        self.prev_heartbeat = st.heartbeat
        self.last_status = st
        key = (st.state, st.reason, st.progress_warmup, st.progress_post, st.sample_count,
               st.current_nonce, st.current_capture_id, st.qualification, st.ack_seq, st.result)
        if key != self._last_poll_emit:
            self._last_poll_emit = key
            self.emit("status", status=st.__dict__)
        if self.state == ST_WAITING:
            if st.state == P.STATE_READY:
                if self._matches_active(st):
                    self._set_state(ST_READING)
                    self._read_ready_flow(st.current_nonce, st.current_capture_id,
                                          armed_utc=self.armed_pc_utc, continue_active=True)
                else:
                    if self.active_nonce:
                        self._log_attempt_lost(st, "ready_key_mismatch")
                    self._recover_ready(st)
            elif st.state == P.STATE_ABORTED:
                if self._matches_active(st):
                    self._handle_aborted(st, user_cancel=False)
                else:
                    self._set_orphan_abort(st, need_confirm=True, event="aborted_unknown")
            elif st.state == P.STATE_IDLE:
                self._log_attempt_lost(st, "target_idle")
                self.active_nonce = 0
                self.active_capture_id = 0
                self.emit("attempt_lost", message="目标已回到 IDLE，原任务丢失")
                self._set_state(ST_IDLE)
        return st

    # -- READY读取与保存 ------------------------------------------------------
    def _recover_ready(self, st: P.Status) -> None:
        """新连接/重连发现 READY 且有未归档窗口：优先读取恢复，不先清缓冲。"""
        self._log("recover_ready_detected", nonce=f"{st.current_nonce:016x}",
                  capture_id=st.current_capture_id)
        existing = None
        try:
            existing = self.archive.find_by_key(self.identity.mcu_uid if self.identity else "",
                                                st.current_nonce, st.current_capture_id)
        except StorageError as exc:
            self.emit("error", phase="storage", message=f"查找已归档记录失败：{exc}", retryable=True)
        if existing is not None and existing.get("json_path"):
            try:
                doc = self.archive.load_document(existing["json_path"])
                samples = self.archive.load_capture_samples(existing["json_path"])
            except StorageError as exc:
                self.emit("error", phase="storage", message=f"载入已归档记录失败：{exc}", retryable=True)
                return
            self.capture_no += 1
            doc_session = str(doc.get("identity", {}).get("session_uuid", ""))
            if doc_session:
                self.session_uuid = doc_session
            pending = {
                "json_path": existing["json_path"],
                "npz_path": existing.get("npz_path"),
                "document": doc,
                "samples": samples,
                "revision": int(doc.get("annotation", {}).get("annotation_revision", 0)),
                "recovered": True,
                "existing": True,
                "key": {"mcu_uid": self.identity.mcu_uid if self.identity else "",
                        "nonce": st.current_nonce, "capture_id": st.current_capture_id,
                        "capture_uuid": doc.get("identity", {}).get("capture_uuid", "")},
            }
            self.pending_capture = pending
            self.last_capture_display = {"document": doc, "samples": samples}
            self.active_nonce = st.current_nonce
            self.active_capture_id = st.current_capture_id
            self.armed_pc_utc = None
            self._log("recover_existing_pending", json_path=existing["json_path"],
                      nonce=f"{st.current_nonce:016x}", capture_id=st.current_capture_id)
            self._set_state(ST_ANNOTATING)
            self.emit("capture_ready", document=doc, samples=samples,
                      json_path=existing["json_path"], npz_path=existing.get("npz_path"),
                      recovered=True, existing=True,
                      capture_no=doc.get("identity", {}).get("capture_no"),
                      session_uuid=doc.get("identity", {}).get("session_uuid", self.session_uuid))
            return
        self._ensure_session()
        self._set_state(ST_READING)
        self._read_ready_flow(st.current_nonce, st.current_capture_id, armed_utc=None,
                              continue_active=False, recovered=True)

    def _read_ready_flow(self, nonce: int, capture_id: int, *, armed_utc: str | None,
                         continue_active: bool, recovered: bool = False,
                         capture_no: int | None = None) -> None:
        self.emit("reading", nonce=f"{nonce:016x}", capture_id=capture_id)
        try:
            result = R.read_ready(self.backend, self.manifest, nonce, capture_id, self.clock,
                                  max_attempts=R.FULL_READ_ATTEMPTS)
        except ReadyReadError as exc:
            self.recoverable = {"phase": "read", "message": str(exc),
                                "nonce": nonce, "capture_id": capture_id, "armed_utc": armed_utc,
                                "continue_active": continue_active, "recovered": recovered,
                                "capture_no": capture_no}
            self._log("read_failed", reason=exc.reason, attempts=exc.attempts)
            self.emit("error", phase="read", message=str(exc), retryable=True)
            self._set_state(ST_RECOVERABLE_ERROR)
            return
        if capture_no is None:
            self.capture_no += 1
            capture_no = self.capture_no
        if not self.session_uuid or self.session_dir is None:
            self._ensure_session()
        desc = result.descriptor
        samples = np.ascontiguousarray(result.samples, dtype="<u2")
        now = self.clock.utc_now()
        stem = make_capture_stem(now, self.session_uuid, capture_no, nonce)
        capture_uuid = str(uuid.uuid4())
        doc = self._build_document(
            capture_uuid=capture_uuid, session_uuid=self.session_uuid, capture_no=capture_no,
            attempt_no=self.attempt_no if armed_utc is not None else 0,
            nonce=nonce, capture_id=capture_id, desc=desc, samples=samples,
            armed_pc_utc=armed_utc, ready_utc=self.clock.utc_now_str(),
            read_attempts=result.attempts, recovered=recovered)
        mem = {"document": doc, "samples": samples, "session_dir": self.session_dir, "stem": stem,
               "capture_uuid": capture_uuid, "capture_no": capture_no, "nonce": nonce,
               "capture_id": capture_id, "recovered": recovered, "continue_active": continue_active,
               "armed_pc_utc": armed_utc}
        self.pending_in_memory = mem
        self.recoverable = None
        self._set_state(ST_SAVING)
        self.emit("saving", capture_no=capture_no, json_path=str(self.session_dir / f"{stem}.json"))
        self._commit_pending()

    def _build_document(self, *, capture_uuid: str, session_uuid: str, capture_no: int,
                        attempt_no: int, nonce: int, capture_id: int, desc: P.FreezeDescriptor,
                        samples: np.ndarray, armed_pc_utc: str | None, ready_utc: str,
                        read_attempts: int, recovered: bool) -> dict:
        logical_crc = P.logical_waveform_crc(samples)
        min_code, max_code = int(desc.min_code), int(desc.max_code)
        warnings: list[str] = []
        if min_code <= 0 or max_code >= 4095:
            warnings.append("clipping: ADC 原始码触及满量程")
        if min_code <= 8 or max_code >= 4087:
            warnings.append("near_rail: 原始码接近护栏")
        qual = self.last_status.qualification if self.last_status else P.QUALIFICATION_REQUIRED
        missing = P.qualification_names(P.QUALIFICATION_REQUIRED & ~qual)
        time_group = {
            "armed_pc_utc": armed_pc_utc,
            "ready_found_pc_utc": ready_utc,
            "read_completed_pc_utc": self.clock.utc_now_str(),
            "saved_pc_utc": None,
            "annotated_pc_utc": None,
            "note": "PC 时间为上位机记录，不是硬件发射时间",
        }
        if armed_pc_utc is None:
            time_group["arm_time_note"] = "recovered: 原布防 PC 时间未知"
        return {
            "schema": 1,
            "identity": {
                "capture_uuid": capture_uuid,
                "session_uuid": session_uuid,
                "capture_no": capture_no,
                "attempt_no": attempt_no,
                "mcu_uid": self.identity.mcu_uid if self.identity else "",
                "nonce": str(nonce),
                "capture_id": capture_id,
                "recovered": recovered,
            },
            "time": time_group,
            "waveform": {
                "npz_relative_path": "",
                "sha256": "",
                "crc32": logical_crc,
                "n_points": int(samples.size),
                "dtype": "<u2",
                "trigger_index": desc.trigger_index,
                "pre_points": self.manifest.pre_points,
                "post_points": desc.post_points,
                "pre_ms": 5,
                "post_ms": desc.post_ms,
                "original_oldest_offset": desc.oldest_offset,
            },
            "source": {
                "segment": desc.segment,
                "window_first": str(desc.window_first),
                "trigger_abs": str(desc.trigger_abs),
                "first_tick": str(desc.first_tick),
            },
            "adc_power": {
                "channel": desc.channel,
                "differential": desc.differential,
                "zero_code": desc.zero_code,
                "sample_hz": desc.sample_hz,
                "resolution_bits": desc.resolution_bits,
                "oversampling_ratio": desc.oversampling_ratio,
                "oversampling_shift": desc.oversampling_shift,
                "sample_cycles_x10": desc.sample_cycles_x10,
                "vdda_mv": desc.vdda_mv,
                "reference_mv": desc.reference_mv,
                "config_generation": desc.config_generation,
                "power_generation": desc.power_generation,
                "adc_generation": desc.adc_generation,
            },
            "trigger": {
                "algorithm_version": P.TRIGGER_ALGORITHM_VERSION,
                "config": desc.config_dict(),
                "dc_q16": desc.dc_q16,
                "noise_rms_q8": desc.noise_rms_q8,
                "threshold_q8": desc.threshold_q8,
                "trigger_index": desc.trigger_index,
                "confirm_points": desc.confirm_points,
            },
            "integrity": {
                "mcu_crc32": desc.crc32,
                "host_read_verified": True,
                "host_read_attempts": read_attempts,
                "freeze_error_counts": {
                    "overruns": desc.overruns,
                    "dma_errors": desc.dma_errors,
                    "clock_errors": desc.clock_errors,
                    "read_dropped": desc.read_dropped,
                    "read_overwritten": desc.read_overwritten,
                },
                "min_code": min_code,
                "max_code": max_code,
                "warnings": warnings,
                "qualification_at_ready": qual,
                "missing_qualification_at_ready": missing,
            },
            "annotation": {
                "status": "pending",
                "reference_speed_mps": None,
                "notes": "",
                "annotation_revision": 0,
                "updated_at": None,
            },
            "software": dict(self.software),
            "storage": {
                "storage_state": "saving",
                "waveform_committed": False,
                "annotation_committed": False,
            },
        }

    def _commit_pending(self) -> None:
        mem = self.pending_in_memory
        if mem is None:
            raise RecorderToolError("没有待保存的录制数据")
        doc = mem["document"]
        doc["time"]["saved_pc_utc"] = self.clock.utc_now_str()
        try:
            result = self.archive.commit_capture(mem["session_dir"], mem["stem"], doc, mem["samples"])
        except StorageError as exc:
            self.recoverable = {"phase": "save", "message": str(exc)}
            self._log("save_failed", message=str(exc), stem=mem["stem"])
            self.emit("error", phase="save", message=f"保存到共享目录失败：{exc}", retryable=True)
            self._set_state(ST_RECOVERABLE_ERROR)
            return
        final_doc = result["document"]
        pending = {
            "json_path": result["json_path"],
            "npz_path": result["npz_path"],
            "document": final_doc,
            "samples": mem["samples"],
            "revision": int(final_doc.get("annotation", {}).get("annotation_revision", 0)),
            "recovered": mem["recovered"],
            "existing": False,
            "key": {"mcu_uid": self.identity.mcu_uid if self.identity else "",
                    "nonce": mem["nonce"], "capture_id": mem["capture_id"],
                    "capture_uuid": mem["capture_uuid"]},
        }
        self.pending_capture = pending
        self.pending_in_memory = None
        self.recoverable = None
        self.last_capture_display = {"document": final_doc, "samples": mem["samples"]}
        self._update_session_doc({
            "capture_uuid": mem["capture_uuid"],
            "capture_no": mem["capture_no"],
            "nonce": str(mem["nonce"]),
            "capture_id": mem["capture_id"],
            "json_relative_path": self.paths.relative_to_root(result["json_path"])
            if hasattr(self.paths, "relative_to_root") and self.session_dir else str(result["json_path"]),
            "npz_relative_path": str(result["npz_path"]),
            "sha256": result["sha256"],
            "recovered": mem["recovered"],
        })
        self._log("saved", json_path=result["json_path"], sha256=result["sha256"],
                  capture_no=mem["capture_no"])
        self._set_state(ST_ANNOTATING)
        self.emit("capture_ready", document=final_doc, samples=mem["samples"],
                  json_path=result["json_path"], npz_path=result["npz_path"],
                  recovered=mem["recovered"], existing=False,
                  capture_no=mem["capture_no"], session_uuid=self.session_uuid)

    def retry(self) -> None:
        if self.state != ST_RECOVERABLE_ERROR or not self.recoverable:
            raise RecorderToolError("当前没有可重试的错误")
        phase = self.recoverable.get("phase")
        if phase == "read":
            info = self.recoverable
            self._set_state(ST_READING)
            self._read_ready_flow(info["nonce"], info["capture_id"], armed_utc=info["armed_utc"],
                                  continue_active=info["continue_active"],
                                  recovered=info.get("recovered", False),
                                  capture_no=info.get("capture_no"))
        elif phase == "save":
            self._set_state(ST_SAVING)
            self._commit_pending()
        elif phase == "release":
            info = self.recoverable
            self._set_state(ST_RELEASING)
            self._release_and_finish(bool(info.get("continue", False)))
        else:
            raise RecorderToolError("连接错误请使用“重新连接”命令恢复")

    # -- 标注与释放 -----------------------------------------------------------
    def confirm_annotation(self, status: str, reference_speed_mps: Any, notes: Any,
                           continue_session: bool) -> dict:
        if self.state != ST_ANNOTATING or self.pending_capture is None:
            raise RecorderToolError("当前没有待标注的录制")
        pending = self.pending_capture
        status_n, speed, notes_text = validate_annotation(status, reference_speed_mps, notes)
        updated_at = self.clock.utc_now_str()
        doc = self.archive.annotate(
            pending["json_path"], status=status_n, reference_speed_mps=None if status_n == "pending" else speed,
            notes=notes_text, expected_revision=pending["revision"], updated_at=updated_at)
        # 保存成功：更新本地引用
        pending["document"] = doc
        pending["revision"] = int(doc["annotation"]["annotation_revision"])
        self.last_capture_display = {"document": doc, "samples": pending["samples"]}
        self._log("annotated", status=status_n, reference_speed_mps=speed,
                  annotation_revision=pending["revision"], json_path=pending["json_path"])
        self.emit("annotated", document=doc)
        self._set_state(ST_RELEASING)
        continue_next = bool(continue_session) and not self.stop_after_shot and not self.session_stop_requested
        self._release_and_finish(continue_next)
        return doc

    def _release_and_finish(self, continue_next: bool) -> None:
        pending = self.pending_capture
        if pending is None:
            raise RecorderToolError("没有待释放的录制")
        key = pending["key"]
        nonce, capture_id = int(key["nonce"]), int(key["capture_id"])
        req = P.make_release_request(self._next_seq(), nonce, capture_id)
        self._log("release_request", seq=req.seq, nonce=f"{nonce:016x}", capture_id=capture_id)
        try:
            st = self._send(req)
        except BackendError as exc:
            self.recoverable = {"phase": "release", "message": str(exc), "continue": continue_next}
            self.emit("error", phase="release", message=f"RELEASE 未确认：{exc}", retryable=True)
            self._set_state(ST_RECOVERABLE_ERROR)
            raise
        if st.result == P.RESULT_OK:
            self._log("released", nonce=f"{nonce:016x}", capture_id=capture_id)
            self.pending_capture = None
            self.active_nonce = 0
            self.active_capture_id = 0
            self.armed_pc_utc = None
            self.recoverable = None
            self.emit("released", nonce=f"{nonce:016x}", capture_id=capture_id)
            if continue_next and self.active_trigger_config is not None and \
                    not self.orphan_abort:
                self._arm(self.active_trigger_config)
                return
            self.session_active = False
            self.session_stop_requested = False
            self.stop_after_shot = False
            self._set_state(ST_IDLE)
            self.emit("session_ended")
            return
        message = f"RELEASE 失败：{st.result_name}（nonce=0x{nonce:016x} id={capture_id}）"
        self._log("release_failed", result=st.result_name, status=st.__dict__)
        self.recoverable = {"phase": "release", "message": message, "continue": continue_next}
        self.emit("error", phase="release", message=message, retryable=True)
        self._set_state(ST_RECOVERABLE_ERROR)

    # -- 取消/中止/停止 -------------------------------------------------------
    def cancel_wait(self) -> bool:
        if self.state != ST_WAITING:
            raise RecorderToolError("当前状态不可取消等待")
        if not self.active_nonce:
            self._set_state(ST_IDLE)
            return True
        req = P.make_cancel_request(self._next_seq(), self.active_nonce, self.active_capture_id,
                                    P.CANCEL_WAITING)
        self._log("cancel_wait_request", seq=req.seq, nonce=f"{self.active_nonce:016x}",
                  capture_id=self.active_capture_id)
        st = self._send(req)
        self.last_status = st
        if st.result == P.RESULT_OK:
            st2 = self.ram().read_status()
            self.last_status = st2
            if st2.state == P.STATE_ABORTED:
                rel = P.make_release_request(self._next_seq(), st2.current_nonce, st2.current_capture_id)
                rst = self._send(rel)
                if rst.result == P.RESULT_OK:
                    self._log("attempt_cancelled", nonce=f"{st2.current_nonce:016x}",
                              capture_id=st2.current_capture_id, reason=st2.reason,
                              sample_count=st2.sample_count)
                    self.emit("attempt_cancelled", reason=st2.reason,
                              reason_name=st2.reason_name,
                              description=P.REASON_DESCRIPTIONS.get(st2.reason, ""),
                              sample_count=st2.sample_count)
                    self.active_nonce = 0
                    self.active_capture_id = 0
                    self.armed_pc_utc = None
                    self.session_active = False
                    self._set_state(ST_IDLE)
                    self.emit("session_ended")
                    return True
                self.recoverable = {"phase": "release", "message": f"取消后 RELEASE 失败：{rst.result_name}",
                                    "continue": False}
                self.emit("error", phase="release", message=self.recoverable["message"], retryable=True)
                self._set_state(ST_RECOVERABLE_ERROR)
                return False
            # 状态竞争（例如已 READY/POST）：交给下一次轮询处理，不丢已触发窗口
            self.emit("cancel_race", status=st2.__dict__)
            return False
        if st.result == P.RESULT_BUSY:
            self.stop_after_shot = True
            self.session_stop_requested = True
            self._log("cancel_busy_post", nonce=f"{self.active_nonce:016x}")
            self.emit("cancel_busy_post",
                      message="板端已触发并进入后窗采集：当前一发完成后停止，不再布防")
            return False
        if st.result == P.RESULT_CONFLICT:
            self.stop_after_shot = True
            self._log("cancel_conflict")
            self.emit("cancel_too_late", message="窗口已冻结/READY，不能取消；本发将完成保存")
            return False
        # EXPIRED 等：重查状态
        st2 = self.ram().read_status()
        self.last_status = st2
        self._log("cancel_expired", result=st.result_name, status=st2.__dict__)
        self.emit("cancel_expired", result_name=st.result_name, status=st2.__dict__)
        if st2.state == P.STATE_IDLE:
            self.active_nonce = 0
            self.active_capture_id = 0
            self.session_active = False
            self._set_state(ST_IDLE)
        return False

    def abort_current(self) -> bool:
        """用户明确确认的“中止当前录制”：使用 cancel_scope=1。"""
        if self.state != ST_WAITING or not self.active_nonce:
            raise RecorderToolError("当前没有可中止的等待/后窗录制")
        req = P.make_cancel_request(self._next_seq(), self.active_nonce, self.active_capture_id,
                                    P.CANCEL_POST)
        self._log("abort_request", seq=req.seq, nonce=f"{self.active_nonce:016x}",
                  capture_id=self.active_capture_id)
        st = self._send(req)
        self.last_status = st
        if st.result == P.RESULT_OK:
            st2 = self.ram().read_status()
            self.last_status = st2
            self._log("abort_accepted", status=st2.__dict__)
            self.emit("abort_accepted", status=st2.__dict__)
            if st2.state == P.STATE_ABORTED:
                self._set_orphan_abort(st2, need_confirm=True, event="aborted",
                                       extra={"user_abort": True})
                self.active_nonce = 0
                self.active_capture_id = 0
                self.armed_pc_utc = None
                self.session_active = False
                self._set_state(ST_IDLE)
            return True
        if st.result == P.RESULT_CONFLICT:
            self.emit("abort_too_late", message="窗口已冻结/READY，不能中止；可用“停止会话”让本发完成后结束")
            return False
        if st.result == P.RESULT_BUSY:
            self.emit("cancel_busy_post", message="固件忙：当前一发完成后停止")
            self.stop_after_shot = True
            return False
        self.emit("abort_expired", result_name=st.result_name)
        return False

    def stop_session(self) -> dict:
        """停止会话：按当前阶段分别取消等待 / 收完本发 / 保持待标注；不隐式停 ADC 或关光。"""
        if self.state == ST_IDLE:
            self.session_stop_requested = False
            self.emit("stop_idle", message="会话处于空闲状态")
            return {"action": "idle"}
        if self.state == ST_WAITING:
            st = self.last_status or self.ram().read_status()
            if st.state in (P.STATE_WARMUP, P.STATE_ARMED):
                self.session_stop_requested = True
                self.cancel_wait()
                return {"action": "cancel_wait"}
            self.stop_after_shot = True
            self.session_stop_requested = True
            self.emit("stop_after_current", message="当前一发收完并保存，不再布防")
            return {"action": "finish_current"}
        self.stop_after_shot = True
        self.session_stop_requested = True
        self.emit("stop_after_current", message="当前一发完成后结束会话，不再布防")
        return {"action": "finish_current"}

    # -- 中止确认 -------------------------------------------------------------
    def _set_orphan_abort(self, st: P.Status, *, need_confirm: bool, event: str,
                          extra: dict | None = None) -> None:
        info = {
            "nonce": st.current_nonce,
            "capture_id": st.current_capture_id,
            "reason": st.reason,
            "reason_name": st.reason_name,
            "description": P.REASON_DESCRIPTIONS.get(st.reason, ""),
            "sample_count": st.sample_count,
            "need_confirm": need_confirm,
        }
        if extra:
            info.update(extra)
        self.orphan_abort = info
        self._log("attempt_aborted", nonce=f"{st.current_nonce:016x}",
                  capture_id=st.current_capture_id, reason=st.reason, reason_name=st.reason_name,
                  sample_count=st.sample_count, need_confirm=need_confirm)
        self.emit(event, **info)

    def _handle_aborted(self, st: P.Status, *, user_cancel: bool) -> None:
        self.active_nonce = 0
        self.active_capture_id = 0
        self.armed_pc_utc = None
        self.session_active = False
        self._set_orphan_abort(st, need_confirm=True, event="aborted")
        self._set_state(ST_IDLE)

    def confirm_abort_release(self) -> bool:
        if self.orphan_abort is None:
            raise RecorderToolError("当前没有待确认的中止录制")
        info = self.orphan_abort
        req = P.make_release_request(self._next_seq(), int(info["nonce"]), int(info["capture_id"]))
        self._log("abort_release_request", seq=req.seq, nonce=f"{info['nonce']:016x}",
                  capture_id=info["capture_id"])
        st = self._send(req)
        self.last_status = st
        if st.result == P.RESULT_OK:
            self._log("abort_released", capture_id=info["capture_id"])
            self.orphan_abort = None
            self.emit("aborted_released", capture_id=info["capture_id"])
            self._set_state(ST_IDLE)
            return True
        if st.result == P.RESULT_EXPIRED:
            st2 = self.ram().read_status()
            self.last_status = st2
            if st2.current_capture_id == 0 or st2.state == P.STATE_IDLE:
                self.orphan_abort = None
                self.emit("aborted_released", capture_id=info["capture_id"],
                          note="固件已无该编号（可能已复位/释放）")
                self._set_state(ST_IDLE)
                return True
        message = f"中止录制 RELEASE 失败：{st.result_name}"
        self.emit("error", phase="release", message=message, retryable=True)
        raise RecorderToolError(message)

    # -- 历史待标注记录：载入/标注/导出 --------------------------------------
    def load_archived_for_annotation(self, json_path: str) -> dict:
        doc = self.archive.load_document(json_path)
        samples = self.archive.load_capture_samples(json_path)
        self.last_capture_display = {"document": doc, "samples": samples}
        self.emit("archived_loaded", document=doc, samples=samples, json_path=json_path)
        return doc

    def annotate_archived(self, json_path: str, status: str, speed: Any, notes: Any) -> dict:
        doc = self.archive.load_document(json_path)
        rev = int(doc.get("annotation", {}).get("annotation_revision", 0))
        updated = self.archive.annotate(json_path, status=status, reference_speed_mps=None if status == "pending" else speed,
                                        notes=notes, expected_revision=rev,
                                        updated_at=self.clock.utc_now_str())
        self.emit("archived_annotated", document=updated, json_path=json_path)
        return updated

    def export_csv(self, json_path: str) -> str:
        path = self.archive.export_csv(json_path)
        self.emit("csv_exported", json_path=str(path))
        return str(path)

    def scan_now(self) -> list[dict]:
        self.recovery_scan = self.archive.scan()
        summary = self._summarize_scan(self.recovery_scan)
        self.emit("scan", entries=summary)
        return summary

    # -- 后端错误 -------------------------------------------------------------
    def on_backend_error(self, exc: Exception) -> None:
        self._log("backend_error", message=str(exc), state_before=self.state)
        if self.state == ST_DISCONNECTED or self.state == ST_RECOVERABLE_ERROR:
            if self.recoverable and self.recoverable.get("phase") == "connection":
                self.emit("error", phase="connection", message=str(exc), retryable=True)
                return
        self.recoverable = {"phase": "connection", "message": str(exc)}
        self.emit("error", phase="connection",
                  message=f"J-Link 通信错误：{exc}；请重新连接（不会盲目重发命令）", retryable=True)
        self._set_state(ST_RECOVERABLE_ERROR)


# ---------------------------------------------------------------------------
# 线程化服务：控制器线程=J-Link工作线程；存档线程执行器=共享目录I/O
# ---------------------------------------------------------------------------
class _StorageOffloader:
    """把全部存档调用投递到单独存档线程并等待结果（控制器线程不直接做文件 I/O）。"""

    def __init__(self, archive: ArchiveStore, executor: concurrent.futures.Executor):
        self._archive = archive
        self._executor = executor

    def __getattr__(self, name: str):
        attr = getattr(self._archive, name)
        if not callable(attr):
            return attr

        def call(*args: Any, **kwargs: Any):
            future = self._executor.submit(attr, *args, **kwargs)
            return future.result()

        return call


@dataclass
class _Command:
    name: str
    args: tuple
    kwargs: dict
    future: concurrent.futures.Future


class RecorderService:
    """GUI 使用的线程化外壳：命令队列 + 轮询 + 事件回调（在控制器线程触发）。"""

    def __init__(
        self,
        *,
        tool_root: str | Any,
        manifest: LayoutManifest,
        layout_path: str,
        backend_factory: Callable[[Settings], Any],
        settings: Settings,
        clock: Clock | None = None,
        ops: FsOps | None = None,
        archive: ArchiveStore | None = None,
        emit: Callable[[str, dict], None] | None = None,
        poll_interval: float = 0.1,
    ):
        from pathlib import Path
        import socket

        self.root = Path(tool_root).resolve()
        self.clock = clock or SystemClock()
        self.settings = settings
        self.emit_callback = emit
        self.poll_interval = float(poll_interval)
        self.paths = ToolPaths(self.root, settings_probe_computer(self.root))
        self.ops = ops or FsOps()
        self.archive_raw = archive or ArchiveStore(self.paths, self.ops)
        self.jlink_executor = concurrent.futures.ThreadPoolExecutor(1, thread_name_prefix="jlink")
        self.storage_executor = concurrent.futures.ThreadPoolExecutor(1, thread_name_prefix="storage")
        self._storage = _StorageOffloader(self.archive_raw, self.storage_executor)
        self.log_store = SessionLog(self.paths, self.clock, self.ops)
        # 不在构造时创建 J-Link 后端：默认 DLL 路径为空或探针未插入时窗口仍应正常打开并显示错误。
        self.engine = RecorderEngine(
            tool_root=self.root, manifest=manifest, layout_path=layout_path, backend=None,
            clock=self.clock, archive=self._storage, log=self.log_store, log_paths=self.paths,
            settings=settings, emit=self._emit_from_engine)
        self._backend_factory = backend_factory
        self._queue: "queue.Queue[_Command | None]" = queue.Queue()
        self._thread: threading.Thread | None = None
        self._stop = False
        self._closing = False
        self._events: list[tuple[str, dict]] = []
        self._events_lock = threading.Lock()
        self._lock = threading.Lock()

    # 事件：既回调也在内部缓冲（测试/ GUI 可用 wait_event 读取）
    def _emit_from_engine(self, event: str, payload: dict) -> None:
        with self._events_lock:
            self._events.append((event, dict(payload)))
        if self.emit_callback is not None:
            try:
                self.emit_callback(event, payload)
            except Exception:
                pass

    def pop_events(self) -> list[tuple[str, dict]]:
        with self._events_lock:
            events, self._events = self._events, []
        return events

    def start(self) -> None:
        if self._thread is None:
            self._thread = threading.Thread(target=self._run, name="recorder-controller", daemon=True)
            self._thread.start()

    def submit(self, name: str, *args: Any, **kwargs: Any) -> concurrent.futures.Future:
        fut: concurrent.futures.Future = concurrent.futures.Future()
        self._queue.put(_Command(name, args, kwargs, fut))
        return fut

    def call(self, name: str, *args: Any, timeout: float = 30.0, **kwargs: Any):
        fut = self.submit(name, *args, **kwargs)
        return fut.result(timeout=timeout)

    def connect(self, timeout: float = 30.0):
        return self.call("connect", timeout=timeout)

    def _run(self) -> None:
        while not self._stop:
            handled = False
            try:
                cmd = self._queue.get(timeout=self.poll_interval)
                handled = True
            except queue.Empty:
                cmd = None
            if cmd is not None:
                if cmd.name == "_shutdown":
                    try:
                        self._drain_for_shutdown()
                        cmd.future.set_result(None)
                    except Exception as exc:  # pragma: no cover
                        cmd.future.set_exception(exc)
                    self._stop = True
                    continue
                try:
                    result = self._dispatch(cmd.name, *cmd.args, **cmd.kwargs)
                    cmd.future.set_result(result)
                except BaseException as exc:  # noqa: BLE001 - 返回给调用线程
                    cmd.future.set_exception(exc)
                continue
            if handled:
                continue
            # 空闲：轮询状态（只读紧凑状态）
            if self.engine.state in (ST_WAITING, ST_IDLE, ST_ANNOTATING, ST_RECOVERABLE_ERROR):
                if self.engine.state == ST_RECOVERABLE_ERROR and \
                        (self.engine.recoverable or {}).get("phase") == "connection":
                    continue
                if self.engine.state == ST_DISCONNECTED or self.engine.backend is None:
                    continue
                try:
                    self._in_jlink_thread(self.engine.poll)
                except BackendError as exc:
                    self.engine.on_backend_error(exc)
                except Exception as exc:  # noqa: BLE001
                    self.engine.on_backend_error(BackendError(str(exc)))

    def _in_jlink_thread(self, fn, *args, **kwargs):
        """在控制器线程执行（本身就是 J-Link 工作线程）；保留接口便于测试替换。"""
        return fn(*args, **kwargs)

    def _dispatch(self, name: str, *args: Any, **kwargs: Any):
        if name == "connect":
            return self._connect()
        if name == "reconnect":
            return self._reconnect()
        if name == "flash_firmware":
            return self._flash_firmware(*args, **kwargs)
        if name == "disconnect":
            backend, self.engine.backend = self.engine.backend, None
            if backend is not None:
                try:
                    backend.close()
                except Exception:
                    pass
            self.engine.state = ST_DISCONNECTED
            self.engine.emit("state", state=ST_DISCONNECTED)
            self.engine.emit("disconnected")
            return True
        if self.engine.backend is None:
            message = "尚未连接探针，请先点击“连接”"
            self.engine.emit("error", phase=name, message=message, retryable=False)
            raise RecorderToolError(message)
        handler = getattr(self.engine, name, None)
        if handler is None or not callable(handler):
            raise RecorderToolError(f"未知命令：{name}")
        try:
            return self._in_jlink_thread(handler, *args, **kwargs)
        except BackendError as exc:
            self.engine.on_backend_error(exc)
            raise
        except RecorderToolError as exc:
            self.engine.emit("error", phase=name, message=str(exc), retryable=False)
            raise

    def _connect(self):
        """创建/打开后端并校验身份；失败时保持未连接状态并把错误送入 GUI 日志。"""
        eng = self.engine
        old, eng.backend = eng.backend, None
        if old is not None:
            try:
                old.close()
            except Exception:
                pass
        backend = None
        try:
            backend = self._backend_factory(self.settings)
            if backend is None:
                raise RecorderToolError("后端工厂返回空对象")
            backend.open()
            eng.update_backend(backend)
            eng.backend = backend
            return self._in_jlink_thread(eng.connect)
        except Exception as exc:
            if backend is not None:
                try:
                    backend.close()
                except Exception:
                    pass
            eng.backend = None
            eng.recoverable = None
            eng.state = ST_DISCONNECTED
            eng.emit("state", state=ST_DISCONNECTED)
            eng.emit("error", phase="connect", message=f"连接失败：{exc}", retryable=False)
            raise

    def _reconnect(self):
        eng = self.engine
        old, eng.backend = eng.backend, None
        if old is not None:
            try:
                old.close()
            except Exception:
                pass
        backend = None
        try:
            backend = self._backend_factory(self.settings)
            if backend is None:
                raise RecorderToolError("后端工厂返回空对象")
            backend.open()
            eng.update_backend(backend)
            eng.backend = backend
            # 身份校验在 resync 内完成；失败禁止写入
            self._in_jlink_thread(eng.resync)
            return True
        except Exception as exc:
            if backend is not None:
                try:
                    backend.close()
                except Exception:
                    pass
            eng.backend = None
            eng.emit("error", phase="connection", message=f"重新连接失败：{exc}", retryable=True)
            raise

    def _flash_firmware(self, image):
        """显式可选固件烧录：仅空闲/未连接且无挂起窗口时；成功后回到未连接等待身份重验。"""
        eng = self.engine
        if (eng.state not in (ST_DISCONNECTED, ST_IDLE) or eng.session_active or
                eng.pending_capture is not None or eng.pending_in_memory is not None or
                eng.orphan_abort is not None or eng.stop_after_shot):
            message = "仅未连接或空闲且无待标注/中止确认时允许烧录固件；请先结束会话并处理挂起窗口"
            eng.emit("error", phase="flash", message=message, retryable=False)
            raise RecorderToolError(message)
        app_image = getattr(image, "app_image", None)
        if not isinstance(app_image, (bytes, bytearray)):
            raise RecorderToolError("固件镜像对象无效")
        if len(app_image) != 114688:
            raise RecorderToolError("固件镜像长度必须为应用区 112 KiB")
        backend = eng.backend
        try:
            if backend is None:
                backend = self._backend_factory(self.settings)
                if backend is None:
                    raise RecorderToolError("后端工厂返回空对象")
                backend.open()
                eng.update_backend(backend)
            eng.emit("flash_start", path=getattr(image, "path", ""),
                      sha256=getattr(image, "sha256", ""), summary=getattr(image, "summary", ""))

            def progress(phase, percent):
                eng.emit("flash_progress", phase=str(phase), percent=int(percent))

            backend.flash_app(bytes(app_image), progress=progress)
        except Exception as exc:
            # 烧录失败后目标可能被 halt 或半写：关闭链路并回到未连接，GUI 可显式重试或重新连接。
            if backend is not None:
                try:
                    backend.close()
                except Exception:
                    pass
            eng.backend = None
            eng.state = ST_DISCONNECTED
            eng.recoverable = None
            eng.prev_heartbeat = None
            eng.last_status = None
            eng.emit("state", state=ST_DISCONNECTED)
            eng.emit("flash_failed", message=str(exc), sha256=getattr(image, "sha256", ""))
            eng.emit("error", phase="flash", message=f"烧录失败：{exc}", retryable=True)
            if isinstance(exc, BackendError):
                raise
            raise RecorderToolError(f"烧录失败：{exc}") from exc
        # 烧录成功：PylinkBackend.flash_app 已复位并运行新固件；关闭旧链路，等待重新连接与身份核对。
        try:
            backend.close()
        except Exception:
            pass
        eng.backend = None
        eng.last_status = None
        eng.prev_heartbeat = None
        eng.recoverable = None
        eng.session_stop_requested = False
        eng.stop_after_shot = False
        eng.state = ST_DISCONNECTED
        eng.emit("state", state=ST_DISCONNECTED)
        eng.emit("flash_done", path=getattr(image, "path", ""), sha256=getattr(image, "sha256", ""),
                 summary=getattr(image, "summary", ""), file_bytes=getattr(image, "file_bytes", 0),
                 data_bytes=getattr(image, "data_bytes", 0))
        return {"sha256": getattr(image, "sha256", ""), "state": ST_DISCONNECTED}

    def _drain_for_shutdown(self) -> None:
        """关闭请求：停止会话推进；有已触发任务时收完并存档后再退出。"""
        self._closing = True
        eng = self.engine
        if eng.state == ST_DISCONNECTED:
            return
        if eng.state == ST_WAITING:
            try:
                self._in_jlink_thread(eng.stop_session)
            except Exception:
                pass
        # 若当前一发已触发/正在读取/保存，继续轮询直到落入 ANNOTATING/IDLE 或会话结束
        deadline = self.clock.monotonic() + 8.0
        while eng.state in (ST_WAITING, ST_READING, ST_SAVING) and self.clock.monotonic() < deadline:
            try:
                self._in_jlink_thread(eng.poll)
            except Exception:
                break
            if eng.state == ST_WAITING and eng.stop_after_shot:
                # POST/FINALIZING 进行中：继续等 READY
                pass
            self.clock.sleep(min(self.poll_interval, 0.05))
            if eng.state == ST_WAITING and not eng.stop_after_shot:
                # cancel_wait 已生效后可能处于 IDLE
                break
        if eng.state in (ST_WAITING, ST_READING, ST_SAVING, ST_RELEASING):
            # 关闭时若仍有未完成流程，保留状态但不阻塞退出；已触发但未 READY 的场景在台架验证
            pass

    def shutdown(self, timeout: float = 12.0) -> None:
        if self._thread is None:
            self._close_executors()
            return
        fut: concurrent.futures.Future = concurrent.futures.Future()
        self._queue.put(_Command("_shutdown", (), {}, fut))
        try:
            fut.result(timeout=timeout)
        except Exception:
            pass
        self._stop = True
        self._thread.join(timeout=timeout)
        self._close_executors()

    def _close_executors(self) -> None:
        for ex in (self.jlink_executor, self.storage_executor):
            try:
                ex.shutdown(wait=False)
            except Exception:
                pass


def settings_probe_computer(root) -> str:
    import socket

    return socket.gethostname()
