"""RAM 协议常量、字段规格、请求打包与 CRC、身份/状态/冻结描述符解析（计划 §7）。

字段偏移一律来自布局清单（manifest.fields），本模块只定义字段名、宽度、访问组与
协议常量；绝不硬编码任何偏移。
"""

from __future__ import annotations

import hashlib
import struct
import zlib
from dataclasses import dataclass

from .errors import IdentityMismatchError

# ---------------------------------------------------------------------------
# 协议常量（与 App/app/recorder_control.h、App/detect/waveform_recorder.h 一致）
# ---------------------------------------------------------------------------
PROTOCOL_MAGIC = 0x31524357  # 小端内存字节为 "WCR1"
PROTOCOL_ABI = 1
SHARED_MAX_BYTES = 448
LAYOUT_MAGIC = 0x31544C52  # "RLT1"
LAYOUT_VERSION = 1
LAYOUT_HEADER_BYTES = 24

OP_ARM = 1
OP_CANCEL = 2
OP_RELEASE = 3
OPCODE_NAMES = {OP_ARM: "ARM", OP_CANCEL: "CANCEL", OP_RELEASE: "RELEASE"}

CANCEL_WAITING = 0  # 默认：仅 WARMUP/ARMED；POST 返回 BUSY
CANCEL_POST = 1     # 显式允许中止 POST

STATE_IDLE = 0
STATE_WARMUP = 1
STATE_ARMED = 2
STATE_POST = 3
STATE_FINALIZING = 4
STATE_READY = 5
STATE_ABORTED = 6
STATE_NAMES = {
    STATE_IDLE: "IDLE",
    STATE_WARMUP: "WARMUP",
    STATE_ARMED: "ARMED",
    STATE_POST: "POST",
    STATE_FINALIZING: "FINALIZING",
    STATE_READY: "READY",
    STATE_ABORTED: "ABORTED",
}

REASON_NONE = 0
REASON_CANCELLED = 1
REASON_SEQUENCE = 2
REASON_SEGMENT = 3
REASON_STREAM_ERROR = 4
REASON_GENERATION = 5
REASON_QUALIFICATION = 6
REASON_INTERNAL = 7
REASON_NAMES = {
    REASON_NONE: "NONE",
    REASON_CANCELLED: "CANCELLED",
    REASON_SEQUENCE: "SEQUENCE",
    REASON_SEGMENT: "SEGMENT",
    REASON_STREAM_ERROR: "STREAM_ERROR",
    REASON_GENERATION: "GENERATION",
    REASON_QUALIFICATION: "QUALIFICATION",
    REASON_INTERNAL: "INTERNAL",
}
REASON_DESCRIPTIONS = {
    REASON_NONE: "无",
    REASON_CANCELLED: "用户取消",
    REASON_SEQUENCE: "样本序号不连续/重复",
    REASON_SEGMENT: "采样段变化",
    REASON_STREAM_ERROR: "新增 ADC/DMA/时钟/消费丢样错误",
    REASON_GENERATION: "配置或供电/ADC 代次变化",
    REASON_QUALIFICATION: "应用资格丢失",
    REASON_INTERNAL: "内部范围/缓冲错误",
}

RESULT_OK = 0
RESULT_BUSY = 1
RESULT_INVALID = 2
RESULT_NOT_READY = 3
RESULT_EXPIRED = 4
RESULT_FULL = 5
RESULT_CONFLICT = 6
RESULT_ERROR = 7
RESULT_NAMES = {
    RESULT_OK: "OK",
    RESULT_BUSY: "BUSY",
    RESULT_INVALID: "INVALID",
    RESULT_NOT_READY: "NOT_READY",
    RESULT_EXPIRED: "EXPIRED",
    RESULT_FULL: "FULL",
    RESULT_CONFLICT: "CONFLICT",
    RESULT_ERROR: "ERROR",
}

