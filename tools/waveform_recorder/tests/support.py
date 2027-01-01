"""离屏测试支撑：合成布局清单、假 J-Link 固件后端、假时钟、故障注入文件操作。"""
from __future__ import annotations

import json
import struct
import zlib
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any

import numpy as np

import sys

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from recorder import protocol as P  # noqa: E402
from recorder.archive import FsOps  # noqa: E402
from recorder.errors import BackendError, StorageUnavailableError, TargetDisconnectedError  # noqa: E402
from recorder.layout import LayoutManifest, validate_manifest_dict  # noqa: E402

SRAM_START = 0x20000000
SRAM_END = 0x2000C000
STRUCT_ADDR = 0x20008000
RING_ADDR = 0x20003000
RING_CAP = 6500


def manifest_dict(*, struct_addr=STRUCT_ADDR, ring_addr=RING_ADDR, version="0.6.0-test",
                  build="Jan  1 2027 00:00:00", elf_sha="ab" * 32) -> dict:
    fields = []
    offset = 0
    for name, width, access in P.SHARED_FIELD_SPECS:
        fields.append({"name": name, "offset": offset, "width": width, "access": access})
        offset += width
    struct_size = offset
    by_name = {f["name"]: f for f in fields}
    enums = {
        "access": {"identity": 1, "request": 2, "status": 3, "freeze": 4},
        "state": {k: v for k, v in P.STATE_NAMES.items()},
        "reason": {k: v for k, v in P.REASON_NAMES.items()},
        "result": {k: v for k, v in P.RESULT_NAMES.items()},
        "opcode": {k: v for k, v in P.OPCODE_NAMES.items()},
        "cancel_scope": {"WAITING": 0, "POST": 1},
        "qualification": {name: bit for name, bit in P.QUALIFICATION_BITS} | {"REQUIRED": P.QUALIFICATION_REQUIRED},
    }
    # 注意：P.STATE_NAMES 是 int->str，这里需要 str->int
    enums["state"] = {v: k for k, v in P.STATE_NAMES.items()}
    enums["reason"] = {v: k for k, v in P.REASON_NAMES.items()}
    enums["result"] = {v: k for k, v in P.RESULT_NAMES.items()}
    enums["opcode"] = {v: k for k, v in P.OPCODE_NAMES.items()}
    return {
        "schema": 1,
        "generator": "tests/support.py",
        "build_id": f"{version}-{elf_sha[:12]}",
        "firmware": {"version": version, "build": build, "elf_sha256": elf_sha},
        "layout": {"magic": P.LAYOUT_MAGIC, "version": P.LAYOUT_VERSION, "header_bytes": P.LAYOUT_HEADER_BYTES},
        "protocol": {"magic": P.PROTOCOL_MAGIC, "abi": P.PROTOCOL_ABI, "shared_max_bytes": P.SHARED_MAX_BYTES},
        "struct": {"symbol": "s_recorder", "address": struct_addr, "address_hex": f"0x{struct_addr:08X}", "size": struct_size},
        "ring": {"symbol": "g_waveform_ring", "address": ring_addr, "address_hex": f"0x{ring_addr:08X}",
                 "capacity": RING_CAP, "element_bytes": 2, "bytes": RING_CAP * 2},
        "sram1": {"start": SRAM_START, "end": SRAM_END, "reserved_end": ring_addr + RING_CAP * 2, "free_bytes": 4096},
        "memory_budget": {"limit_bytes": 14000, "used_bytes": 13600, "items": []},
        "fields": fields,
        "request_crc": {"start": by_name["request_seq"]["offset"], "end": by_name["request_crc"]["offset"],
                        "crc_field_offset": by_name["request_crc"]["offset"]},
        "waveform": {
            "sample_hz": 100000, "pre_points": 500, "post_ms_min": 5, "post_ms_max": 60,
            "max_points": 6500, "trigger_index": 500, "warmup_points": 10000, "max_rms_points": 16,
            "default_config": dict(P.DEFAULT_TRIGGER_CONFIG),
            "limits": {"post_ms": [5, 60], "dc_shift": [8, 16], "rms_points": [4, 8, 16],
                       "min_rms": [1, 2048], "noise_mult_q8": [256, 4096], "confirm_points": [1, 16]},
        },
        "enums": enums,
    }


