"""布局清单 recorder_layout.json 的加载与自检（计划 §7.1）。

连接前必须先自检清单：字段不得越界/重叠、struct 与 ring 必须位于 SRAM1 范围内且互不重叠、
request_crc 区间必须与请求字段一致、固定波形参数必须匹配。任何失败都拒绝连接写命令。
"""

from __future__ import annotations

import hashlib
import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping

from . import protocol as P
from .errors import LayoutError

_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")

_EXPECTED_ENUMS: dict[str, dict[str, int]] = {
    "access": {"identity": 1, "request": 2, "status": 3, "freeze": 4},
    "state": {
        "IDLE": P.STATE_IDLE,
        "WARMUP": P.STATE_WARMUP,
        "ARMED": P.STATE_ARMED,
        "POST": P.STATE_POST,
        "FINALIZING": P.STATE_FINALIZING,
        "READY": P.STATE_READY,
        "ABORTED": P.STATE_ABORTED,
    },
    "reason": {
        "NONE": P.REASON_NONE,
        "CANCELLED": P.REASON_CANCELLED,
        "SEQUENCE": P.REASON_SEQUENCE,
        "SEGMENT": P.REASON_SEGMENT,
        "STREAM_ERROR": P.REASON_STREAM_ERROR,
        "GENERATION": P.REASON_GENERATION,
        "QUALIFICATION": P.REASON_QUALIFICATION,
        "INTERNAL": P.REASON_INTERNAL,
    },
    "result": {
        "OK": P.RESULT_OK,
        "BUSY": P.RESULT_BUSY,
        "INVALID": P.RESULT_INVALID,
        "NOT_READY": P.RESULT_NOT_READY,
        "EXPIRED": P.RESULT_EXPIRED,
        "FULL": P.RESULT_FULL,
        "CONFLICT": P.RESULT_CONFLICT,
        "ERROR": P.RESULT_ERROR,
    },
    "opcode": {"ARM": P.OP_ARM, "CANCEL": P.OP_CANCEL, "RELEASE": P.OP_RELEASE},
    "cancel_scope": {"WAITING": P.CANCEL_WAITING, "POST": P.CANCEL_POST},
    "qualification": {**{name: bit for name, bit in P.QUALIFICATION_BITS}, "REQUIRED": P.QUALIFICATION_REQUIRED},
}


@dataclass(frozen=True)
class FieldSpec:
    name: str
    offset: int
    width: int
    access: str  # identity | request | status | freeze


@dataclass(frozen=True)
class LayoutManifest:
    path: str
    sha256: str
    build_id: str
    firmware_version: str
    firmware_build: str
    elf_sha256: str
    protocol_magic: int
    protocol_abi: int
    shared_max_bytes: int
    struct_symbol: str
    struct_address: int
    struct_size: int
    ring_symbol: str
    ring_address: int
    ring_capacity: int
    ring_element_bytes: int
    ring_bytes: int
    sram_start: int
    sram_end: int
    fields: tuple[FieldSpec, ...]
    request_crc_start: int
    request_crc_end: int
    request_crc_field_offset: int
    sample_hz: int
    pre_points: int
    trigger_index: int
    post_ms_min: int
    post_ms_max: int
    max_points: int
    warmup_points: int
    max_rms_points: int
    default_config: Mapping[str, int]
    limits: Mapping[str, Any]
    enums: Mapping[str, Any]
    raw: Mapping[str, Any]

    # -- 字段访问 -----------------------------------------------------------
    @property
    def field_map(self) -> dict[str, FieldSpec]:
        return {f.name: f for f in self.fields}

    def spec(self, name: str) -> FieldSpec:
        for f in self.fields:
            if f.name == name:
                return f
        raise KeyError(name)

    def offset(self, name: str) -> int:
        return self.spec(name).offset

    def width(self, name: str) -> int:
        return self.spec(name).width

    def fields_in_order(self, access: str | None = None) -> list[FieldSpec]:
        items = sorted(self.fields, key=lambda f: f.offset)
        if access is not None:
            items = [f for f in items if f.access == access]
        return items

    # -- 区域边界（相对 s_recorder 起始） -----------------------------------
    @property
    def identity_span(self) -> int:
        """身份区长度 = command 偏移（[0, command)）。"""
        return self.offset("command")

    @property
    def request_start(self) -> int:
        return self.offset("command")

    @property
    def request_end(self) -> int:
        return self.offset("ack_seq")

    @property
    def status_start(self) -> int:
        return self.offset("ack_seq")

    @property
    def status_end(self) -> int:
        return self.offset("freeze_publish_seq")

    @property
    def freeze_start(self) -> int:
        return self.offset("freeze_publish_seq")

    @property
    def freeze_end(self) -> int:
        return self.struct_size

    @property
    def status_read_size(self) -> int:
        return self.status_end - self.status_start

    @property
    def freeze_read_size(self) -> int:
        return self.freeze_end - self.freeze_start

    @property
    def struct_end(self) -> int:
        return self.struct_address + self.struct_size

    @property
    def ring_end(self) -> int:
        return self.ring_address + self.ring_bytes

    @property
    def max_post_points(self) -> int:
        return self.post_ms_max * P.POST_POINTS_PER_MS

    def trigger_config_from_defaults(self) -> P.TriggerConfig:
        return P.TriggerConfig.from_dict(dict(self.default_config))

    def whitelist_read_ranges(self) -> tuple[tuple[int, int], ...]:
        """允许读取的绝对地址区间（半开区间）。"""
        base = self.struct_address
        return (
            (base, base + self.identity_span),
            (base + self.request_start, base + self.request_end),
            (base + self.status_start, base + self.status_end),
            (base + self.freeze_start, base + self.freeze_end),
            (self.ring_address, self.ring_end),
        )

    def whitelist_write_ranges(self) -> tuple[tuple[int, int], ...]:
        """允许写入的绝对地址区间：仅请求邮箱组。"""
        base = self.struct_address
        return ((base + self.request_start, base + self.request_end),)


