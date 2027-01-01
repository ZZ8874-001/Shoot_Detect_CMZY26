"""可选固件烧录的镜像解析与校验（HEX/BIN → 应用区 112 KiB 镜像）。

仅允许写入应用区 [0x08000000, 0x0801C000)：设置区 0x0801C000 与校准 A/B 区
0x0801D000..0x08020000 永不擦写。烧录走显式用户确认的可选功能，不影响录制流程默认的
只 attach 权限。"""
from __future__ import annotations

import hashlib
import struct
from dataclasses import dataclass
from pathlib import Path

from .errors import RecorderToolError

APP_FLASH_BASE = 0x08000000
APP_FLASH_SIZE = 112 * 1024          # 0x1C000：链接脚本 application Flash
APP_FLASH_END = APP_FLASH_BASE + APP_FLASH_SIZE
FLASH_PAGE_SIZE = 2048               # STM32L432 2 KiB 页
FLASH_ERASED_BYTE = 0xFF
SETTINGS_BASE = 0x0801C000           # 仅用于说明/拒绝越界
CALIBRATION_BASE = 0x0801D000


class FirmwareImageError(RecorderToolError):
    """固件镜像缺失、格式错误或超出允许的应用区。"""


@dataclass(frozen=True)
class FirmwareImage:
    path: str
    fmt: str                 # "hex" | "bin" | "elf"
    sha256: str              # 原始文件 SHA256
    file_bytes: int
    data_bytes: int          # 镜像中实际负载字节数
    start_address: int
    end_address: int         # 半开区间 [start, end)
    app_image: bytes         # 整个应用区 112 KiB（未覆盖部分 0xFF）
    app_pages: tuple[int, ...]  # 被镜像覆盖的应用区 2 KiB 页号（0..55）

    @property
    def summary(self) -> str:
        return (
            f"{Path(self.path).name} ({self.fmt.upper()}) {self.file_bytes} 字节，负载 {self.data_bytes} 字节，"
            f"地址 [0x{self.start_address:08X}, 0x{self.end_address:08X})，应用区 112 KiB 全擦写"
            f"（不含设置/校准区），SHA256 {self.sha256}"
        )


def _in_app_region(address: int) -> bool:
    return APP_FLASH_BASE <= address < APP_FLASH_END


def parse_hex_file(text: str) -> dict[int, int]:
    """解析 Intel HEX（支持 00/01/04；02/03/05 规范化处理或拒绝）。"""
    memory: dict[int, int] = {}
    upper = 0
    saw_eof = False
    for lineno, raw in enumerate(text.splitlines(), start=1):
        line = raw.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise FirmwareImageError(f"HEX 第{lineno}行不是以 ':' 开头")
        body = line[1:]
        try:
            data = bytes.fromhex(body)
        except ValueError as exc:
            raise FirmwareImageError(f"HEX 第{lineno}行含非十六进制字符") from exc
        if len(data) < 5:
            raise FirmwareImageError(f"HEX 第{lineno}行长度不足")
        count = data[0]
        if len(data) != count + 5:
            raise FirmwareImageError(f"HEX 第{lineno}行长度与记录字节数不符")
        if (sum(data) & 0xFF) != 0:
            raise FirmwareImageError(f"HEX 第{lineno}行校验和错误")
        address = (data[1] << 8) | data[2]
        record_type = data[3]
        payload = data[4:4 + count]
        if record_type == 0x00:
            base = (upper << 16) + address
            for i, value in enumerate(payload):
                addr = base + i
                if not _in_app_region(addr):
                    raise FirmwareImageError(
                        f"HEX 第{lineno}行地址 0x{addr:08X} 超出应用区 "
                        f"[0x{APP_FLASH_BASE:08X}, 0x{APP_FLASH_END:08X})；拒绝烧写设置/校准区"
                    )
                if addr in memory and memory[addr] != value:
                    raise FirmwareImageError(f"HEX 第{lineno}行地址 0x{addr:08X} 与先前数据冲突")
                memory[addr] = value
        elif record_type == 0x01:
            if count != 0:
                raise FirmwareImageError(f"HEX 第{lineno}行 EOF 记录长度异常")
            saw_eof = True
            break
        elif record_type == 0x04:
            if count != 2:
                raise FirmwareImageError(f"HEX 第{lineno}行扩展线性地址长度错误")
            upper = (payload[0] << 8) | payload[1]
        elif record_type in (0x02, 0x03, 0x05):
            # 02 扩展段地址（若出现则等价展开）；03 起始段地址、05 起始线性地址与内容无关，忽略
            if record_type == 0x02:
                if count != 2:
                    raise FirmwareImageError(f"HEX 第{lineno}行扩展段地址长度错误")
                upper = ((payload[0] << 8) | payload[1]) << 12
            # 03/05：启动地址记录，不影响内存内容
        else:
            raise FirmwareImageError(f"HEX 第{lineno}行不支持的记录类型 0x{record_type:02X}")
    if not memory:
        raise FirmwareImageError("HEX 中没有任何数据记录")
    if not saw_eof:
        raise FirmwareImageError("HEX 缺少 EOF（:00000001FF）记录")
    return memory