def make_manifest(**kwargs) -> LayoutManifest:
    return validate_manifest_dict(manifest_dict(**kwargs), path="<synthetic>", sha256="0" * 64)


def write_manifest_file(path: Path, **kwargs) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(manifest_dict(**kwargs), ensure_ascii=False, indent=2), encoding="utf-8")
    return path


class FakeClock:
    def __init__(self):
        self.base = datetime(2027, 1, 1, 12, 0, 0, tzinfo=timezone.utc)
        self.mono = 0.0

    def utc_now(self) -> datetime:
        return self.base + timedelta(seconds=self.mono)

    def utc_now_str(self) -> str:
        from recorder.clock import format_utc_iso

        return format_utc_iso(self.utc_now())

    def monotonic(self) -> float:
        return self.mono

    def sleep(self, seconds: float) -> None:
        self.mono += max(0.0, seconds)

    def advance(self, seconds: float) -> None:
        self.mono += seconds


class FaultyFsOps(FsOps):
    """可注入故障的文件操作：fail_writes / fail_replace / lost_rename_response 等。"""

    def __init__(self):
        self.fail_new_writes = 0        # 接下来 N 次写新文件抛 OSError(ENOSPC)
        self.fail_rename = 0            # 接下来 N 次不覆盖重命名抛 PermissionError
        self.lost_rename_after = 0      # 接下来 N 次"重命名已成功但响应丢失"
        self.fail_replace = 0
        self.fail_reads = 0

    def write_new_sync(self, path: Path, data: bytes) -> None:
        if self.fail_new_writes > 0:
            self.fail_new_writes -= 1
            raise StorageUnavailableError("无法写入：No space left on device (simulated)")
        super().write_new_sync(path, data)

    def rename_noclobber(self, src: Path, dst: Path) -> None:
        if self.fail_rename > 0:
            self.fail_rename -= 1
            raise StorageUnavailableError("无法提交：read-only directory (simulated)")
        super().rename_noclobber(src, dst)
        if self.lost_rename_after > 0:
            self.lost_rename_after -= 1
            raise StorageUnavailableError("connection reset after rename (simulated)")

    def replace(self, src: Path, dst: Path) -> None:
        if self.fail_replace > 0:
            self.fail_replace -= 1
            raise StorageUnavailableError("connection reset during replace (simulated)")
        super().replace(src, dst)

    def read_bytes(self, path: Path) -> bytes:
        if self.fail_reads > 0:
            self.fail_reads -= 1
            raise StorageUnavailableError("network read failed (simulated)")
        return super().read_bytes(path)