# 当前硬件资格位（s_recorder.qualification）
QUALIFICATION_BITS: tuple[tuple[str, int], ...] = (
    ("STAGE_READY", 1 << 0),
    ("STARTUP_COMPLETE", 1 << 1),
    ("LIGHT_CAL", 1 << 2),
    ("EMITTER_FULL", 1 << 3),
    ("POWER", 1 << 4),
    ("FRONTEND", 1 << 5),
    ("CLOCK", 1 << 6),
    ("STREAM", 1 << 7),
    ("ADC_RUNNING", 1 << 8),
    ("NO_DIAGNOSTIC", 1 << 9),
    ("NO_CALIBRATION", 1 << 10),
    ("NO_FLASH", 1 << 11),
    ("PULSES_IDLE", 1 << 12),
    ("SHOT_IDLE", 1 << 13),
)
QUALIFICATION_REQUIRED = (1 << 14) - 1  # 0x3FFF

# 固定波形参数（与 waveform_recorder.h 一致，清单中必须匹配）
SAMPLE_HZ = 100000
PRE_POINTS = 500
TRIGGER_INDEX = 500
WARMUP_POINTS = 10000
POST_MS_MIN = 5
POST_MS_MAX = 60
RMS_POINTS_ALLOWED = (4, 8, 16)
MAX_RMS_POINTS = 16
MAX_POINTS = 6500
POST_POINTS_PER_MS = SAMPLE_HZ // 1000  # 100

# STM32L432KB 的 64 KiB SRAM 窗口（SRAM1 48 KiB + SRAM2 16 KiB）
CHIP_SRAM_START = 0x20000000
CHIP_SRAM_END = 0x20010000

# 共享结构字段规格（名称, 宽度, 访问组），顺序与 firmware 的 RECORDER_SHARED_FIELDS 一致。
# 标量均为 u32（4 字节）；定长字节数组宽度如下。
ACCESS_IDENTITY = "identity"
ACCESS_REQUEST = "request"
ACCESS_STATUS = "status"
ACCESS_FREEZE = "freeze"
ACCESS_NAMES = {
    1: ACCESS_IDENTITY,
    2: ACCESS_REQUEST,
    3: ACCESS_STATUS,
    4: ACCESS_FREEZE,
}