def parse_elf_app_image(raw: bytes) -> dict[int, int]:
    """解析小端 ELF32 (ARM) 的 PT_LOAD 段，仅允许落在应用区内的加载段。"""
    if len(raw) < 52 or raw[:4] != b"\x7fELF":
        raise FirmwareImageError("不是有效的 ELF 文件")
    if raw[4] != 1 or raw[5] != 1:
        raise FirmwareImageError("仅支持小端 ELF32（ARM）")
    (_e_type, e_machine, _ver, _entry, e_phoff, _shoff, _flags, _ehsize,
     e_phentsize, e_phnum, _shentsize, _shnum, _shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", raw, 16)
    if e_machine != 40:
        raise FirmwareImageError(f"不是 ARM ELF（e_machine={e_machine}）")
    count = 0
    if e_phentsize < 32 or e_phnum == 0:
        raise FirmwareImageError("ELF 缺少程序头表")
    memory: dict[int, int] = {}
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        if off + 32 > len(raw):
            raise FirmwareImageError("ELF 程序头表越界")
        (p_type, p_offset, _p_vaddr, p_paddr, p_filesz, _p_memsz, _p_flags,
         _p_align) = struct.unpack_from("<IIIIIIII", raw, off)
        if p_type != 1 or p_filesz == 0:  # PT_LOAD
            continue
        if p_offset + p_filesz > len(raw):
            raise FirmwareImageError("ELF PT_LOAD 文件范围越界")
        start = p_paddr
        end = p_paddr + p_filesz
        if not (APP_FLASH_BASE <= start and end <= APP_FLASH_END):
            raise FirmwareImageError(
                f"ELF 加载段 [0x{start:08X}, 0x{end:08X}) 超出应用区 "
                f"[0x{APP_FLASH_BASE:08X}, 0x{APP_FLASH_END:08X})；拒绝烧写设置/校准区"
            )
        data = raw[p_offset:p_offset + p_filesz]
        for j, value in enumerate(data):
            addr = start + j
            if addr in memory and memory[addr] != value:
                raise FirmwareImageError(f"ELF 加载段地址 0x{addr:08X} 数据冲突")
            memory[addr] = value
        count += 1
    if count == 0 or APP_FLASH_BASE not in memory:
        raise FirmwareImageError(
            f"ELF 中没有覆盖应用起始地址 0x{APP_FLASH_BASE:08X} 的 PT_LOAD 段；拒绝烧录"
        )
    return memory


def default_firmware_dir(tool_root: str | Path) -> Path:
    """为文件对话框推荐最近的 release/<版本> 目录（共享部署时来自仓库根）。"""
    root = Path(tool_root).resolve()
    try:
        repo_root = root.parents[1]
        rel = repo_root / "release"
        if rel.is_dir():
            candidates = [p.parent for p in rel.glob("*/Shoot_Detect_CMZY26.hex")
                          if ".build" not in p.parts]
            if candidates:
                candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
                return candidates[0]
    except Exception:
        pass
    return root


def load_firmware_image(path: str | Path) -> FirmwareImage:
    """读取 HEX/BIN 并校验地址范围，返回按应用区对齐的 112 KiB 烧录镜像。

    应用区全部用 0xFF 填充，保证旧固件残留被擦除，同时永不触及设置(0x0801C000+)与
    校准区(0x0801D000..0x08020000)。镜像必须包含 0x08000000 处的向量表起始字节。"""
    p = Path(path)
    try:
        raw = p.read_bytes()
    except OSError as exc:
        raise FirmwareImageError(f"无法读取固件镜像 {p}: {exc}") from exc
    if not raw:
        raise FirmwareImageError(f"固件镜像为空：{p}")
    suffix = p.suffix.lower()
    if suffix == ".hex":
        fmt = "hex"
        try:
            text = raw.decode("ascii")
        except UnicodeDecodeError as exc:
            raise FirmwareImageError(f"HEX 文件不是 ASCII 文本：{p}") from exc
        memory = parse_hex_file(text)
    elif suffix == ".bin":
        fmt = "bin"
        if len(raw) > APP_FLASH_SIZE:
            raise FirmwareImageError(
                f"BIN 大小 {len(raw)} 字节超出应用区 {APP_FLASH_SIZE} 字节（不允许进入设置/校准区）"
            )
        memory = {APP_FLASH_BASE + i: b for i, b in enumerate(raw)}
    elif suffix == ".elf":
        fmt = "elf"
        memory = parse_elf_app_image(raw)
    else:
        raise FirmwareImageError(
            "仅支持 .hex / .bin / .elf 固件镜像（ELF 按 PT_LOAD 应用区加载段解析）"
        )

    if APP_FLASH_BASE not in memory:
        raise FirmwareImageError(
            f"固件镜像未覆盖应用起始地址 0x{APP_FLASH_BASE:08X}（缺少向量表起始）；拒绝烧录"
        )
    start = min(memory)
    end = max(memory) + 1
    pages = sorted({(addr - APP_FLASH_BASE) // FLASH_PAGE_SIZE for addr in memory})
    app = bytearray([FLASH_ERASED_BYTE]) * APP_FLASH_SIZE
    for addr, value in memory.items():
        app[addr - APP_FLASH_BASE] = value
    sha = hashlib.sha256(raw).hexdigest()
    return FirmwareImage(
        path=str(p), fmt=fmt, sha256=sha, file_bytes=len(raw), data_bytes=len(memory),
        start_address=start, end_address=end, app_image=bytes(app), app_pages=tuple(pages),
    )
