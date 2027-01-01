"""白名单 RAM 访问与协议操作（计划 §7.3/§7.4）。

所有读写都经过布局清单校验过的地址白名单；写入仅限请求邮箱组，
并按“先写参数与请求 CRC → 回读核对 → 最后单次 32 位写 command=request_seq”提交。
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any

import numpy as np

from . import protocol as P
from .errors import (
    AckTimeoutError,
    AddressNotAllowedError,
    ReadyReadError,
    TargetDisconnectedError,
)
from .layout import LayoutManifest

ACK_TIMEOUT_S = 2.0
ACK_POLL_INTERVAL_S = 0.02
DESC_READ_ATTEMPTS = 5
DESC_RETRY_SLEEP_S = 0.001
FULL_READ_ATTEMPTS = 3
RING_CHUNK_HALFWORDS = 512


class RamClient:
    """对后端内存读写的白名单封装：只允许布局清单声明的区域。"""

    def __init__(self, backend: Any, manifest: LayoutManifest):
        self._backend = backend
        self._m = manifest
        self._read_ranges = manifest.whitelist_read_ranges()
        self._write_ranges = manifest.whitelist_write_ranges()

    @property
    def manifest(self) -> LayoutManifest:
        return self._m

    def _check(self, addr: int, length: int, *, write: bool) -> None:
        if addr < 0 or length < 0:
            raise AddressNotAllowedError(f"非法地址/长度: addr={addr}, length={length}")
        end = addr + length
        ranges = self._write_ranges if write else self._read_ranges
        for lo, hi in ranges:
            if addr >= lo and end <= hi:
                return
        raise AddressNotAllowedError(
            f"地址区间 [0x{addr:08X}, 0x{end:08X}) 不在布局清单白名单内（{'写' if write else '读'}）"
        )

    def read_abs(self, addr: int, length: int) -> bytes:
        self._check(addr, length, write=False)
        data = self._backend.read_memory(addr, length)
        return bytes(data)

    def write_abs(self, addr: int, data: bytes) -> None:
        self._check(addr, len(data), write=True)
        self._backend.write_memory(addr, bytes(data))

    # -- s_recorder 内偏移访问 -------------------------------------------------
    def read_struct(self, offset: int, length: int) -> bytes:
        return self.read_abs(self._m.struct_address + offset, length)

    def write_struct(self, offset: int, data: bytes) -> None:
        self.write_abs(self._m.struct_address + offset, data)

    def read_ring(self, byte_offset: int, length: int) -> bytes:
        return self.read_abs(self._m.ring_address + byte_offset, length)

    # -- 协议读取 -------------------------------------------------------------
    def read_identity_raw(self) -> bytes:
        return self.read_struct(0, self._m.identity_span)

    def read_status(self) -> P.Status:
        raw = self.read_struct(self._m.status_start, self._m.status_read_size)
        if len(raw) != self._m.status_read_size:
            raise TargetDisconnectedError(
                f"状态区短读：期望 {self._m.status_read_size} 字节，实际 {len(raw)} 字节"
            )
        return P.parse_status(self._m, raw)

    def read_request_region_raw(self) -> bytes:
        return self.read_struct(self._m.request_start, self._m.request_end - self._m.request_start)

    def read_freeze_publish_seq(self) -> int:
        raw = self.read_struct(self._m.freeze_start, 4)
        if len(raw) != 4:
            raise TargetDisconnectedError(f"freeze_publish_seq 短读：{len(raw)} 字节")
        return P.unpack_u32(raw, 0)

    def read_freeze_raw(self) -> bytes:
        return self.read_struct(self._m.freeze_start, self._m.freeze_read_size)

    def write_request(self, image: P.RequestImage) -> None:
        """提交请求：写全部字段（不含 command）→ 回读核对 → 最后一次 32 位写 command。"""
        m = self._m
        for name, data in image.write_fields:
            spec = m.spec(name)
            self.write_struct(spec.offset, data)
        # 回读核对 [request_seq, request_crc+4)
        verify_start = m.offset("request_seq")
        expected = b"".join(data for name, data in image.write_fields if m.offset(name) >= verify_start)
        actual = self.read_struct(verify_start, len(expected))
        if actual != expected:
            raise TargetDisconnectedError("请求邮箱回读核对失败（写入不完全），未提交 command")
        # 最后提交：单次 32 位写 command = request_seq
        self.write_struct(image.command_offset, P.pack_u32(image.request.seq))


def read_identity(ram: RamClient) -> P.Identity:
    """读取并校验目标身份；不一致抛出 IdentityMismatchError（调用方禁止写入）。"""
    raw = ram.read_identity_raw()
    return P.validate_identity(ram.manifest, raw)


def read_last_command(ram: RamClient) -> int:
    raw = ram.read_struct(ram.manifest.request_start, 4)
    if len(raw) != 4:
        raise TargetDisconnectedError("command 字段短读")
    return P.unpack_u32(raw, 0)


def send_request(
    backend: Any,
    manifest: LayoutManifest,
    req: P.Request,
    clock: Any,
    *,
    ack_timeout: float = ACK_TIMEOUT_S,
    poll_interval: float = ACK_POLL_INTERVAL_S,
) -> P.Status:
    """提交一条请求并等待 ack_seq == request_seq，返回 ack 时读到的完整状态。

    超时抛出 AckTimeoutError（调用方必须先重查状态，不得盲目重发）。
    """
    ram = RamClient(backend, manifest)
    image = P.build_request_image(manifest, req)
    ram.write_request(image)
    deadline = clock.monotonic() + ack_timeout
    while True:
        status = ram.read_status()
        if status.ack_seq == req.seq:
            return status
        if clock.monotonic() >= deadline:
            raise AckTimeoutError(
                f"命令 {P.OPCODE_NAMES.get(req.opcode, req.opcode)} seq={req.seq} 在 {ack_timeout:.1f} s 内未确认"
                f"（ack_seq={status.ack_seq}）"
            )
        clock.sleep(poll_interval)


def read_freeze_stable(
    ram: RamClient,
    clock: Any,
    *,
    attempts: int = DESC_READ_ATTEMPTS,
    retry_sleep: float = DESC_RETRY_SLEEP_S,
) -> P.FreezeDescriptor | None:
    """一致读取冻结描述符：读发布序号（须偶数）→ 读全部字段 → 重读发布序号须相同且为偶数。"""
    m = ram.manifest
    for _ in range(attempts):
        try:
            seq1 = ram.read_freeze_publish_seq()
        except TargetDisconnectedError:
            clock.sleep(retry_sleep)
            continue
        if seq1 & 1:
            clock.sleep(retry_sleep)
            continue
        raw = ram.read_freeze_raw()
        if len(raw) != m.freeze_read_size:
            clock.sleep(retry_sleep)
            continue
        try:
            seq2 = ram.read_freeze_publish_seq()
        except TargetDisconnectedError:
            clock.sleep(retry_sleep)
            continue
        if seq2 != seq1:
            clock.sleep(retry_sleep)
            continue
        desc = P.parse_freeze(m, raw)
        if desc.publish_seq != seq1:
            clock.sleep(retry_sleep)
            continue
        return desc
    return None


def _descriptor_problem(
    manifest: LayoutManifest,
    desc: P.FreezeDescriptor,
    expected_nonce: int,
    expected_capture_id: int,
) -> str | None:
    if desc.nonce != expected_nonce or desc.capture_id != expected_capture_id:
        return (
            f"冻结描述符 nonce/录制编号不匹配（描述符 nonce=0x{desc.nonce:016x} id={desc.capture_id}，"
            f"期望 nonce=0x{expected_nonce:016x} id={expected_capture_id}）"
        )
    if desc.trigger_index != manifest.trigger_index:
        return f"f_trigger_index={desc.trigger_index}，固定应为 {manifest.trigger_index}"
    if not (manifest.post_ms_min <= desc.post_ms <= manifest.post_ms_max):
        return f"f_post_ms={desc.post_ms} 超出范围 {manifest.post_ms_min}..{manifest.post_ms_max}"
    expected_points = manifest.pre_points + desc.post_ms * P.POST_POINTS_PER_MS
    if desc.points != expected_points:
        return f"f_points={desc.points}，按 post_ms={desc.post_ms} 应为 {expected_points}"
    if desc.points > manifest.max_points:
        return f"f_points={desc.points} 超过最大点数 {manifest.max_points}"
    if not (0 <= desc.oldest_offset < desc.points):
        return f"f_oldest_offset={desc.oldest_offset} 超出逻辑环长 {desc.points}"
    if desc.sample_hz != manifest.sample_hz:
        return f"f_sample_hz={desc.sample_hz} 与采样率 {manifest.sample_hz} 不符"
    if desc.trigger_abs != desc.window_first + manifest.trigger_index:
        return (
            f"f_trigger={desc.trigger_abs} 与 f_window_first+{manifest.trigger_index}={desc.window_first + manifest.trigger_index} 不一致"
        )
    if desc.vdda_mv <= 0:
        return f"f_vdda_mv={desc.vdda_mv} 无效"
    if not (0 < desc.zero_code <= 4095):
        return f"f_zero_code={desc.zero_code} 无效"
    return None


def _same_frozen(a: P.FreezeDescriptor, b: P.FreezeDescriptor) -> bool:
    return (
        a.publish_seq == b.publish_seq
        and a.nonce == b.nonce
        and a.capture_id == b.capture_id
        and a.segment == b.segment
        and a.points == b.points
        and a.window_first == b.window_first
        and a.trigger_abs == b.trigger_abs
        and a.first_tick == b.first_tick
        and a.oldest_offset == b.oldest_offset
        and a.crc32 == b.crc32
        and a.post_ms == b.post_ms
        and a.dc_shift == b.dc_shift
        and a.rms_points == b.rms_points
        and a.min_rms == b.min_rms
        and a.noise_mult_q8 == b.noise_mult_q8
        and a.confirm_points == b.confirm_points
        and a.vdda_mv == b.vdda_mv
    )


@dataclass(frozen=True)
class WaveformReadResult:
    descriptor: P.FreezeDescriptor
    samples: np.ndarray  # 时间顺序 <u2，只读，长度 f_points
    attempts: int
    verified: bool = True


def read_ready(
    backend: Any,
    manifest: LayoutManifest,
    expected_nonce: int,
    expected_capture_id: int,
    clock: Any,
    *,
    max_attempts: int = FULL_READ_ATTEMPTS,
    ring_chunk_halfwords: int = RING_CHUNK_HALFWORDS,
    desc_attempts: int = DESC_READ_ATTEMPTS,
) -> WaveformReadResult:
    """读取 READY 窗口的完整一致流程（计划 §7.4）。

    每次完整尝试：稳定读描述符 → 校验字段 → 分块读物理环（≤512 半字/块）→ CRC32 比对
    → 重读描述符核对不变 → 按 oldest_offset 旋转。最多 max_attempts 次完整重读，
    仍失败抛出 ReadyReadError（MCU 保持 READY）。
    """
    ram = RamClient(backend, manifest)
    last_reason = "未知"
    for attempt in range(1, max_attempts + 1):
        desc = read_freeze_stable(ram, clock, attempts=desc_attempts)
        if desc is None:
            last_reason = "冻结描述符发布序号持续变化（撕裂读）"
            continue
        problem = _descriptor_problem(manifest, desc, expected_nonce, expected_capture_id)
        if problem is not None:
            last_reason = problem
            continue
        n = desc.points
        raw = bytearray()
        idx = 0
        remaining = n
        short = False
        while remaining > 0:
            chunk = min(ring_chunk_halfwords, remaining)
            wanted = chunk * 2
            data = ram.read_ring(idx * 2, wanted)
            if len(data) != wanted:
                last_reason = f"录制环短读（地址偏移 {idx * 2}：期望 {wanted} 字节，实际 {len(data)} 字节）"
                short = True
                break
            raw += data
            idx += chunk
            remaining -= chunk
        if short:
            continue
        crc = P.physical_waveform_crc(bytes(raw), n)
        if crc != desc.crc32:
            last_reason = f"波形 CRC 不符（MCU 0x{desc.crc32:08X}，主机 0x{crc:08X}）"
            continue
        desc2 = read_freeze_stable(ram, clock, attempts=desc_attempts)
        if desc2 is None:
            last_reason = "重读冻结描述符不稳定"
            continue
        if not _same_frozen(desc, desc2):
            last_reason = "重读冻结描述符与首次读取不一致"
            continue
        physical = np.frombuffer(bytes(raw), dtype="<u2")
        ordered = P.rotate_physical_to_ordered(physical, desc.oldest_offset)
        ordered = np.ascontiguousarray(ordered, dtype="<u2")
        if int(ordered.size) > 0 and int(ordered.max()) > 4095:
            last_reason = f"ADC 码值超出 12 位范围（最大值 {int(ordered.max())}）"
            continue
        ordered.flags.writeable = False
        return WaveformReadResult(descriptor=desc, samples=ordered, attempts=attempt, verified=True)
    raise ReadyReadError(
        f"READY 窗口读取校验失败（已完整重试 {max_attempts} 次）：{last_reason}",
        attempts=max_attempts,
        reason=last_reason,
    )