SHARED_FIELD_SPECS: tuple[tuple[str, int, str], ...] = (
    # --- 身份（只读） ---
    ("magic", 4, ACCESS_IDENTITY),
    ("abi", 4, ACCESS_IDENTITY),
    ("struct_size", 4, ACCESS_IDENTITY),
    ("ring_capacity", 4, ACCESS_IDENTITY),
    ("ring_address", 4, ACCESS_IDENTITY),
    ("firmware_version", 28, ACCESS_IDENTITY),
    ("firmware_build", 24, ACCESS_IDENTITY),
    ("mcu_uid", 12, ACCESS_IDENTITY),
    # --- 请求邮箱（仅主机写） ---
    ("command", 4, ACCESS_REQUEST),
    ("request_seq", 4, ACCESS_REQUEST),
    ("opcode", 4, ACCESS_REQUEST),
    ("nonce_lo", 4, ACCESS_REQUEST),
    ("nonce_hi", 4, ACCESS_REQUEST),
    ("capture_id", 4, ACCESS_REQUEST),
    ("post_ms", 4, ACCESS_REQUEST),
    ("dc_shift", 4, ACCESS_REQUEST),
    ("rms_points", 4, ACCESS_REQUEST),
    ("min_rms", 4, ACCESS_REQUEST),
    ("noise_mult_q8", 4, ACCESS_REQUEST),
    ("confirm_points", 4, ACCESS_REQUEST),
    ("cancel_scope", 4, ACCESS_REQUEST),
    ("request_reserved", 16, ACCESS_REQUEST),
    ("request_crc", 4, ACCESS_REQUEST),
    # --- 应答/实时状态（仅固件写） ---
    ("ack_seq", 4, ACCESS_STATUS),
    ("result", 4, ACCESS_STATUS),
    ("state", 4, ACCESS_STATUS),
    ("reason", 4, ACCESS_STATUS),
    ("heartbeat", 4, ACCESS_STATUS),
    ("current_nonce_lo", 4, ACCESS_STATUS),
    ("current_nonce_hi", 4, ACCESS_STATUS),
    ("current_capture_id", 4, ACCESS_STATUS),
    ("progress_warmup", 4, ACCESS_STATUS),
    ("progress_post", 4, ACCESS_STATUS),
    ("qualification", 4, ACCESS_STATUS),
    ("sample_count", 4, ACCESS_STATUS),
    ("status_reserved", 16, ACCESS_STATUS),
    # --- 冻结描述符（仅固件写，READY 期间固定） ---
    ("freeze_publish_seq", 4, ACCESS_FREEZE),
    ("f_nonce_lo", 4, ACCESS_FREEZE),
    ("f_nonce_hi", 4, ACCESS_FREEZE),
    ("f_capture_id", 4, ACCESS_FREEZE),
    ("f_segment", 4, ACCESS_FREEZE),
    ("f_window_first_lo", 4, ACCESS_FREEZE),
    ("f_window_first_hi", 4, ACCESS_FREEZE),
    ("f_trigger_lo", 4, ACCESS_FREEZE),
    ("f_trigger_hi", 4, ACCESS_FREEZE),
    ("f_first_tick_lo", 4, ACCESS_FREEZE),
    ("f_first_tick_hi", 4, ACCESS_FREEZE),
    ("f_points", 4, ACCESS_FREEZE),
    ("f_oldest_offset", 4, ACCESS_FREEZE),
    ("f_trigger_index", 4, ACCESS_FREEZE),
    ("f_crc32", 4, ACCESS_FREEZE),
    ("f_vdda_mv", 4, ACCESS_FREEZE),
    ("f_reference_mv", 4, ACCESS_FREEZE),
    ("f_config_generation", 4, ACCESS_FREEZE),
    ("f_power_generation", 4, ACCESS_FREEZE),
    ("f_adc_generation", 4, ACCESS_FREEZE),
    ("f_sample_hz", 4, ACCESS_FREEZE),
    ("f_channel", 4, ACCESS_FREEZE),
    ("f_differential", 4, ACCESS_FREEZE),
    ("f_zero_code", 4, ACCESS_FREEZE),
    ("f_resolution_bits", 4, ACCESS_FREEZE),
    ("f_oversampling_ratio", 4, ACCESS_FREEZE),
    ("f_oversampling_shift", 4, ACCESS_FREEZE),
    ("f_sample_cycles_x10", 4, ACCESS_FREEZE),
    ("f_post_ms", 4, ACCESS_FREEZE),
    ("f_dc_shift", 4, ACCESS_FREEZE),
    ("f_rms_points", 4, ACCESS_FREEZE),
    ("f_min_rms", 4, ACCESS_FREEZE),
    ("f_noise_mult_q8", 4, ACCESS_FREEZE),
    ("f_confirm_points", 4, ACCESS_FREEZE),
    ("f_dc_q16", 4, ACCESS_FREEZE),
    ("f_noise_rms_q8", 4, ACCESS_FREEZE),
    ("f_threshold_q8", 4, ACCESS_FREEZE),
    ("f_min_code", 4, ACCESS_FREEZE),
    ("f_max_code", 4, ACCESS_FREEZE),
    ("f_overruns", 4, ACCESS_FREEZE),
    ("f_dma_errors", 4, ACCESS_FREEZE),
    ("f_clock_errors", 4, ACCESS_FREEZE),
    ("f_read_dropped", 4, ACCESS_FREEZE),
    ("f_read_overwritten", 4, ACCESS_FREEZE),
    ("freeze_reserved", 32, ACCESS_FREEZE),
)

SHARED_FIELD_EXPECTED_WIDTH: dict[str, int] = {n: w for n, w, _ in SHARED_FIELD_SPECS}
SHARED_FIELD_ACCESS: dict[str, str] = {n: a for n, _, a in SHARED_FIELD_SPECS}
SCALAR_FIELD_NAMES: frozenset[str] = frozenset(n for n, w, _ in SHARED_FIELD_SPECS if w == 4)