class FakeBackend:
    """按布局清单模拟 s_recorder/录制环 RAM 与固件命令语义（用于无板测试）。"""

    def __init__(self, manifest: LayoutManifest, *, mcu_uid="112233445566778899aabbcc",
                  firmware_version=None, firmware_build=None):
        self.m = manifest
        self.dll_version = "fake-1.0"
        self.probe_serial = "FAKE0001"
        self.mem = bytearray(SRAM_END - SRAM_START)
        self.opened = False
        self.closed = False
        self.unplugged = False
        self.requests: list[dict] = []
        self.writes: list[tuple[int, int]] = []
        self.reads: list[tuple[int, int]] = []
        self._hooks = []
        # 故障注入
        self.tear_publish_seq = 0
        self.short_reads = 0
        self.corrupt_ring_attempts = 0
        self.fail_next_write = 0
        # 可选烧录模拟
        self.flashed: list[bytes] = []
        self.flash_fail = False
        self.flash_progress_calls = 0
        # 固件状态
        self.qualification = P.QUALIFICATION_REQUIRED
        self.heartbeat = 100
        self.state = P.STATE_IDLE
        self.reason = P.REASON_NONE
        self.ack_seq = 0
        self.result = P.RESULT_OK
        self.current_nonce = 0
        self.current_capture_id = 0
        self.capture_counter = 0
        self.progress_warmup = 0
        self.progress_post = 0
        self.sample_count = 0
        self.active_config: P.TriggerConfig | None = None
        self.last_seq = 0
        self.last_digest = 0
        self.last_result = 0
        self.freeze_publish_seq = 0
        self.freeze: dict | None = None
        self.last_ordered: np.ndarray | None = None
        self.mcu_uid_hex = mcu_uid
        self.identity = {
            "magic": P.PROTOCOL_MAGIC, "abi": P.PROTOCOL_ABI, "struct_size": self.m.struct_size,
            "ring_capacity": self.m.ring_capacity, "ring_address": self.m.ring_address,
            "firmware_version": firmware_version if firmware_version is not None else self.m.firmware_version,
            "firmware_build": firmware_build if firmware_build is not None else self.m.firmware_build,
            "mcu_uid": mcu_uid,
        }
        self._init_ram()

    # -- 内存基础 ------------------------------------------------------------
    def _off(self, mem_addr: int) -> int:
        return mem_addr - SRAM_START

    def _struct_off(self, name: str) -> int:
        return self._off(self.m.struct_address + self.m.offset(name))

    def _put_u32(self, mem_addr: int, value: int) -> None:
        struct.pack_into("<I", self.mem, self._off(mem_addr), value & 0xFFFFFFFF)

    def _get_u32(self, mem_addr: int) -> int:
        return struct.unpack_from("<I", self.mem, self._off(mem_addr))[0]

    def _put_bytes(self, mem_addr: int, data: bytes) -> None:
        self.mem[self._off(mem_addr): self._off(mem_addr) + len(data)] = data

    def _get_bytes(self, mem_addr: int, length: int) -> bytes:
        start = self._off(mem_addr)
        return bytes(self.mem[start:start + length])

    def _cstr(self, name: str, text: str) -> None:
        width = self.m.width(name)
        raw = text.encode("ascii", "replace")[: width - 1]
        self._put_bytes(self.m.struct_address + self.m.offset(name), raw.ljust(width, b"\x00"))

    def _init_ram(self) -> None:
        for name in ("magic", "abi", "struct_size", "ring_capacity", "ring_address"):
            self._put_u32(self.m.struct_address + self.m.offset(name), int(self.identity[name]))
        self._cstr("firmware_version", self.identity["firmware_version"])
        self._cstr("firmware_build", self.identity["firmware_build"])
        uid = bytes.fromhex(self.identity["mcu_uid"])
        self._put_bytes(self.m.struct_address + self.m.offset("mcu_uid"), uid.ljust(12, b"\x00"))
        self._sync_status()

    def _sync_status(self) -> None:
        b = self.m.struct_address
        self._put_u32(b + self.m.offset("ack_seq"), self.ack_seq)
        self._put_u32(b + self.m.offset("result"), self.result)
        self._put_u32(b + self.m.offset("state"), self.state)
        self._put_u32(b + self.m.offset("reason"), self.reason)
        self._put_u32(b + self.m.offset("heartbeat"), self.heartbeat)
        self._put_u32(b + self.m.offset("current_nonce_lo"), self.current_nonce & 0xFFFFFFFF)
        self._put_u32(b + self.m.offset("current_nonce_hi"), self.current_nonce >> 32)
        self._put_u32(b + self.m.offset("current_capture_id"), self.current_capture_id)
        self._put_u32(b + self.m.offset("progress_warmup"), self.progress_warmup)
        self._put_u32(b + self.m.offset("progress_post"), self.progress_post)
        self._put_u32(b + self.m.offset("qualification"), self.qualification)
        self._put_u32(b + self.m.offset("sample_count"), self.sample_count)
        self._put_u32(b + self.m.offset("freeze_publish_seq"), self.freeze_publish_seq)

    # -- 后端接口 ------------------------------------------------------------
    def open(self) -> None:
        if self.unplugged:
            raise BackendError("fake probe unplugged")
        self.opened = True
        self.closed = False

    def close(self) -> None:
        self.closed = True

    def read_memory(self, address: int, length: int) -> bytes:
        if self.unplugged:
            raise TargetDisconnectedError("fake probe unplugged (read)")
        self.reads.append((address, length))
        if self.short_reads > 0 and length > 1:
            self.short_reads -= 1
            data = self._get_bytes(address, length)
            return data[: max(1, length // 2)]
        # 发布序号撕裂读：返回奇数一次
        fs = self.m.struct_address + self.m.offset("freeze_publish_seq")
        if self.tear_publish_seq > 0 and address == fs and length == 4:
            self.tear_publish_seq -= 1
            return struct.pack("<I", self.freeze_publish_seq + 1)
        data = self._get_bytes(address, length)
        ring_addr = self.m.ring_address
        if self.corrupt_ring_attempts > 0 and address == ring_addr and length > 1:
            self.corrupt_ring_attempts -= 1
            data = bytes([data[0] ^ 0xFF]) + data[1:]
        return data

    def flash_app(self, app_image: bytes, progress=None) -> None:
        """模拟可选烧录：记录镜像；flash_fail=True 时模拟失败。"""
        if self.unplugged:
            raise TargetDisconnectedError("fake probe unplugged (flash)")
        if len(app_image) != 114688:
            raise BackendError(f"fake flash bad length {len(app_image)}")
        if self.flash_fail:
            raise BackendError("模拟烧录失败（写保护）")
        if progress is not None:
            progress("Erase", 10)
            progress("Flash", 60)
            progress("Verify", 100)
            self.flash_progress_calls += 3
        self.flashed.append(bytes(app_image))
        self.reset()

    def write_memory(self, address: int, data: bytes) -> None:
        if self.unplugged:
            raise TargetDisconnectedError("fake probe unplugged (write)")
        if self.fail_next_write > 0:
            self.fail_next_write -= 1
            raise TargetDisconnectedError("fake write failure")
        self.writes.append((address, len(data)))
        cmd_addr = self.m.struct_address + self.m.offset("command")
        self._put_bytes(address, data)
        if address == cmd_addr and len(data) == 4:
            seq = struct.unpack("<I", data)[0]
            self._process_command(seq)

    # -- 固件语义模拟 ---------------------------------------------------------
    def _request_crc(self) -> int:
        start = self.m.struct_address + self.m.request_crc_start
        end = self.m.struct_address + self.m.request_crc_end
        return zlib.crc32(self._get_bytes(start, end - start)) & 0xFFFFFFFF

    def _req_u32(self, name: str) -> int:
        return self._get_u32(self.m.struct_address + self.m.offset(name))

    def _process_command(self, seq: int) -> None:
        request_seq = self._req_u32("request_seq")
        stored_crc = self._req_u32("request_crc")
        if seq == 0 or request_seq != seq or stored_crc != self._request_crc():
            return  # 部分请求或 CRC 不符：不执行，等待主机完整提交
        digest = stored_crc
        self.requests.append({
            "seq": seq, "opcode": self._req_u32("opcode"), "nonce": (self._req_u32("nonce_hi") << 32) | self._req_u32("nonce_lo"),
            "capture_id": self._req_u32("capture_id"), "scope": self._req_u32("cancel_scope"),
            "post_ms": self._req_u32("post_ms"), "dc_shift": self._req_u32("dc_shift"),
            "rms_points": self._req_u32("rms_points"), "min_rms": self._req_u32("min_rms"),
            "noise_mult_q8": self._req_u32("noise_mult_q8"), "confirm_points": self._req_u32("confirm_points"),
        })
        if seq == self.last_seq:
            if digest == self.last_digest:
                self.result = self.last_result
            else:
                self.result = P.RESULT_CONFLICT
            self.ack_seq = seq
            self._sync_status()
            return
        res_start = self.m.struct_address + self.m.offset("request_reserved")
        reserved = self._get_bytes(res_start, self.m.width("request_reserved"))
        if any(reserved):
            result = P.RESULT_INVALID
        else:
            result = self._execute(self.requests[-1])
        self.last_seq, self.last_digest, self.last_result = seq, digest, result
        self.result = result
        self.ack_seq = seq
        self._sync_status()

    def _execute(self, req: dict) -> int:
        op = req["opcode"]
        if op == P.OP_ARM:
            if self.state != P.STATE_IDLE:
                return P.RESULT_BUSY
            cfg = P.TriggerConfig(post_ms=req["post_ms"], dc_shift=req["dc_shift"], rms_points=req["rms_points"],
                                  min_rms=req["min_rms"], noise_mult_q8=req["noise_mult_q8"],
                                  confirm_points=req["confirm_points"])
            try:
                P.validate_trigger_config_against_limits(cfg, self.m.limits)
            except ValueError:
                return P.RESULT_INVALID
            if req["nonce"] == 0:
                return P.RESULT_INVALID
            if (self.qualification & P.QUALIFICATION_REQUIRED) != P.QUALIFICATION_REQUIRED:
                return P.RESULT_NOT_READY
            self.capture_counter += 1
            self.active_config = cfg
            self.current_nonce = req["nonce"]
            self.current_capture_id = self.capture_counter
            self.state = P.STATE_WARMUP
            self.reason = P.REASON_NONE
            self.progress_warmup = 0
            self.progress_post = 0
            self.sample_count = 0
            self._sync_status()
            return P.RESULT_OK
        if op == P.OP_CANCEL:
            if req["scope"] not in (0, 1):
                return P.RESULT_INVALID
            if self.current_capture_id == 0 or req["nonce"] != self.current_nonce or \
                    req["capture_id"] != self.current_capture_id:
                return P.RESULT_EXPIRED
            if self.state in (P.STATE_WARMUP, P.STATE_ARMED):
                self.state, self.reason = P.STATE_ABORTED, P.REASON_CANCELLED
                self._sync_status()
                return P.RESULT_OK
            if self.state == P.STATE_POST:
                if req["scope"] == 1:
                    self.state, self.reason = P.STATE_ABORTED, P.REASON_CANCELLED
                    self._sync_status()
                    return P.RESULT_OK
                return P.RESULT_BUSY
            if self.state in (P.STATE_FINALIZING, P.STATE_READY, P.STATE_ABORTED):
                return P.RESULT_CONFLICT
            return P.RESULT_EXPIRED
        if op == P.OP_RELEASE:
            if self.current_capture_id == 0 or req["nonce"] != self.current_nonce or \
                    req["capture_id"] != self.current_capture_id:
                return P.RESULT_EXPIRED
            if self.state in (P.STATE_READY, P.STATE_ABORTED):
                self.state = P.STATE_IDLE
                self.reason = P.REASON_NONE
                self.current_nonce = 0
                self.current_capture_id = 0
                self.progress_warmup = 0
                self.progress_post = 0
                self.sample_count = 0
                self._sync_status()
                return P.RESULT_OK
            if self.state == P.STATE_IDLE:
                return P.RESULT_EXPIRED
            return P.RESULT_CONFLICT
        return P.RESULT_INVALID

    # -- 测试驱动固件行为 ------------------------------------------------------
    def tick(self, ms: int = 1) -> None:
        self.heartbeat += ms
        self._sync_status()

    def set_qualification(self, mask: int) -> None:
        self.qualification = mask & 0xFFFFFFFF
        self._sync_status()

    def advance(self, state: int, *, warmup=None, post=None, sample_count=None) -> None:
        self.state = state
        if warmup is not None:
            self.progress_warmup = warmup
        if post is not None:
            self.progress_post = post
        if sample_count is not None:
            self.sample_count = sample_count
        self._sync_status()

    def abort(self, reason: int, sample_count: int | None = None) -> None:
        self.state = P.STATE_ABORTED
        self.reason = reason
        if sample_count is not None:
            self.sample_count = sample_count
        self._sync_status()

    def complete_ready(self, ordered: np.ndarray | None = None, *, window_first: int = 1000,
                       first_tick: int = 90000, vdda_mv: int = 3300, reference_mv: int = 1650) -> np.ndarray:
        """生成时间顺序波形（默认基值2048+触发处30点+200阶跃）并写入环与冻结描述符。"""
        cfg = self.active_config or P.TriggerConfig()
        post_points = cfg.post_ms * P.POST_POINTS_PER_MS
        n = P.PRE_POINTS + post_points
        if ordered is None:
            arr = np.full(n, 2048, dtype="<u2")
            arr[500:530] = 2248
            ordered = arr
        else:
            ordered = np.ascontiguousarray(np.asarray(ordered, dtype="<u2"))
            assert ordered.size == n
        oldest = window_first % n
        physical = np.roll(ordered, oldest).astype("<u2")
        ring_bytes = physical.tobytes()
        self._put_bytes(self.m.ring_address, ring_bytes)
        # 未用部分清零
        self._put_bytes(self.m.ring_address + n * 2, bytes(RING_CAP * 2 - n * 2))
        crc = zlib.crc32(ring_bytes) & 0xFFFFFFFF
        self.freeze = {
            "f_nonce_lo": self.current_nonce & 0xFFFFFFFF, "f_nonce_hi": self.current_nonce >> 32,
            "f_capture_id": self.current_capture_id, "f_segment": 7,
            "f_window_first_lo": window_first & 0xFFFFFFFF, "f_window_first_hi": window_first >> 32,
            "f_trigger_lo": (window_first + P.PRE_POINTS) & 0xFFFFFFFF,
            "f_trigger_hi": (window_first + P.PRE_POINTS) >> 32,
            "f_first_tick_lo": first_tick & 0xFFFFFFFF, "f_first_tick_hi": first_tick >> 32,
            "f_points": n, "f_oldest_offset": oldest, "f_trigger_index": P.PRE_POINTS, "f_crc32": crc,
            "f_vdda_mv": vdda_mv, "f_reference_mv": reference_mv,
            "f_config_generation": 3, "f_power_generation": 4, "f_adc_generation": 5,
            "f_sample_hz": 100000, "f_channel": 5, "f_differential": 1, "f_zero_code": 2048,
            "f_resolution_bits": 12, "f_oversampling_ratio": 4, "f_oversampling_shift": 2,
            "f_sample_cycles_x10": 125,
            "f_post_ms": cfg.post_ms, "f_dc_shift": cfg.dc_shift, "f_rms_points": cfg.rms_points,
            "f_min_rms": cfg.min_rms, "f_noise_mult_q8": cfg.noise_mult_q8,
            "f_confirm_points": cfg.confirm_points,
            "f_dc_q16": 2048 << 16, "f_noise_rms_q8": 0, "f_threshold_q8": 16 << 8,
            "f_min_code": int(ordered.min()), "f_max_code": int(ordered.max()),
            "f_overruns": 0, "f_dma_errors": 0, "f_clock_errors": 0, "f_read_dropped": 0,
            "f_read_overwritten": 0,
        }
        self.freeze_publish_seq = (self.freeze_publish_seq // 2 + 1) * 2
        b = self.m.struct_address
        self._put_bytes(b + self.m.offset("freeze_publish_seq"), struct.pack("<I", self.freeze_publish_seq - 1))
        for name, value in self.freeze.items():
            self._put_u32(b + self.m.offset(name), value)
        self._put_u32(b + self.m.offset("freeze_publish_seq"), self.freeze_publish_seq)
        self.state = P.STATE_READY
        self.progress_warmup = self.m.warmup_points
        self.progress_post = post_points
        self.sample_count = (self.progress_warmup + 16) + P.PRE_POINTS + post_points
        self._sync_status()
        self.last_ordered = ordered
        return ordered

    def reset(self) -> None:
        """模拟目标复位/掉电：RAM 内容清零、固件变量复位（绑定 RAM 仍在）。"""
        self.mem = bytearray(SRAM_END - SRAM_START)
        self.state = P.STATE_IDLE
        self.reason = P.REASON_NONE
        self.ack_seq = 0
        self.result = P.RESULT_OK
        self.current_nonce = 0
        self.current_capture_id = 0
        self.capture_counter = 0
        self.progress_warmup = 0
        self.progress_post = 0
        self.sample_count = 0
        self.last_seq = 0
        self.last_digest = 0
        self.last_result = 0
        self.freeze_publish_seq = 0
        self.freeze = None
        self.active_config = None
        self.heartbeat = 1
        self.qualification = P.QUALIFICATION_REQUIRED
        self._init_ram()
