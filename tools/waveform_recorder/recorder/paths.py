"""工具根目录派生路径与命名规则（计划 §10.1/§10.2，N01）。

所有程序管理的路径都从工具根目录（recorder_gui.py 所在目录）的绝对路径派生，
绝不读取当前工作目录、Documents、AppData 或 TEMP 作为数据回退位置。
"""

from __future__ import annotations

import re
import socket
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path

_INVALID_NAME_CHARS = re.compile(r'[<>:"/\\|?*\x00-\x1f]')


def sanitize_computer_name(name: str | None = None) -> str:
    """把计算机名转换为可用作单级目录名的字符串。"""
    raw = socket.gethostname() if name is None else name
    cleaned = _INVALID_NAME_CHARS.sub("_", raw).strip().rstrip(". ")
    return cleaned or "unknown"


def session_short_id(session_uuid: str) -> str:
    """会话 UUID 去连字符后的前 8 位小写十六进制。"""
    hex_only = session_uuid.replace("-", "").lower()
    return hex_only[:8]


def nonce_short_id(nonce: int) -> str:
    """nonce 的 16 位十六进制字符串的前 8 位。"""
    return f"{nonce & 0xFFFFFFFFFFFFFFFF:016x}"[:8]


def make_capture_stem(ready_utc: datetime, session_uuid: str, capture_no: int, nonce: int) -> str:
    """捕获文件 stem：<UTC YYYYMMDDTHHMMSS.mmmZ>_<session8>_<captureNo:06d>_<nonceShort8>。

    文件名不含弹速和有效性，后续改标注不重命名、不覆盖 NPZ。
    """
    from .clock import format_utc_stem  # 延迟避免循环导入

    return f"{format_utc_stem(ready_utc)}_{session_short_id(session_uuid)}_{capture_no:06d}_{nonce_short_id(nonce)}"


@dataclass(frozen=True)
class ToolPaths:
    """工具根目录及其下全部应用管理路径。root 必须是绝对路径。"""

    root: Path
    computer: str

    def __post_init__(self) -> None:
        root = Path(self.root)
        if not root.is_absolute():
            # 不做隐式解析：调用方必须传入绝对路径（resolved __file__ 父目录）
            root = root.resolve()
        object.__setattr__(self, "root", root)
        object.__setattr__(self, "computer", sanitize_computer_name(self.computer))

    # --- 顶层目录 ---
    @property
    def config_dir(self) -> Path:
        return self.root / "config" / self.computer

    @property
    def settings_file(self) -> Path:
        return self.config_dir / "settings.json"

    @property
    def captures_root(self) -> Path:
        return self.root / "captures"

    @property
    def logs_dir(self) -> Path:
        return self.root / "logs" / self.computer

    @property
    def runtime_dir(self) -> Path:
        return self.root / "runtime" / self.computer

    @property
    def tmp_dir(self) -> Path:
        """pylink 探针锁、SDK 临时文件重定向目录（在导入任何 SDK 前创建）。"""
        return self.runtime_dir / "tmp"

    @property
    def runtime_root_dir(self) -> Path:
        """共享 runtime 根（跨电脑的单会话锁放在这里）。"""
        return self.root / "runtime"

    @property
    def shared_lock_file(self) -> Path:
        return self.runtime_root_dir / "session.lock"

    @property
    def lock_file(self) -> Path:
        return self.runtime_dir / "session.lock"

    @property
    def firmware_dir(self) -> Path:
        return self.root / "firmware"

    # --- 会话相关 ---
    def log_file(self, session_uuid: str) -> Path:
        return self.logs_dir / f"{session_uuid}.jsonl"

    def capture_session_dir(self, utc_date: str, session_uuid: str) -> Path:
        return self.captures_root / utc_date / session_uuid

    def relative_to_root(self, path: Path | str) -> str:
        """返回相对工具根目录的 POSIX 风格路径（日志/界面展示用）。"""
        p = Path(path)
        try:
            return p.resolve().relative_to(self.root).as_posix()
        except (ValueError, OSError):
            return str(p)

    def ensure_runtime_dirs(self) -> None:
        """创建 runtime/<computer>/ 与 tmp 子目录（启动阶段、导入 SDK 前调用）。"""
        self.tmp_dir.mkdir(parents=True, exist_ok=True)