TRIGGER_CONFIG_KEYS: tuple[str, ...] = (
    "post_ms",
    "dc_shift",
    "rms_points",
    "min_rms",
    "noise_mult_q8",
    "confirm_points",
)

# 默认触发参数（计划 §5；实际 GUI 默认值以布局清单 waveform.default_config 为准）
DEFAULT_TRIGGER_CONFIG: dict[str, int] = {
    "post_ms": 15,
    "dc_shift": 12,
    "rms_points": 16,
    "min_rms": 16,
    "noise_mult_q8": 1024,
    "confirm_points": 2,
}

TRIGGER_ALGORITHM_VERSION = "rms-v1"


# ---------------------------------------------------------------------------
# 基本编码
# ---------------------------------------------------------------------------
def pack_u32(value: int) -> bytes:
    if not isinstance(value, int) or value < 0 or value > 0xFFFFFFFF:
        raise ValueError(f"u32 越界: {value!r}")
    return struct.pack("<I", value)


def unpack_u32(data: bytes, offset: int = 0) -> int:
    return struct.unpack_from("<I", data, offset)[0]


def pack_u64_parts(value: int) -> tuple[int, int]:
    if value < 0 or value > 0xFFFFFFFFFFFFFFFF:
        raise ValueError(f"u64 越界: {value!r}")
    return value & 0xFFFFFFFF, (value >> 32) & 0xFFFFFFFF


def combine_u64(lo: int, hi: int) -> int:
    return (lo & 0xFFFFFFFF) | ((hi & 0xFFFFFFFF) << 32)


def zlib_crc32(data: bytes) -> int:
    """反射 CRC32：多项式 0xEDB88320，初值/最终异或 0xFFFFFFFF（与 zlib.crc32 一致）。"""
    return zlib.crc32(data) & 0xFFFFFFFF


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


# ---------------------------------------------------------------------------
# 触发配置与请求
# ---------------------------------------------------------------------------
@dataclass(frozen=True)
class TriggerConfig:
    post_ms: int = 15
    dc_shift: int = 12
    rms_points: int = 16
    min_rms: int = 16
    noise_mult_q8: int = 1024
    confirm_points: int = 2

    def as_dict(self) -> dict[str, int]:
        return {key: int(getattr(self, key)) for key in TRIGGER_CONFIG_KEYS}

    @staticmethod
    def from_dict(data: dict) -> "TriggerConfig":
        return TriggerConfig(
            post_ms=int(data.get("post_ms", 15)),
            dc_shift=int(data.get("dc_shift", 12)),
            rms_points=int(data.get("rms_points", 16)),
            min_rms=int(data.get("min_rms", 16)),
            noise_mult_q8=int(data.get("noise_mult_q8", 1024)),
            confirm_points=int(data.get("confirm_points", 2)),
        )

    def post_points(self) -> int:
        return self.post_ms * POST_POINTS_PER_MS

    def expected_points(self) -> int:
        return PRE_POINTS + self.post_points()


def validate_trigger_config_against_limits(config: TriggerConfig, limits: dict) -> None:
    """按布局清单 waveform.limits 校验配置；不合规抛出 ValueError（中文消息）。"""
    msgs: list[str] = []
    for key in TRIGGER_CONFIG_KEYS:
        if key not in limits:
            msgs.append(f"清单缺少 limits.{key}")
            continue
        lim = limits[key]
        value = int(getattr(config, key))
        if key == "rms_points":
            allowed = list(lim) if isinstance(lim, (list, tuple)) else []
            if value not in allowed:
                msgs.append(f"rms_points={value} 不在允许值 {allowed}")
        else:
            if not (isinstance(lim, (list, tuple)) and len(lim) == 2):
                msgs.append(f"limits.{key} 格式错误")
                continue
            lo, hi = lim
            if not (int(lo) <= value <= int(hi)):
                msgs.append(f"{key}={value} 超出范围 {lo}..{hi}")
    if msgs:
        raise ValueError("；".join(msgs))