def _require(cond: bool, message: str) -> None:
    if not cond:
        raise LayoutError(message)


def _as_int(value: Any, what: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise LayoutError(f"{what} 必须是整数，实际为 {value!r}")
    return value


def _as_dict(value: Any, what: str) -> dict:
    if not isinstance(value, dict):
        raise LayoutError(f"{what} 必须是对象")
    return value


def _normalize_access(value: Any, what: str) -> str:
    if isinstance(value, str):
        if value in P.ACCESS_NAMES.values():
            return value
        raise LayoutError(f"{what} access={value!r} 无效")
    code = _as_int(value, f"{what} access")
    if code not in P.ACCESS_NAMES:
        raise LayoutError(f"{what} access={code} 无效")
    return P.ACCESS_NAMES[code]


def validate_manifest_dict(data: Any, *, path: str, sha256: str) -> LayoutManifest:
    """校验清单字典并构建 LayoutManifest；任何不一致抛出 LayoutError。"""
    root = _as_dict(data, "清单顶层")
    _require(root.get("schema") == 1, f"布局清单 schema 必须为 1，实际 {root.get('schema')!r}")

    layout = _as_dict(root.get("layout"), "layout")
    _require(
        layout.get("magic") == P.LAYOUT_MAGIC,
        f"layout.magic 必须为 0x{P.LAYOUT_MAGIC:08X}，实际 {layout.get('magic')!r}",
    )
    _require(
        layout.get("version") == P.LAYOUT_VERSION,
        f"layout.version 必须为 {P.LAYOUT_VERSION}，实际 {layout.get('version')!r}",
    )
    _require(
        layout.get("header_bytes") == P.LAYOUT_HEADER_BYTES,
        f"layout.header_bytes 必须为 {P.LAYOUT_HEADER_BYTES}，实际 {layout.get('header_bytes')!r}",
    )

    protocol = _as_dict(root.get("protocol"), "protocol")
    _require(
        protocol.get("magic") == P.PROTOCOL_MAGIC,
        f"protocol.magic 必须为 0x{P.PROTOCOL_MAGIC:08X}（WCR1），实际 {protocol.get('magic')!r}",
    )
    _require(
        protocol.get("abi") == P.PROTOCOL_ABI,
        f"protocol.abi 必须为 {P.PROTOCOL_ABI}，实际 {protocol.get('abi')!r}",
    )
    shared_max = _as_int(protocol.get("shared_max_bytes"), "protocol.shared_max_bytes")
    _require(0 < shared_max <= P.SHARED_MAX_BYTES, f"protocol.shared_max_bytes={shared_max} 超过上限 {P.SHARED_MAX_BYTES}")

    firmware = _as_dict(root.get("firmware"), "firmware")
    fw_version = firmware.get("version")
    fw_build = firmware.get("build")
    fw_sha = firmware.get("elf_sha256", "")
    _require(isinstance(fw_version, str) and fw_version != "", "firmware.version 必须是非空字符串")
    _require(isinstance(fw_build, str) and fw_build != "", "firmware.build 必须是非空字符串")
    _require(isinstance(fw_sha, str), "firmware.elf_sha256 必须是字符串")
    build_id = root.get("build_id")
    _require(isinstance(build_id, str) and build_id != "", "build_id 必须是非空字符串")

    struct = _as_dict(root.get("struct"), "struct")
    struct_address = _as_int(struct.get("address"), "struct.address")
    struct_size = _as_int(struct.get("size"), "struct.size")
    _require(struct_size > 0, "struct.size 必须大于 0")
    if "struct_size" in layout:
        _require(
            layout.get("struct_size") == struct_size,
            f"layout.struct_size={layout.get('struct_size')!r} 与 struct.size={struct_size} 不一致",
        )
    _require(
        struct_size <= shared_max,
        f"struct.size={struct_size} 超过 protocol.shared_max_bytes={shared_max}",
    )

    ring = _as_dict(root.get("ring"), "ring")
    ring_address = _as_int(ring.get("address"), "ring.address")
    ring_capacity = _as_int(ring.get("capacity"), "ring.capacity")
    ring_element = _as_int(ring.get("element_bytes"), "ring.element_bytes")
    ring_bytes = _as_int(ring.get("bytes"), "ring.bytes")
    _require(ring_capacity > 0, "ring.capacity 必须大于 0")
    _require(ring_capacity <= 1_000_000, "ring.capacity 过大")
    _require(ring_element == 2, f"ring.element_bytes 必须为 2，实际 {ring_element}")
    _require(
        ring_bytes == ring_capacity * ring_element,
        f"ring.bytes={ring_bytes} 与 capacity*element_bytes={ring_capacity * ring_element} 不一致",
    )

    sram1 = _as_dict(root.get("sram1"), "sram1")
    sram_start = _as_int(sram1.get("start"), "sram1.start")
    sram_end = _as_int(sram1.get("end"), "sram1.end")
    _require(sram_start < sram_end, "sram1.start 必须小于 sram1.end")
    _require(
        sram_start >= P.CHIP_SRAM_START and sram_end <= P.CHIP_SRAM_END,
        f"芯片不匹配：sram1 区域 [0x{sram_start:08X}, 0x{sram_end:08X}) 超出 STM32L432KB 的 64 KiB SRAM 窗口 "
        f"[0x{P.CHIP_SRAM_START:08X}, 0x{P.CHIP_SRAM_END:08X})",
    )

    struct_lo, struct_hi = struct_address, struct_address + struct_size
    ring_lo, ring_hi = ring_address, ring_address + ring_bytes
    _require(
        struct_address >= sram_start and struct_hi <= sram_end,
        f"s_recorder 区域 [0x{struct_lo:08X}, 0x{struct_hi:08X}) 不在 SRAM1 范围 "
        f"[0x{sram_start:08X}, 0x{sram_end:08X}) 内",
    )
    _require(
        ring_address >= sram_start and ring_hi <= sram_end,
        f"录制环区域 [0x{ring_lo:08X}, 0x{ring_hi:08X}) 不在 SRAM1 范围 "
        f"[0x{sram_start:08X}, 0x{sram_end:08X}) 内",
    )
    _require(
        struct_hi <= ring_lo or ring_hi <= struct_lo,
        f"s_recorder [0x{struct_lo:08X}, 0x{struct_hi:08X}) 与录制环 [0x{ring_lo:08X}, 0x{ring_hi:08X}) 重叠",
    )

    waveform = _as_dict(root.get("waveform"), "waveform")
    sample_hz = _as_int(waveform.get("sample_hz"), "waveform.sample_hz")
    _require(sample_hz == P.SAMPLE_HZ, f"waveform.sample_hz={sample_hz} 与固定采样率 {P.SAMPLE_HZ} 不符")
    pre_points = _as_int(waveform.get("pre_points"), "waveform.pre_points")
    _require(pre_points == P.PRE_POINTS, f"waveform.pre_points={pre_points} 与固定前窗 {P.PRE_POINTS} 不符")
    trigger_index = _as_int(waveform.get("trigger_index"), "waveform.trigger_index")
    _require(
        trigger_index == P.TRIGGER_INDEX,
        f"waveform.trigger_index={trigger_index} 与固定触发索引 {P.TRIGGER_INDEX} 不符",
    )
    post_ms_min = _as_int(waveform.get("post_ms_min"), "waveform.post_ms_min")
    post_ms_max = _as_int(waveform.get("post_ms_max"), "waveform.post_ms_max")
    max_points = _as_int(waveform.get("max_points"), "waveform.max_points")
    warmup_points = _as_int(waveform.get("warmup_points"), "waveform.warmup_points")
    max_rms_points = _as_int(waveform.get("max_rms_points"), "waveform.max_rms_points")
    _require(
        post_ms_min == P.POST_MS_MIN and post_ms_max == P.POST_MS_MAX,
        f"waveform 后窗范围 [{post_ms_min}, {post_ms_max}] 与固定范围 [{P.POST_MS_MIN}, {P.POST_MS_MAX}] ms 不符",
    )
    _require(
        max_points == ring_capacity,
        f"waveform.max_points={max_points} 与 ring.capacity={ring_capacity} 不一致",
    )
    _require(
        max_points == pre_points + post_ms_max * (sample_hz // 1000),
        f"waveform.max_points={max_points} 与 前窗+最大后窗={pre_points + post_ms_max * (sample_hz // 1000)} 不一致",
    )
    _require(
        warmup_points == P.WARMUP_POINTS,
        f"waveform.warmup_points={warmup_points} 与固定预热 {P.WARMUP_POINTS} 不符",
    )
    _require(
        max_rms_points == P.MAX_RMS_POINTS,
        f"waveform.max_rms_points={max_rms_points} 与固定上限 {P.MAX_RMS_POINTS} 不符",
    )

    default_cfg_raw = waveform.get("default_config")
    limits_raw = waveform.get("limits")
    _require(isinstance(default_cfg_raw, dict), "waveform.default_config 必须是对象")
    _require(isinstance(limits_raw, dict), "waveform.limits 必须是对象")
    for key in P.TRIGGER_CONFIG_KEYS:
        _require(key in default_cfg_raw, f"waveform.default_config 缺少 {key}")
        _require(key in limits_raw, f"waveform.limits 缺少 {key}")
    default_cfg = {key: _as_int(default_cfg_raw[key], f"waveform.default_config.{key}") for key in P.TRIGGER_CONFIG_KEYS}
    limits: dict[str, Any] = {}
    for key in P.TRIGGER_CONFIG_KEYS:
        value = limits_raw[key]
        if key == "rms_points":
            _require(isinstance(value, list) and len(value) > 0, "limits.rms_points 必须是列表")
            allowed = [_as_int(v, "limits.rms_points[]") for v in value]
            _require(
                all(v in P.RMS_POINTS_ALLOWED for v in allowed),
                f"limits.rms_points={allowed} 只能包含 {list(P.RMS_POINTS_ALLOWED)}",
            )
            limits[key] = allowed
        else:
            _require(
                isinstance(value, list) and len(value) == 2,
                f"limits.{key} 必须是 [下限, 上限]",
            )
            lo = _as_int(value[0], f"limits.{key}[0]")
            hi = _as_int(value[1], f"limits.{key}[1]")
            _require(lo <= hi, f"limits.{key} 下限大于上限")
            limits[key] = [lo, hi]
    try:
        P.validate_trigger_config_against_limits(P.TriggerConfig.from_dict(default_cfg), limits)
    except ValueError as exc:
        raise LayoutError(f"waveform.default_config 不在 limits 范围内：{exc}") from exc

    # --- fields ---
    fields_raw = root.get("fields")
    _require(isinstance(fields_raw, list) and len(fields_raw) > 0, "fields 必须是非空列表")
    specs: list[FieldSpec] = []
    seen: dict[str, FieldSpec] = {}
    for item in fields_raw:
        d = _as_dict(item, "fields[]")
        name = d.get("name")
        _require(isinstance(name, str) and bool(_IDENT_RE.match(name)), f"字段名无效: {name!r}")
        _require(name not in seen, f"字段名重复: {name}")
        offset = _as_int(d.get("offset"), f"字段 {name} offset")
        width = _as_int(d.get("width"), f"字段 {name} width")
        _require(offset >= 0 and width > 0, f"字段 {name} 的 offset/width 非法 (offset={offset}, width={width})")
        _require(
            offset + width <= struct_size,
            f"字段 {name} 越界：[{offset}, {offset + width}) 超出 struct.size={struct_size}",
        )
        access = _normalize_access(d.get("access"), f"字段 {name}")
        spec = FieldSpec(name=name, offset=offset, width=width, access=access)
        seen[name] = spec
        specs.append(spec)

    ordered = sorted(specs, key=lambda f: f.offset)
    cursor = 0
    for spec in ordered:
        _require(spec.offset >= cursor, f"字段 {spec.name} 与前一字段重叠（offset={spec.offset} < {cursor}）")
        _require(
            spec.offset == cursor,
            f"字段之间存在间隙或未覆盖区域：字段 {spec.name} 起始 {spec.offset}，期望 {cursor}",
        )
        cursor = spec.offset + spec.width
    _require(cursor == struct_size, f"字段总长 {cursor} 与 struct.size={struct_size} 不一致")

    for name, width, access in P.SHARED_FIELD_SPECS:
        _require(name in seen, f"布局清单缺少协议字段 {name}")
        spec = seen[name]
        _require(spec.width == width, f"字段 {name} 宽度 {spec.width} 与协议要求 {width} 不符")
        _require(spec.access == access, f"字段 {name} 访问组 {spec.access} 与协议要求 {access} 不符")

    command = seen["command"]
    ack_seq = seen["ack_seq"]
    request_seq = seen["request_seq"]
    request_crc = seen["request_crc"]
    freeze_pub = seen["freeze_publish_seq"]
    status_reserved = seen["status_reserved"]
    _require(command.width == 4, "command 字段必须为 4 字节")
    _require(command.offset >= 4 and command.offset % 4 == 0,
             "命令提交字段必须位于 identity 之后且4字节对齐")

    # 分组边界
    ident_fields = [s for s in specs if s.access == P.ACCESS_IDENTITY]
    _require(
        max(s.offset + s.width for s in ident_fields) <= command.offset,
        "identity 字段必须全部位于 command 之前",
    )
    _require(command.offset + command.width == request_seq.offset, "command 必须紧邻 request_seq 之前")
    _require(request_crc.offset + request_crc.width == ack_seq.offset, "ack_seq 必须紧邻 request_crc 之后")
    _require(
        status_reserved.offset + status_reserved.width == freeze_pub.offset,
        "freeze_publish_seq 必须紧邻 status_reserved 之后",
    )
    for s in specs:
        if s.access == P.ACCESS_REQUEST:
            _require(
                command.offset <= s.offset and s.offset + s.width <= ack_seq.offset,
                f"request 字段 {s.name} 不在请求邮箱区内",
            )
        elif s.access == P.ACCESS_STATUS:
            _require(
                ack_seq.offset <= s.offset and s.offset + s.width <= freeze_pub.offset,
                f"status 字段 {s.name} 不在状态区内",
            )
        elif s.access == P.ACCESS_FREEZE:
            _require(s.offset >= freeze_pub.offset, f"freeze 字段 {s.name} 不在冻结区内")

    # request_crc 区间
    rc = _as_dict(root.get("request_crc"), "request_crc")
    rc_start = _as_int(rc.get("start"), "request_crc.start")
    rc_end = _as_int(rc.get("end"), "request_crc.end")
    rc_field = _as_int(rc.get("crc_field_offset"), "request_crc.crc_field_offset")
    _require(
        rc_start == request_seq.offset,
        f"request_crc.start={rc_start} 必须等于 request_seq 偏移 {request_seq.offset}",
    )
    _require(
        rc_field == request_crc.offset,
        f"request_crc.crc_field_offset={rc_field} 必须等于 request_crc 字段偏移 {request_crc.offset}",
    )
    _require(
        rc_end == rc_field,
        f"request_crc.end={rc_end} 必须等于 crc_field_offset={rc_field}",
    )
    _require(rc_end > rc_start and (rc_end - rc_start) % 4 == 0, "request_crc 区间长度必须为 4 的正整数倍")
    _require(
        not (rc_start <= command.offset < rc_end),
        "command 不得位于 request_crc 覆盖区间内",
    )
    for s in specs:
        if s.access != P.ACCESS_REQUEST or s.name == "command" or s.name == "request_crc":
            continue
        _require(
            rc_start <= s.offset and s.offset + s.width <= rc_end,
            f"request 字段 {s.name} 不在 request_crc 区间 [{rc_start}, {rc_end}) 内",
        )

    # enums
    enums = _as_dict(root.get("enums"), "enums")
    for group, expected in _EXPECTED_ENUMS.items():
        actual = enums.get(group)
        _require(isinstance(actual, dict), f"enums.{group} 缺失或格式错误")
        _require(actual == expected, f"enums.{group} 与协议常量不一致：实际 {actual!r}")

    return LayoutManifest(
        path=path,
        sha256=sha256,
        build_id=build_id,
        firmware_version=fw_version,
        firmware_build=fw_build,
        elf_sha256=fw_sha,
        protocol_magic=protocol["magic"],
        protocol_abi=protocol["abi"],
        shared_max_bytes=shared_max,
        struct_symbol=str(struct.get("symbol", "s_recorder")),
        struct_address=struct_address,
        struct_size=struct_size,
        ring_symbol=str(ring.get("symbol", "g_waveform_ring")),
        ring_address=ring_address,
        ring_capacity=ring_capacity,
        ring_element_bytes=ring_element,
        ring_bytes=ring_bytes,
        sram_start=sram_start,
        sram_end=sram_end,
        fields=tuple(ordered),
        request_crc_start=rc_start,
        request_crc_end=rc_end,
        request_crc_field_offset=rc_field,
        sample_hz=sample_hz,
        pre_points=pre_points,
        trigger_index=trigger_index,
        post_ms_min=post_ms_min,
        post_ms_max=post_ms_max,
        max_points=max_points,
        warmup_points=warmup_points,
        max_rms_points=max_rms_points,
        default_config=default_cfg,
        limits=limits,
        enums=enums,
        raw=root,
    )


def load_manifest(path: Path | str) -> LayoutManifest:
    """读取并自检布局清单 JSON 文件。"""
    p = Path(path)
    try:
        raw_bytes = p.read_bytes()
    except OSError as exc:
        raise LayoutError(f"无法读取布局清单 {p}: {exc}") from exc
    sha = hashlib.sha256(raw_bytes).hexdigest()
    try:
        data = json.loads(raw_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise LayoutError(f"布局清单不是有效 UTF-8 JSON {p}: {exc}") from exc
    return validate_manifest_dict(data, path=str(p), sha256=sha)


def discover_layout_path(tool_root: Path | str) -> Path:
    """在 firmware/*/recorder_layout.json 中发现唯一布局清单。"""
    fw_dir = Path(tool_root) / "firmware"
    try:
        candidates = sorted(fw_dir.glob("*/recorder_layout.json")) if fw_dir.is_dir() else []
    except OSError as exc:
        raise LayoutError(f"无法扫描固件目录 {fw_dir}: {exc}") from exc
    if not candidates:
        raise LayoutError(
            f"未找到固件布局清单：{fw_dir}/*/recorder_layout.json 为空。"
            "请把与固件配套的 recorder_layout.json 放入 firmware/<build-id>/ 或在设置中指定路径。"
        )
    if len(candidates) > 1:
        listing = "；".join(str(c) for c in candidates)
        raise LayoutError(f"发现多个布局清单，无法自动选择（{listing}）。请在设置中显式指定 layout_path。")
    return candidates[0]


def resolve_layout_path(tool_root: Path | str, configured_path: str | None) -> Path:
    """按配置路径（可相对工具根目录）或自动发现确定布局清单路径。

    固件升级后旧 build-id 目录可能被移除：若显式配置的路径已不存在，则回退到
    firmware/*/recorder_layout.json 的唯一候选；仍无法确定时返回原配置路径以便报错。
    """
    root = Path(tool_root)
    text = (configured_path or "").strip()
    if text:
        p = Path(text)
        if not p.is_absolute():
            p = root / p
        try:
            if p.is_file():
                return p
        except OSError:
            pass
        try:
            return discover_layout_path(root)
        except LayoutError:
            return p
    return discover_layout_path(root)


def load_layout(tool_root: Path | str, configured_path: str | None = None) -> tuple[LayoutManifest, Path]:
    """加载配置的或自动发现的布局清单；返回 (manifest, resolved_path)。"""
    resolved = resolve_layout_path(tool_root, configured_path)
    return load_manifest(resolved), resolved
