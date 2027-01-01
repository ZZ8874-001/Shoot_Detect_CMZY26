"""时钟抽象：系统时钟（生产）与可注入假时钟（测试）。"""

from __future__ import annotations

import time
from datetime import datetime, timezone
from typing import Protocol


def format_utc_iso(dt: datetime) -> str:
    """UTC 时间格式化为带毫秒的 ISO-8601 字符串，例如 2027-01-01T12:34:56.789Z。"""
    dt = dt.astimezone(timezone.utc)
    return dt.strftime("%Y-%m-%dT%H:%M:%S.") + f"{dt.microsecond // 1000:03d}Z"


def format_utc_stem(dt: datetime) -> str:
    """文件名用 UTC 时间戳：YYYYMMDDTHHMMSS.mmmZ。"""
    dt = dt.astimezone(timezone.utc)
    return dt.strftime("%Y%m%dT%H%M%S.") + f"{dt.microsecond // 1000:03d}Z"


class Clock(Protocol):
    def utc_now(self) -> datetime: ...
    def utc_now_str(self) -> str: ...
    def monotonic(self) -> float: ...
    def sleep(self, seconds: float) -> None: ...


class SystemClock:
    """真实时钟。sleep 仅用于 J-Link 工作线程内部的短轮询间隔。"""

    def utc_now(self) -> datetime:
        return datetime.now(timezone.utc)

    def utc_now_str(self) -> str:
        return format_utc_iso(self.utc_now())

    def monotonic(self) -> float:
        return time.monotonic()

    def sleep(self, seconds: float) -> None:
        if seconds > 0:
            time.sleep(seconds)