@dataclass(frozen=True)
class Request:
    """RAM 请求邮箱的规范内容（不含 command 与 request_crc）。"""

    seq: int
    opcode: int
    nonce: int = 0
    capture_id: int = 0
    post_ms: int = 0
    dc_shift: int = 0
    rms_points: int = 0
    min_rms: int = 0
    noise_mult_q8: int = 0
    confirm_points: int = 0
    cancel_scope: int = 0

    def config(self) -> TriggerConfig | None:
        if self.opcode != OP_ARM:
            return None
        return TriggerConfig(
            post_ms=self.post_ms,
            dc_shift=self.dc_shift,
            rms_points=self.rms_points,
            min_rms=self.min_rms,
            noise_mult_q8=self.noise_mult_q8,
            confirm_points=self.confirm_points,
        )


def make_arm_request(seq: int, nonce: int, config: TriggerConfig) -> Request:
    if nonce == 0 or nonce > 0xFFFFFFFFFFFFFFFF:
        raise ValueError("ARM nonce 必须为非零 64 位整数")
    return Request(
        seq=seq,
        opcode=OP_ARM,
        nonce=nonce,
        capture_id=0,
        post_ms=config.post_ms,
        dc_shift=config.dc_shift,
        rms_points=config.rms_points,
        min_rms=config.min_rms,
        noise_mult_q8=config.noise_mult_q8,
        confirm_points=config.confirm_points,
        cancel_scope=0,
    )


def make_cancel_request(seq: int, nonce: int, capture_id: int, scope: int) -> Request:
    if scope not in (CANCEL_WAITING, CANCEL_POST):
        raise ValueError("cancel_scope 只能为 0 或 1")
    return Request(seq=seq, opcode=OP_CANCEL, nonce=nonce, capture_id=capture_id, cancel_scope=scope)


def make_release_request(seq: int, nonce: int, capture_id: int) -> Request:
    return Request(seq=seq, opcode=OP_RELEASE, nonce=nonce, capture_id=capture_id)


def request_field_values(manifest, req: Request) -> dict[str, bytes]:
    """把请求编码成 request 组各字段的字节（command 除外，request_crc 稍后计算）。"""
    nonce_lo, nonce_hi = pack_u64_parts(req.nonce)
    scalars = {
        "request_seq": req.seq,
        "opcode": req.opcode,
        "nonce_lo": nonce_lo,
        "nonce_hi": nonce_hi,
        "capture_id": req.capture_id,
        "post_ms": req.post_ms,
        "dc_shift": req.dc_shift,
        "rms_points": req.rms_points,
        "min_rms": req.min_rms,
        "noise_mult_q8": req.noise_mult_q8,
        "confirm_points": req.confirm_points,
        "cancel_scope": req.cancel_scope,
    }
    values: dict[str, bytes] = {name: pack_u32(value) for name, value in scalars.items()}
    for name in ("request_reserved",):
        values[name] = bytes(manifest.width(name))  # 全部写 0
    return values


@dataclass(frozen=True)
class RequestImage:
    """已编码请求：可写入的字段字节、CRC、规范摘要与提交顺序。"""

    request: Request
    crc: int
    canonical: bytes                      # [request_crc.start, request_crc.end) 规范字节
    write_fields: tuple[tuple[str, bytes], ...]  # 按偏移顺序：除 command 外所有请求字段（CRC 最后）
    command_offset: int                   # 相对 s_recorder 起始的 command 偏移


