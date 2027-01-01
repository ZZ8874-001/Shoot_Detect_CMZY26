"""共享目录存档层（计划 §10）：NPZ/JSON/CSV 提交、标注更新、恢复扫描与 I/O 故障注入点。

所有文件操作均位于工具根目录派生路径；NPZ 与 JSON 采用 UUID 临时文件 → flush/fsync →
重读校验 → 同目录不覆盖重命名（NPZ）或核对 revision 后替换（JSON 标注）的提交流程。
不宣称跨两个文件的原子事务；最终 JSON 是成对文件的完整提交标记。
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import uuid
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Iterable

from . import protocol as P
from .clock import Clock, format_utc_iso
from .errors import (
    AnnotationError,
    RevisionConflictError,
    StorageConflictError,
    StorageError,
    StorageUnavailableError,
)
from .paths import ToolPaths

SCHEMA_CAPTURE = 1
SCHEMA_NPZ = 1
ALLOWED_STATUS = ("pending", "valid", "invalid")


# ---------------------------------------------------------------------------
# 可注入文件操作（测试用子类注入只读/写满/重命名成功但响应丢失等故障）
# ---------------------------------------------------------------------------
class FsOps:
    def exists(self, path: Path) -> bool:
        try:
            return Path(path).exists()
        except OSError as exc:
            raise StorageUnavailableError(f"无法访问 {path}: {exc}") from exc

    def is_dir(self, path: Path) -> bool:
        try:
            return Path(path).is_dir()
        except OSError as exc:
            raise StorageUnavailableError(f"无法访问目录 {path}: {exc}") from exc

    def mkdirs(self, path: Path) -> None:
        try:
            Path(path).mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            raise StorageUnavailableError(f"无法创建目录 {path}: {exc}") from exc

    def listdir(self, path: Path) -> list[Path]:
        try:
            return sorted(Path(path).iterdir())
        except OSError as exc:
            raise StorageUnavailableError(f"无法列出目录 {path}: {exc}") from exc

    def read_bytes(self, path: Path) -> bytes:
        try:
            return Path(path).read_bytes()
        except OSError as exc:
            raise StorageUnavailableError(f"无法读取 {path}: {exc}") from exc

    def write_new_sync(self, path: Path, data: bytes) -> None:
        """写新文件（独占创建），flush + fsync 后关闭。"""
        try:
            with open(path, "xb") as handle:
                handle.write(data)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            raise StorageUnavailableError(f"无法写入 {path}: {exc}") from exc

    def write_text_sync(self, path: Path, text: str) -> None:
        self.write_new_sync(path, text.encode("utf-8"))

    def rename_noclobber(self, src: Path, dst: Path) -> None:
        """同目录不覆盖提交：目标存在时抛 FileExistsError（绝不覆盖不同内容）。"""
        try:
            if os.name == "nt":
                os.rename(src, dst)  # Windows: 目标存在时抛出 FileExistsError
            else:
                os.link(src, dst)    # POSIX: 原子且不覆盖
                os.unlink(src)
        except FileExistsError:
            raise
        except OSError as exc:
            raise StorageUnavailableError(f"无法提交 {src} → {dst}: {exc}") from exc

    def replace(self, src: Path, dst: Path) -> None:
        try:
            os.replace(src, dst)
        except OSError as exc:
            raise StorageUnavailableError(f"无法替换 {src} → {dst}: {exc}") from exc

    def unlink(self, path: Path) -> None:
        try:
            os.unlink(path)
        except FileNotFoundError:
            pass
        except OSError as exc:
            raise StorageUnavailableError(f"无法删除 {path}: {exc}") from exc

    def temp_path(self, directory: Path, suffix: str) -> Path:
        return Path(directory) / f".tmp-{uuid.uuid4().hex}{suffix}"


# ---------------------------------------------------------------------------
# 标注校验
# ---------------------------------------------------------------------------
def validate_annotation(status: str, reference_speed_mps: Any, notes: Any) -> tuple[str, float | None, str]:
    """校验人工标注：valid 只接受有限正数 m/s；invalid 可无速度，填写时同样必须有限正数。"""
    if status not in ALLOWED_STATUS:
        raise AnnotationError(f"标注状态无效：{status!r}")
    if notes is None:
        notes_text = ""
    elif isinstance(notes, str):
        notes_text = notes.strip()
    else:
        raise AnnotationError("备注必须是文本")
    if len(notes_text) > 2000:
        raise AnnotationError("备注过长（最多 2000 字符）")

    speed: float | None
    if reference_speed_mps is None or (isinstance(reference_speed_mps, str) and reference_speed_mps.strip() == ""):
        speed = None
    else:
        if isinstance(reference_speed_mps, bool):
            raise AnnotationError("弹速必须是有限正数 m/s")
        if isinstance(reference_speed_mps, str):
            try:
                text = reference_speed_mps.strip()
                if not text or "_" in text:
                    raise ValueError
                value = float(text)
            except ValueError as exc:
                raise AnnotationError(f"弹速不是有效数值：{reference_speed_mps!r}") from exc
        elif isinstance(reference_speed_mps, (int, float)):
            value = float(reference_speed_mps)
        else:
            raise AnnotationError("弹速必须是有限正数 m/s")
        if not math.isfinite(value) or value <= 0.0:
            raise AnnotationError(f"弹速必须为有限正数 m/s（收到 {reference_speed_mps!r}）")
        speed = value
    if status == "valid" and speed is None:
        raise AnnotationError("确认有效必须填写本发参考弹速（有限正数 m/s）")
    if status == "pending" and speed is not None:
        raise AnnotationError("待标注状态不应写入弹速")
    return status, speed, notes_text


# ---------------------------------------------------------------------------
# 设置、锁与会话日志
# ---------------------------------------------------------------------------
@dataclass
class Settings:
    dll_path: str = ""
    probe_serial: str = ""
    speed_khz: int = 4000
    layout_path: str = ""
    python_path: str = ""
    trigger_config: dict[str, int] | None = None
    operator: str = ""

    def to_dict(self) -> dict[str, Any]:
        return {
            "dll_path": self.dll_path,
            "probe_serial": self.probe_serial,
            "speed_khz": int(self.speed_khz),
            "layout_path": self.layout_path,
            "python_path": self.python_path,
            "trigger_config": dict(self.trigger_config or {}),
            "operator": self.operator,
        }

    @staticmethod
    def from_dict(data: Any) -> "Settings":
        if not isinstance(data, dict):
            return Settings()
        cfg = data.get("trigger_config")
        return Settings(
            dll_path=str(data.get("dll_path", "")),
            probe_serial=str(data.get("probe_serial", "")),
            speed_khz=int(data.get("speed_khz", 4000) or 4000),
            layout_path=str(data.get("layout_path", "")),
            python_path=str(data.get("python_path", "")),
            trigger_config={k: int(v) for k, v in cfg.items()} if isinstance(cfg, dict) else None,
            operator=str(data.get("operator", "")),
        )


class SettingsStore:
    def __init__(self, paths: ToolPaths, ops: FsOps | None = None):
        self.paths = paths
        self.ops = ops or FsOps()

    def load(self) -> Settings:
        path = self.paths.settings_file
        if not self.ops.exists(path):
            return Settings()
        try:
            raw = json.loads(self.ops.read_bytes(path).decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            raise StorageError(f"设置文件损坏 {path}: {exc}") from exc
        return Settings.from_dict(raw)

    def save(self, settings: Settings) -> None:
        self.ops.mkdirs(self.paths.config_dir)
        tmp = self.ops.temp_path(self.paths.config_dir, ".settings.json")
        self.ops.write_text_sync(tmp, json.dumps(settings.to_dict(), ensure_ascii=False, indent=2) + "\n")
        self.ops.replace(tmp, self.paths.settings_file)


class SessionLock:
    """共享工具根目录单会话锁：含电脑名/PID/随机会话ID；不自动抢占或删除他人锁。"""

    def __init__(self, paths: ToolPaths, clock: Clock, ops: FsOps | None = None):
        self.paths = paths
        self.clock = clock
        self.ops = ops or FsOps()
        self.session_id = uuid.uuid4().hex
        self.path = paths.shared_lock_file
        self.held = False

    def acquire(self) -> None:
        self.ops.mkdirs(self.paths.runtime_root_dir)
        info = {
            "computer": self.paths.computer,
            "pid": os.getpid(),
            "session_id": self.session_id,
            "created_utc": self.clock.utc_now_str(),
        }
        text = json.dumps(info, ensure_ascii=False)
        try:
            with open(self.path, "x", encoding="utf-8") as handle:
                handle.write(text)
                handle.flush()
                os.fsync(handle.fileno())
        except FileExistsError as exc:
            from .errors import LockHeldError

            raw_text = ""
            held_info: Any = None
            try:
                raw_text = self.path.read_text(encoding="utf-8", errors="replace")
                held_info = json.loads(raw_text)
            except Exception:
                pass
            who = ""
            if isinstance(held_info, dict):
                who = f"（电脑 {held_info.get('computer')}，PID {held_info.get('pid')}，会话 {held_info.get('session_id')}）"
            raise LockHeldError(
                f"共享工具目录已有会话锁 {self.path}{who}。请确认没有另一份 GUI 在用；"
                "若不是本机已退出会话，需人工核对后删除/重命名该锁文件再启动。",
                path=str(self.path),
                info=held_info,
                raw_text=raw_text,
            ) from exc
        except OSError as exc:
            raise StorageUnavailableError(f"无法创建会话锁 {self.path}: {exc}") from exc
        self.held = True

    def release(self) -> None:
        if not self.held:
            return
        self.held = False
        try:
            data = json.loads(self.path.read_text(encoding="utf-8"))
            if isinstance(data, dict) and data.get("session_id") == self.session_id:
                os.unlink(self.path)
        except OSError:
            pass
        except ValueError:
            pass

    @staticmethod
    def manual_clear(lock_path: Path) -> Path:
        """人工确认后的锁恢复：重命名保留旧锁内容，不静默删除。"""
        stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        target = Path(lock_path).with_name(f"session.lock.manual-{stamp}")
        os.rename(lock_path, target)
        return target


class SessionLog:
    """logs/<computer>/<session-uuid>.jsonl 追加日志（退出时可用）。"""

    def __init__(self, paths: ToolPaths, clock: Clock, ops: FsOps | None = None):
        self.paths = paths
        self.clock = clock
        self.ops = ops or FsOps()

    def write(self, session_uuid: str | None, event: str, **fields: Any) -> None:
        if not session_uuid:
            return
        self.ops.mkdirs(self.paths.logs_dir)
        record = {"utc": self.clock.utc_now_str(), "session_uuid": session_uuid, "event": event}
        record.update(fields)
        line = json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n"
        try:
            with open(self.paths.log_file(session_uuid), "a", encoding="utf-8") as handle:
                handle.write(line)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            raise StorageUnavailableError(f"无法写入会话日志：{exc}") from exc


# ---------------------------------------------------------------------------
# 波形/元数据存档
# ---------------------------------------------------------------------------
def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json_temp(ops: FsOps, directory: Path, document: dict) -> Path:
    tmp = ops.temp_path(directory, ".json.part")
    text = json.dumps(document, ensure_ascii=False, indent=2) + "\n"
    ops.write_text_sync(tmp, text)
    # 重读校验
    try:
        back = json.loads(ops.read_bytes(tmp).decode("utf-8"))
    except (ValueError, UnicodeDecodeError) as exc:
        ops.unlink(tmp)
        raise StorageError(f"JSON 临时文件校验失败：{exc}") from exc
    if back != document:
        ops.unlink(tmp)
        raise StorageError("JSON 临时文件重读内容不一致")
    return tmp


def _verify_npz_file(ops: FsOps, path: Path, expected_samples) -> list[str]:
    """校验 NPZ schema=<u2、allow_pickle=False、逐点一致；返回问题列表。"""
    import numpy as np

    problems: list[str] = []
    try:
        with np.load(path, allow_pickle=False) as data:
            if "adc_raw" not in data.files:
                return ["NPZ 缺少 adc_raw 数组"]
            if len(data.files) != 1:
                problems.append(f"NPZ 含额外数组 {data.files}")
            arr = data["adc_raw"]
            if arr.dtype != np.dtype("<u2"):
                problems.append(f"adc_raw dtype={arr.dtype}，应为 <u2")
            if arr.ndim != 1:
                problems.append(f"adc_raw 维度 {arr.ndim}，应为一维")
            if expected_samples is not None:
                exp = np.asarray(expected_samples, dtype="<u2")
                if arr.shape != exp.shape:
                    problems.append(f"adc_raw 长度 {arr.shape} 与期望 {exp.shape} 不一致")
                elif not np.array_equal(arr, exp):
                    problems.append("adc_raw 逐点内容与期望不一致")
            if arr.size and int(arr.max()) > 4095:
                problems.append("adc_raw 存在超出 12 位的码值")
    except Exception as exc:
        problems.append(f"NPZ 读取失败：{exc}")
    return problems


class ArchiveStore:
    def __init__(self, paths: ToolPaths, ops: FsOps | None = None):
        self.paths = paths
        self.ops = ops or FsOps()

    # -- 配对写入 -----------------------------------------------------------
    def commit_capture(self, session_dir: Path, stem: str, document: dict, samples) -> dict:
        """原始提交：临时 NPZ→校验→不覆盖改名；临时 JSON(pending)→校验→不覆盖改名→重开核对。"""
        import numpy as np

        arrays = np.ascontiguousarray(np.asarray(samples, dtype="<u2"))
        if arrays.ndim != 1 or arrays.size == 0:
            raise StorageError("待保存波形为空或维度错误")
        self.ops.mkdirs(session_dir)
        npz_path = Path(session_dir) / f"{stem}.npz"
        json_path = Path(session_dir) / f"{stem}.json"
        doc = json.loads(json.dumps(document))  # 深拷贝
        doc.setdefault("waveform", {})
        doc["waveform"]["npz_relative_path"] = f"{stem}.npz"
        doc.setdefault("storage", {})

        tmp_npz = self.ops.temp_path(session_dir, ".npz.part")
        try:
            with open(tmp_npz, "wb") as handle:
                np.savez(handle, adc_raw=arrays)
                handle.flush()
                os.fsync(handle.fileno())
        except OSError as exc:
            try:
                self.ops.unlink(tmp_npz)
            except Exception:
                pass
            raise StorageUnavailableError(f"写入临时 NPZ 失败：{exc}") from exc
        problems = _verify_npz_file(self.ops, tmp_npz, arrays)
        if problems:
            self.ops.unlink(tmp_npz)
            raise StorageError("临时 NPZ 校验失败：" + "；".join(problems))
        npz_bytes = self.ops.read_bytes(tmp_npz)
        sha = _sha256_hex(npz_bytes)
        # 不覆盖提交 NPZ（目标已存在则比较内容，不同内容报冲突）
        committed_existing = False
        try:
            self.ops.rename_noclobber(tmp_npz, npz_path)
        except FileExistsError:
            existing_sha = _sha256_hex(self.ops.read_bytes(npz_path))
            if existing_sha != sha:
                self.ops.unlink(tmp_npz)
                raise StorageConflictError(
                    f"目标波形已存在且内容不同，拒绝覆盖：{npz_path}（既有 SHA256 {existing_sha[:12]}…）"
                )
            self.ops.unlink(tmp_npz)
            committed_existing = True
        doc["waveform"]["sha256"] = sha
        doc["waveform"]["file_bytes"] = len(npz_bytes)
        doc.setdefault("annotation", {})
        if "annotation_revision" not in doc["annotation"]:
            doc["annotation"]["annotation_revision"] = 0
        doc["storage"]["storage_state"] = "saving"
        doc["storage"]["waveform_committed"] = True
        doc["storage"]["annotation_committed"] = bool(
            doc["annotation"].get("status") in ("valid", "invalid")
        )

        tmp_json = _write_json_temp(self.ops, session_dir, doc)
        try:
            self.ops.rename_noclobber(tmp_json, json_path)
        except FileExistsError:
            try:
                existing = json.loads(self.ops.read_bytes(json_path).decode("utf-8"))
            except Exception:
                existing = None
            self.ops.unlink(tmp_json)
            if existing != doc:
                raise StorageConflictError(f"目标元数据已存在且内容不同，拒绝覆盖：{json_path}")
            committed_existing = True
        # 重开最终对文件核对后才算提交成功
        final_doc = self.load_document(json_path)
        if final_doc != doc:
            raise StorageError("最终 JSON 重读内容与提交内容不一致")
        problems = _verify_npz_file(self.ops, npz_path, arrays)
        if problems:
            raise StorageError("最终 NPZ 重读校验失败：" + "；".join(problems))
        if _sha256_hex(self.ops.read_bytes(npz_path)) != sha:
            raise StorageError("最终 NPZ 文件 SHA256 与写入时不一致")
        # 提交完成后把 storage_state 标为 pending_annotation，并以替换方式更新 JSON
        if final_doc["storage"].get("storage_state") != "pending_annotation":
            final_doc["storage"]["storage_state"] = "pending_annotation"
            tmp2 = _write_json_temp(self.ops, session_dir, final_doc)
            self._replace_checked(tmp2, json_path, expected=final_doc)
            doc = final_doc
        result = {
            "npz_path": str(npz_path),
            "json_path": str(json_path),
            "session_dir": str(session_dir),
            "sha256": sha,
            "document": doc,
            "existing": committed_existing,
        }
        return result

    def _replace_checked(self, tmp: Path, json_path: Path, expected: dict) -> dict:
        try:
            self.ops.replace(tmp, json_path)
        except StorageUnavailableError:
            self.ops.unlink(tmp)
            raise
        back = self.load_document(json_path)
        if back != expected:
            raise StorageError("替换后的 JSON 重读内容不一致")
        return back

    # -- 标注更新 -----------------------------------------------------------
    def load_document(self, json_path: Path | str) -> dict:
        path = Path(json_path)
        raw = self.ops.read_bytes(path)
        try:
            doc = json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            raise StorageError(f"JSON 解析失败 {path}: {exc}") from exc
        if not isinstance(doc, dict):
            raise StorageError(f"JSON 顶层不是对象：{path}")
        return doc

    def annotate(
        self,
        json_path: Path | str,
        *,
        status: str,
        reference_speed_mps: Any,
        notes: Any,
        expected_revision: int,
        updated_at: str,
    ) -> dict:
        """只替换 JSON：先核对 revision 未被外部更改，再写临时文件校验并同目录替换。"""
        path = Path(json_path)
        current = self.load_document(path)
        ann = current.get("annotation")
        if not isinstance(ann, dict):
            raise StorageError("JSON 缺少 annotation 组")
        actual_rev = int(ann.get("annotation_revision", 0))
        if actual_rev != int(expected_revision):
            raise RevisionConflictError(
                f"标注 revision 已被外部更改（期望 {expected_revision}，实际 {actual_rev}），已停止以避免覆盖",
                expected=int(expected_revision),
                actual=actual_rev,
            )
        status_n, speed, notes_text = validate_annotation(status, reference_speed_mps, notes)
        new_doc = json.loads(json.dumps(current))
        new_doc["annotation"] = {
            "status": status_n,
            "reference_speed_mps": speed,
            "notes": notes_text,
            "annotation_revision": actual_rev + 1,
            "updated_at": updated_at,
        }
        new_doc.setdefault("time", {})
        new_doc["time"]["annotated_pc_utc"] = updated_at
        new_doc.setdefault("storage", {})
        new_doc["storage"]["annotation_committed"] = status_n in ("valid", "invalid")
        new_doc["storage"]["storage_state"] = "annotated" if status_n in ("valid", "invalid") else "pending_annotation"
        tmp = _write_json_temp(self.ops, path.parent, new_doc)
        # 替换前再次确认 revision 未被并发更改
        again = self.load_document(path)
        if int(again.get("annotation", {}).get("annotation_revision", -1)) != actual_rev:
            self.ops.unlink(tmp)
            raise RevisionConflictError(
                "标注 revision 在提交前被外部更改，已停止以避免覆盖",
                expected=actual_rev,
                actual=again.get("annotation", {}).get("annotation_revision"),
            )
        return self._replace_checked(tmp, path, expected=new_doc)

    # -- CSV 派生导出 -------------------------------------------------------
    def export_csv(self, json_path: Path | str) -> Path:
        import numpy as np

        path = Path(json_path)
        doc = self.load_document(path)
        wave = doc.get("waveform", {})
        adc = doc.get("adc_power", {})
        npz_rel = wave.get("npz_relative_path")
        if not npz_rel:
            raise StorageError("JSON 缺少 waveform.npz_relative_path")
        npz_path = path.parent / npz_rel
        try:
            with np.load(npz_path, allow_pickle=False) as data:
                arr = np.asarray(data["adc_raw"], dtype="<u2")
        except Exception as exc:
            raise StorageError(f"读取 NPZ 失败：{exc}") from exc
        trigger_index = int(wave.get("trigger_index", 500))
        zero = int(adc.get("zero_code", 2048))
        vdda = float(adc.get("vdda_mv", 0))
        lines = ["sample_index,time_us,adc_code,differential_mv\n"]
        for i in range(int(arr.size)):
            code = int(arr[i])
            mv = (code - zero) * vdda / float(zero) if zero else 0.0
            lines.append(f"{i},{(i - trigger_index) * 10},{code},{mv:.6f}\n")
        csv_path = path.with_suffix(".csv")
        tmp = self.ops.temp_path(path.parent, ".csv.part")
        self.ops.write_text_sync(tmp, "".join(lines))
        self.ops.replace(tmp, csv_path)
        return csv_path

    # -- 一致性验证与恢复扫描 ------------------------------------------------
    def verify_pair(self, json_path: Path | str) -> dict:
        """校验 JSON + NPZ 对；返回 {ok, problems, kind, document, npz_path}。"""
        path = Path(json_path)
        problems: list[str] = []
        doc: dict | None = None
        try:
            doc = self.load_document(path)
        except StorageError as exc:
            return {"ok": False, "problems": [str(exc)], "kind": "corrupt", "document": None, "json_path": path}
        if int(doc.get("schema", 0)) != SCHEMA_CAPTURE:
            problems.append(f"JSON schema={doc.get('schema')} 不受支持")
        wave = doc.get("waveform") if isinstance(doc.get("waveform"), dict) else {}
        npz_rel = wave.get("npz_relative_path")
        npz_path = path.parent / npz_rel if npz_rel else None
        if npz_path is None or not self.ops.exists(npz_path):
            problems.append("JSON 引用的 NPZ 缺失")
        else:
            try:
                sha = _sha256_hex(self.ops.read_bytes(npz_path))
                if sha != wave.get("sha256"):
                    problems.append("NPZ 文件 SHA256 与 JSON 记录不符")
                file_problems = _verify_npz_file(self.ops, npz_path, None)
                problems.extend(file_problems)
                if not file_problems:
                    import numpy as np

                    with np.load(npz_path, allow_pickle=False) as data:
                        arr = np.asarray(data["adc_raw"], dtype="<u2")
                    if int(wave.get("n_points", -1)) != int(arr.size):
                        problems.append("NPZ 点数与 JSON n_points 不符")
                    if int(wave.get("crc32", -1)) != P.logical_waveform_crc(arr):
                        problems.append("NPZ 逻辑 CRC 与 JSON waveform.crc32 不符")
            except StorageUnavailableError as exc:
                problems.append(f"无法读取 NPZ：{exc}")
        ann = doc.get("annotation") if isinstance(doc.get("annotation"), dict) else {}
        if ann.get("status") not in ALLOWED_STATUS:
            problems.append(f"annotation.status 无效：{ann.get('status')!r}")
        kind = "corrupt"
        if not problems:
            kind = "pending_annotation" if ann.get("status") == "pending" else "annotated"
        return {"ok": not problems, "problems": problems, "kind": kind, "document": doc,
                "json_path": path, "npz_path": npz_path}

    def scan(self) -> list[dict]:
        """启动/重连恢复扫描：待标注、已标注、损坏、孤立 NPZ、仅临时文件。"""
        entries: list[dict] = []
        root = self.paths.captures_root
        if not self.ops.exists(root):
            return entries
        for day in self.ops.listdir(root):
            if not self.ops.is_dir(day):
                continue
            for session_dir in self.ops.listdir(day):
                if not self.ops.is_dir(session_dir):
                    continue
                files = self.ops.listdir(session_dir)
                referenced: set[str] = set()
                for item in files:
                    if item.name.startswith(".tmp-"):
                        entries.append({"kind": "incomplete_temp", "path": str(item), "directory": str(session_dir)})
                        continue
                    if item.suffix == ".json":
                        result = self.verify_pair(item)
                        if result["ok"]:
                            if result.get("npz_path") is not None:
                                referenced.add(Path(result["npz_path"]).name)
                            entries.append({
                                "kind": result["kind"],
                                "json_path": str(item),
                                "npz_path": str(result.get("npz_path")) if result.get("npz_path") else None,
                                "document": result["document"],
                                "problems": [],
                            })
                        else:
                            entries.append({
                                "kind": "corrupt",
                                "json_path": str(item),
                                "npz_path": str(result.get("npz_path")) if result.get("npz_path") else None,
                                "document": result.get("document"),
                                "problems": result["problems"],
                            })
                for item in files:
                    if item.suffix == ".npz" and item.name not in referenced:
                        entries.append({"kind": "orphan", "npz_path": str(item),
                                        "json_path": None, "directory": str(session_dir), "problems": []})
        return entries

    def find_by_key(self, mcu_uid: str, nonce: int, capture_id: int) -> dict | None:
        """按录制键（MCU UID+nonce+capture_id）查找已存在的合格配对记录。"""
        for entry in self.scan():
            if entry.get("kind") not in ("pending_annotation", "annotated"):
                continue
            doc = entry.get("document") or {}
            ident = doc.get("identity", {})
            try:
                if (str(ident.get("mcu_uid", "")) == mcu_uid and
                        int(str(ident.get("nonce", "0"))) == int(nonce) and
                        int(ident.get("capture_id", -1)) == int(capture_id)):
                    return entry
            except (TypeError, ValueError):
                continue
        return None

    def write_session_doc(self, session_dir: Path, document: dict) -> None:
        self.ops.mkdirs(session_dir)
        tmp = self.ops.temp_path(session_dir, ".session.json")
        self.ops.write_text_sync(tmp, json.dumps(document, ensure_ascii=False, indent=2) + "\n")
        self.ops.replace(tmp, Path(session_dir) / "session.json")

    def load_session_doc(self, session_dir: Path) -> dict | None:
        path = Path(session_dir) / "session.json"
        if not self.ops.exists(path):
            return None
        try:
            return json.loads(self.ops.read_bytes(path).decode("utf-8"))
        except (ValueError, UnicodeDecodeError, StorageUnavailableError):
            return None

    def load_capture_samples(self, json_path: Path | str):
        import numpy as np

        path = Path(json_path)
        doc = self.load_document(path)
        npz_path = path.parent / doc["waveform"]["npz_relative_path"]
        try:
            with np.load(npz_path, allow_pickle=False) as data:
                return np.asarray(data["adc_raw"], dtype="<u2").copy()
        except Exception as exc:
            raise StorageError(f"读取波形失败 {npz_path}: {exc}") from exc
