"""J-Link 后端（计划 §8.1）：只做 attach 与运行中 RAM 读写，不烧录/不复位/不 halt。

所有 J-Link 调用由上层 J-Link 工作线程串行执行；本模块的 PylinkBackend 只在
open()/read_memory()/write_memory()/close() 中访问探针。测试使用同接口的假后端。
"""

from __future__ import annotations

import os
import struct
from pathlib import Path
from typing import Any, Iterable, Sequence

from .errors import BackendError, BackendUnavailableError, TargetDisconnectedError

TARGET_CHIP = "STM32L432KB"
SWD_SPEEDS_KHZ = (1000, 2000, 4000)


def validate_dll(dll_path: str) -> Path:
    """验证 SEGGER JLink_x64.dll 存在且为 64 位 PE；绝不查找/执行 JLink.exe。"""
    path = Path(dll_path)
    if not path.is_file():
        raise BackendUnavailableError(f"未找到 J-Link DLL：{path}")
    try:
        with path.open("rb") as handle:
            dos = handle.read(0x40)
            if len(dos) < 0x40 or dos[:2] != b"MZ":
                raise BackendUnavailableError(f"不是有效的 PE DLL：{path}")
            pe_off = struct.unpack_from("<I", dos, 0x3C)[0]
            handle.seek(pe_off)
            header = handle.read(6)
            if len(header) < 6 or header[:4] != b"PE\x00\x00":
                raise BackendUnavailableError(f"PE 头无效：{path}")
            machine = struct.unpack_from("<H", header, 4)[0]
    except OSError as exc:
        raise BackendUnavailableError(f"无法读取 J-Link DLL {path}: {exc}") from exc
    if machine != 0x8664:
        raise BackendUnavailableError(
            f"J-Link DLL 不是 64 位 x64 版本（machine=0x{machine:04X}）：请选择与 64 位 Python 匹配的 JLink_x64.dll"
        )
    return path.resolve()