def build_request_image(manifest, req: Request) -> RequestImage:
    """计算请求字段字节与请求 CRC（覆盖 [request_crc.start, request_crc.end)）。"""
    values = request_field_values(manifest, req)
    start = manifest.request_crc_start
    end = manifest.request_crc_end
    region = bytearray(end - start)
    for spec in manifest.fields_in_order(ACCESS_REQUEST):
        if spec.name in ("command", "request_crc"):
            continue
        if start <= spec.offset and spec.offset + spec.width <= end:
            region[spec.offset - start : spec.offset - start + spec.width] = values[spec.name]
    canonical = bytes(region)
    crc = zlib_crc32(canonical)
    values["request_crc"] = pack_u32(crc)
    write_fields: list[tuple[str, bytes]] = []
    for spec in manifest.fields_in_order(ACCESS_REQUEST):
        if spec.name == "command":
            continue
        write_fields.append((spec.name, values[spec.name]))
    return RequestImage(
        request=req,
        crc=crc,
        canonical=canonical,
        write_fields=tuple(write_fields),
        command_offset=manifest.offset("command"),
    )


# ---------------------------------------------------------------------------
# 身份 / 状态 / 冻结描述符
# ---------------------------------------------------------------------------
def _decode_c_string(raw: bytes) -> str:
    text = raw.split(b"\x00", 1)[0]
    return text.decode("utf-8", errors="replace")


@dataclass(frozen=True)
class Identity:
    magic: int
    abi: int
    struct_size: int
    ring_capacity: int
    ring_address: int
    firmware_version: str
    firmware_build: str
    mcu_uid: str  # 12 字节 UID 的小写十六进制字符串

    def matches_manifest(self, manifest) -> list[str]:
        """返回不一致项列表（空表示通过）。"""
        problems: list[str] = []
        if self.magic != manifest.protocol_magic:
            problems.append(f"magic=0x{self.magic:08X} 与清单 0x{manifest.protocol_magic:08X} 不符")
        if self.abi != manifest.protocol_abi:
            problems.append(f"abi={self.abi} 与清单 {manifest.protocol_abi} 不符")
        if self.struct_size != manifest.struct_size:
            problems.append(f"struct_size={self.struct_size} 与清单 {manifest.struct_size} 不符")
        if self.ring_capacity != manifest.ring_capacity:
            problems.append(f"ring_capacity={self.ring_capacity} 与清单 {manifest.ring_capacity} 不符")
        if self.ring_address != manifest.ring_address:
            problems.append(
                f"ring_address=0x{self.ring_address:08X} 与清单 0x{manifest.ring_address:08X} 不符"
            )
        if self.firmware_version != manifest.firmware_version:
            problems.append(
                f"固件版本 {self.firmware_version!r} 与清单 {manifest.firmware_version!r} 不符"
            )
        # firmware_build 含 __DATE__/__TIME__，每次重编译都会变化；不参与身份校验。
        # 仅确认是录制固件（magic/ABI/版本字符串/结构尺寸/环容量与地址）即可；只要版本字符串
        # 一致且 RAM 地址/结构未变，旧清单仍可使用。firmware_build 仅解析保留用于日志/元数据展示。
        return problems


def parse_identity(manifest, image: bytes) -> Identity:
    """从身份区原始字节（自 s_recorder 起始到 command 偏移）解析身份字段。"""
    span = manifest.offset("command")
    if len(image) != span:
        raise IdentityMismatchError(f"身份区读取长度 {len(image)} 与期望 {span} 不符")
    fm = manifest.field_map

    def u32(name: str) -> int:
        s = fm[name]
        return unpack_u32(image, s.offset)

    def cstr(name: str) -> str:
        s = fm[name]
        return _decode_c_string(image[s.offset : s.offset + s.width])

    uid_spec = fm["mcu_uid"]
    return Identity(
        magic=u32("magic"),
        abi=u32("abi"),
        struct_size=u32("struct_size"),
        ring_capacity=u32("ring_capacity"),
        ring_address=u32("ring_address"),
        firmware_version=cstr("firmware_version"),
        firmware_build=cstr("firmware_build"),
        mcu_uid=image[uid_spec.offset : uid_spec.offset + uid_spec.width].hex(),
    )


def validate_identity(manifest, image: bytes) -> Identity:
    """解析并校验身份；任何不一致都抛出 IdentityMismatchError（调用方禁止写入）。"""
    ident = parse_identity(manifest, image)
    problems = ident.matches_manifest(manifest)
    if problems:
        raise IdentityMismatchError(
            "固件身份与布局清单不一致，已禁止任何 RAM 写入：" + "；".join(problems) +
            "。请确认烧写的是录制固件，且版本/协议/结构地址与布局清单配套（构建日期不参与校验）；"
            "若结构或RAM地址已变化，需用配套ELF运行 tools/recorder_layout.py 重新生成 "
            "firmware/<build-id>/recorder_layout.json 并在设置中选择该清单")
    return ident


@dataclass(frozen=True)
class Status:
    ack_seq: int
    result: int
    state: int
    reason: int
    heartbeat: int
    current_nonce: int
    current_capture_id: int
    progress_warmup: int
    progress_post: int
    qualification: int
    sample_count: int

    @property
    def state_name(self) -> str:
        return STATE_NAMES.get(self.state, f"UNKNOWN({self.state})")

    @property
    def reason_name(self) -> str:
        return REASON_NAMES.get(self.reason, f"UNKNOWN({self.reason})")

    @property
    def result_name(self) -> str:
        return RESULT_NAMES.get(self.result, f"UNKNOWN({self.result})")

    @property
    def missing_qualification(self) -> int:
        return QUALIFICATION_REQUIRED & ~self.qualification


def parse_status(manifest, image: bytes) -> Status:
    """从状态区原始字节（[offset(ack_seq), offset(freeze_publish_seq))）解析状态。"""
    start = manifest.offset("ack_seq")
    end = manifest.offset("freeze_publish_seq")
    if len(image) != end - start:
        raise ValueError(f"状态区读取长度 {len(image)} 与期望 {end - start} 不符")
    fm = manifest.field_map

    def u32(name: str) -> int:
        s = fm[name]
        return unpack_u32(image, s.offset - start)

    return Status(
        ack_seq=u32("ack_seq"),
        result=u32("result"),
        state=u32("state"),
        reason=u32("reason"),
        heartbeat=u32("heartbeat"),
        current_nonce=combine_u64(u32("current_nonce_lo"), u32("current_nonce_hi")),
        current_capture_id=u32("current_capture_id"),
        progress_warmup=u32("progress_warmup"),
        progress_post=u32("progress_post"),
        qualification=u32("qualification"),
        sample_count=u32("sample_count"),
    )


def qualification_names(bits: int) -> list[str]:
    """把缺失资格位转换为名称列表。"""
    return [name for name, bit in QUALIFICATION_BITS if bits & bit]


@dataclass(frozen=True)
class FreezeDescriptor:
    publish_seq: int
    nonce: int
    capture_id: int
    segment: int
    window_first: int
    trigger_abs: int
    first_tick: int
    points: int
    oldest_offset: int
    trigger_index: int
    crc32: int
    vdda_mv: int
    reference_mv: int
    config_generation: int
    power_generation: int
    adc_generation: int
    sample_hz: int
    channel: int
    differential: int
    zero_code: int
    resolution_bits: int
    oversampling_ratio: int
    oversampling_shift: int
    sample_cycles_x10: int
    post_ms: int
    dc_shift: int
    rms_points: int
    min_rms: int
    noise_mult_q8: int
    confirm_points: int
    dc_q16: int
    noise_rms_q8: int
    threshold_q8: int
    min_code: int
    max_code: int
    overruns: int
    dma_errors: int
    clock_errors: int
    read_dropped: int
    read_overwritten: int

    @property
    def post_points(self) -> int:
        return self.post_ms * POST_POINTS_PER_MS

    def config_dict(self) -> dict[str, int]:
        return {
            "post_ms": self.post_ms,
            "dc_shift": self.dc_shift,
            "rms_points": self.rms_points,
            "min_rms": self.min_rms,
            "noise_mult_q8": self.noise_mult_q8,
            "confirm_points": self.confirm_points,
        }