class PylinkBackend:
    """pylink-square 真实后端。仅 attach；写入地址另由 RamClient 白名单约束。"""

    def __init__(self, dll_path: str, serial_no: str | None = None, speed_khz: int = 4000):
        if speed_khz not in SWD_SPEEDS_KHZ:
            raise BackendUnavailableError(f"SWD 速率仅支持 {SWD_SPEEDS_KHZ} kHz，实际 {speed_khz}")
        self._dll_path = validate_dll(dll_path)
        self._serial = serial_no or None
        self._speed_khz = int(speed_khz)
        self._jlink: Any = None
        self._library: Any = None
        self.dll_version = ""
        self.probe_serial = ""
        self.target_info = ""

    def open(self) -> None:
        if self._jlink is not None:
            return
        # 探针锁/SDK 临时文件重定向应已由入口在导入 SDK 前配置；这里只传绝对 DLL 与 use_tmpcpy=False。
        os.environ.setdefault("PYLINK_USE_TMPCPY", "0")
        try:
            import pylink  # 延迟导入：无探针环境不初始化 SDK
        except Exception as exc:  # pragma: no cover - 依赖真实安装
            raise BackendUnavailableError(f"无法导入 pylink-square：{exc}") from exc
        try:
            from pylink import enums, library

            # pylink 2.x 的 JLink(lib=...) 需要 Library 对象，不是 DLL 路径字符串；
            # use_tmpcpy=False 复用已安装的 JLink_x64.dll，不复制临时副本。
            lib = library.Library(dllpath=str(self._dll_path), use_tmpcpy=False)
            self._library = lib
            link = pylink.JLink(lib=lib)
            self._jlink = link
            serial_no = None
            serial_text = str(self._serial or "").strip()
            if serial_text:
                try:
                    serial_no = int(serial_text)
                except ValueError as exc:
                    raise BackendUnavailableError(f"探针序列号必须是数字：{serial_text!r}") from exc
            link.open(serial_no=serial_no)
            link.set_tif(enums.JLinkInterfaces.SWD)
            link.set_speed(self._speed_khz)
            # connect 默认会把速率改回 auto；显式传 speed 保持配置值（仅 attach，不 reset/halt/flash）。
            link.connect(chip_name=TARGET_CHIP, speed=self._speed_khz)
            if not link.target_connected():
                raise TargetDisconnectedError("J-Link 未连接到目标（目标可能已停机或未供电）")
            try:
                self.dll_version = str(getattr(link, "version", "") or "")
            except Exception:
                self.dll_version = ""
            try:
                self.probe_serial = str(getattr(link, "serial_number", "") or serial_no or "")
            except Exception:
                self.probe_serial = str(serial_no or "")
            try:
                product = str(getattr(link, "product_name", "") or TARGET_CHIP)
            except Exception:
                product = TARGET_CHIP
            self.target_info = f"{product} / {TARGET_CHIP} (SWD {self._speed_khz} kHz, SN {self.probe_serial})"
        except BackendError:
            self.close()
            raise
        except Exception as exc:
            self.close()
            raise BackendUnavailableError(f"J-Link 打开/连接失败：{exc}") from exc

    def close(self) -> None:
        link, self._jlink = self._jlink, None
        self._library = None
        if link is None:
            return
        try:
            link.close()
        except Exception:
            pass

    def read_memory(self, address: int, length: int) -> bytes:
        if length <= 0:
            return b""
        link = self._require_link()
        try:
            values = link.memory_read8(int(address), int(length))
            if values is None or len(values) != length:
                raise TargetDisconnectedError(
                    f"J-Link 短读 0x{address:08X}+{length}：返回 {0 if values is None else len(values)} 字节"
                )
            return bytes(int(v) & 0xFF for v in values)
        except BackendError:
            raise
        except Exception as exc:
            raise TargetDisconnectedError(f"读取 RAM 0x{address:08X}+{length} 失败：{exc}") from exc

    def write_memory(self, address: int, data: bytes) -> None:
        if not data:
            return
        link = self._require_link()
        try:
            if len(data) == 4 and (address & 3) == 0:
                value = struct.unpack("<I", bytes(data))[0]
                link.memory_write32(int(address), [value])
            else:
                link.memory_write8(int(address), [int(b) for b in data])
        except Exception as exc:
            raise TargetDisconnectedError(f"写入 RAM 0x{address:08X}+{len(data)} 失败：{exc}") from exc

    def _require_link(self):
        if self._jlink is None:
            raise TargetDisconnectedError("J-Link 未连接")
        return self._jlink

    def flash_app(self, app_image: bytes, progress=None) -> None:
        """显式可选烧录：仅写应用区 112 KiB（0x08000000..0x0801C000），回读校验后复位运行。

        这是录制流程之外的用户显式操作；擦写范围不包含设置区(0x0801C000)与校准A/B区
        (0x0801D000..0x08020000)。不调用芯片整体擦除（unlock/erase）。
        """
        from .firmware_image import APP_FLASH_BASE, APP_FLASH_SIZE

        link = self._require_link()
        if len(app_image) != APP_FLASH_SIZE:
            raise BackendError(f"烧录镜像长度 {len(app_image)} 不符，应为应用区 {APP_FLASH_SIZE} 字节")
        last = {"phase": ""}

        def _on_progress(action, progress_string, percentage):
            phase = str(action)
            last["phase"] = phase
            if progress is not None:
                try:
                    progress(phase, int(percentage))
                except Exception:
                    pass

        try:
            # pylink flash() 内部 halt 并使用 flash loader 对目标地址范围擦除+编程+校验。
            link.flash(bytes(app_image), APP_FLASH_BASE, on_progress=_on_progress)
            # 回读逐字节核对（额外保险；不依赖 flash loader 的校验结果）
            for offset in range(0, APP_FLASH_SIZE, 16384):
                chunk = bytes(app_image[offset:offset + 16384])
                values = link.memory_read8(APP_FLASH_BASE + offset, len(chunk))
                if values is None or len(values) != len(chunk):
                    raise BackendError(f"烧录后回读短读（偏移 0x{APP_FLASH_BASE + offset:08X}）")
                got = bytes(int(v) & 0xFF for v in values)
                if got != chunk:
                    raise BackendError(f"烧录后回读校验失败（偏移 0x{APP_FLASH_BASE + offset:08X}）")
            # 复位并运行新固件（仅在显式烧录成功后执行）
            link.reset(ms=20, halt=False)
        except BackendError:
            raise
        except Exception as exc:
            raise BackendError(f"固件烧录失败：{exc}") from exc

    @staticmethod
    def list_probes(dll_path: str) -> list[str]:  # pragma: no cover - 依赖真实探针
        """枚举 USB 探针序列号（GUI 选择用）；无探针时返回空列表。"""
        validate_dll(dll_path)
        try:
            import pylink
            from pylink import library

            lib = library.Library(dllpath=str(dll_path), use_tmpcpy=False)
            link = pylink.JLink(lib=lib)
            try:
                probes = []
                for info in link.connected_emulators():
                    try:
                        probes.append(str(info.SerialNumber))
                    except Exception:
                        continue
                return probes
            finally:
                try:
                    link.close()
                except Exception:
                    pass
        except Exception:
            return []