def parse_freeze(manifest, image: bytes) -> FreezeDescriptor:
    """从冻结区原始字节（[offset(freeze_publish_seq), struct_size)）解析描述符。"""
    start = manifest.offset("freeze_publish_seq")
    end = manifest.struct_size
    if len(image) != end - start:
        raise ValueError(f"冻结区读取长度 {len(image)} 与期望 {end - start} 不符")
    fm = manifest.field_map

    def u32(name: str) -> int:
        s = fm[name]
        return unpack_u32(image, s.offset - start)

    return FreezeDescriptor(
        publish_seq=u32("freeze_publish_seq"),
        nonce=combine_u64(u32("f_nonce_lo"), u32("f_nonce_hi")),
        capture_id=u32("f_capture_id"),
        segment=u32("f_segment"),
        window_first=combine_u64(u32("f_window_first_lo"), u32("f_window_first_hi")),
        trigger_abs=combine_u64(u32("f_trigger_lo"), u32("f_trigger_hi")),
        first_tick=combine_u64(u32("f_first_tick_lo"), u32("f_first_tick_hi")),
        points=u32("f_points"),
        oldest_offset=u32("f_oldest_offset"),
        trigger_index=u32("f_trigger_index"),
        crc32=u32("f_crc32"),
        vdda_mv=u32("f_vdda_mv"),
        reference_mv=u32("f_reference_mv"),
        config_generation=u32("f_config_generation"),
        power_generation=u32("f_power_generation"),
        adc_generation=u32("f_adc_generation"),
        sample_hz=u32("f_sample_hz"),
        channel=u32("f_channel"),
        differential=u32("f_differential"),
        zero_code=u32("f_zero_code"),
        resolution_bits=u32("f_resolution_bits"),
        oversampling_ratio=u32("f_oversampling_ratio"),
        oversampling_shift=u32("f_oversampling_shift"),
        sample_cycles_x10=u32("f_sample_cycles_x10"),
        post_ms=u32("f_post_ms"),
        dc_shift=u32("f_dc_shift"),
        rms_points=u32("f_rms_points"),
        min_rms=u32("f_min_rms"),
        noise_mult_q8=u32("f_noise_mult_q8"),
        confirm_points=u32("f_confirm_points"),
        dc_q16=u32("f_dc_q16"),
        noise_rms_q8=u32("f_noise_rms_q8"),
        threshold_q8=u32("f_threshold_q8"),
        min_code=u32("f_min_code"),
        max_code=u32("f_max_code"),
        overruns=u32("f_overruns"),
        dma_errors=u32("f_dma_errors"),
        clock_errors=u32("f_clock_errors"),
        read_dropped=u32("f_read_dropped"),
        read_overwritten=u32("f_read_overwritten"),
    )


# ---------------------------------------------------------------------------
# 波形旋转与 CRC（计划 §4.2/§7.4）
# ---------------------------------------------------------------------------
def rotate_physical_to_ordered(physical, oldest_offset: int):
    """ordered[i] = physical[(oldest_offset + i) % N]（numpy 数组，dtype <u2）。"""
    import numpy as np

    arr = np.asarray(physical)
    n = arr.shape[0]
    if arr.ndim != 1:
        raise ValueError("physical 波形必须是一维数组")
    if not (0 <= oldest_offset < n):
        raise ValueError(f"oldest_offset={oldest_offset} 超出逻辑环长 {n}")
    if oldest_offset == 0:
        ordered = arr.copy()
    else:
        ordered = np.concatenate((arr[oldest_offset:], arr[:oldest_offset]))
    return np.ascontiguousarray(ordered)


def physical_waveform_crc(physical_bytes: bytes, n_points: int) -> int:
    """MCU 冻结 CRC 口径：物理顺序前 N 个半字的小端字节 zlib.crc32。"""
    if len(physical_bytes) < n_points * 2:
        raise ValueError("物理波形字节不足")
    return zlib_crc32(physical_bytes[: n_points * 2])


def logical_waveform_crc(samples) -> int:
    """时间顺序 adc_raw 的小端逻辑字节 CRC（写入 JSON waveform.crc32）。"""
    import numpy as np

    arr = np.ascontiguousarray(np.asarray(samples, dtype="<u2"))
    return zlib_crc32(arr.tobytes())
