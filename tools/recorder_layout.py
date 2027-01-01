"""Generate and validate recorder_layout.json from the firmware ELF.

Reads the read-only `g_recorder_layout` descriptor table and the exported
symbols (`s_recorder`, `g_waveform_ring`, private recorder state, firmware
version strings) directly from an ELF32 image, without pyelftools or DWARF.
Validates the SRAM1 placement, the shared struct layout, and the 14,000 byte
incremental SRAM1 budget from Docs/Waveform_Recording_Plan.md, then writes the
manifest consumed by tools/waveform_recorder/ (GUI + J-Link tool).

Usage:
  py -3 tools/recorder_layout.py <elf> [--out <recorder_layout.json>]
"""
from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import json
import struct
import sys
from pathlib import Path

SRAM1_BEGIN = 0x20000000
SRAM1_END = 0x2000C000
SHF_ALLOC = 0x2
SHT_SYMTAB = 2
SHT_NOBITS = 8

LAYOUT_MAGIC = 0x31544C52  # "RLT1" little-endian bytes
LAYOUT_VERSION = 1
PROTOCOL_MAGIC = 0x31524357  # "WCR1" little-endian bytes
PROTOCOL_ABI = 1
SHARED_MAX_BYTES = 448
BUDGET_LIMIT = 14000
RING_CAPACITY = 6500
RING_ELEMENT_BYTES = 2
FIELD_NAME_BYTES = 24
FIELD_ENTRY_BYTES = FIELD_NAME_BYTES + 12  # char[24] + offset + width + access (u32 each)

ACCESS_NAMES = {1: "identity", 2: "request", 3: "status", 4: "freeze"}
STATE_NAMES = {"IDLE": 0, "WARMUP": 1, "ARMED": 2, "POST": 3, "FINALIZING": 4, "READY": 5, "ABORTED": 6}
REASON_NAMES = {
    "NONE": 0, "CANCELLED": 1, "SEQUENCE": 2, "SEGMENT": 3,
    "STREAM_ERROR": 4, "GENERATION": 5, "QUALIFICATION": 6, "INTERNAL": 7,
}
RESULT_NAMES = {
    "OK": 0, "BUSY": 1, "INVALID": 2, "NOT_READY": 3,
    "EXPIRED": 4, "FULL": 5, "CONFLICT": 6, "ERROR": 7,
}
OPCODE_NAMES = {"ARM": 1, "CANCEL": 2, "RELEASE": 3}
CANCEL_SCOPE_NAMES = {"WAITING": 0, "POST": 1}
QUALIFICATION_NAMES = {
    "STAGE_READY": 1 << 0, "STARTUP_COMPLETE": 1 << 1, "LIGHT_CAL": 1 << 2,
    "EMITTER_FULL": 1 << 3, "POWER": 1 << 4, "FRONTEND": 1 << 5,
    "CLOCK": 1 << 6, "STREAM": 1 << 7, "ADC_RUNNING": 1 << 8,
    "NO_DIAGNOSTIC": 1 << 9, "NO_CALIBRATION": 1 << 10, "NO_FLASH": 1 << 11,
    "PULSES_IDLE": 1 << 12, "SHOT_IDLE": 1 << 13, "REQUIRED": 0x3FFF,
}
WAVEFORM_INFO = {
    "sample_hz": 100000,
    "pre_points": 500,
    "post_ms_min": 5,
    "post_ms_max": 60,
    "max_points": 6500,
    "trigger_index": 500,
    "warmup_points": 10000,
    "max_rms_points": 16,
    "default_config": {
        "post_ms": 15, "dc_shift": 12, "rms_points": 16,
        "min_rms": 16, "noise_mult_q8": 1024, "confirm_points": 2,
    },
    "limits": {
        "post_ms": [5, 60],
        "dc_shift": [8, 16],
        "rms_points": [4, 8, 16],
        "min_rms": [1, 2048],
        "noise_mult_q8": [256, 4096],
        "confirm_points": [1, 16],
    },
}

# (symbol, width, access) expected for every shared field; order matches the header.
EXPECTED_WIDTHS = {
    "firmware_version": 28, "firmware_build": 24, "mcu_uid": 12,
    "request_reserved": 16, "status_reserved": 16, "freeze_reserved": 32,
}
REQUIRED_FIELDS = [
    "magic", "abi", "struct_size", "ring_capacity", "ring_address",
    "firmware_version", "firmware_build", "mcu_uid",
    "command", "request_seq", "opcode", "nonce_lo", "nonce_hi", "capture_id",
    "post_ms", "dc_shift", "rms_points", "min_rms", "noise_mult_q8",
    "confirm_points", "cancel_scope", "request_reserved", "request_crc",
    "ack_seq", "result", "state", "reason", "heartbeat",
    "current_nonce_lo", "current_nonce_hi", "current_capture_id",
    "progress_warmup", "progress_post", "qualification", "sample_count", "status_reserved",
    "freeze_publish_seq", "f_nonce_lo", "f_nonce_hi", "f_capture_id", "f_segment",
    "f_window_first_lo", "f_window_first_hi", "f_trigger_lo", "f_trigger_hi",
    "f_first_tick_lo", "f_first_tick_hi", "f_points", "f_oldest_offset",
    "f_trigger_index", "f_crc32", "f_vdda_mv", "f_reference_mv",
    "f_config_generation", "f_power_generation", "f_adc_generation",
    "f_sample_hz", "f_channel", "f_differential", "f_zero_code",
    "f_resolution_bits", "f_oversampling_ratio", "f_oversampling_shift",
    "f_sample_cycles_x10", "f_post_ms", "f_dc_shift", "f_rms_points",
    "f_min_rms", "f_noise_mult_q8", "f_confirm_points", "f_dc_q16",
    "f_noise_rms_q8", "f_threshold_q8", "f_min_code", "f_max_code",
    "f_overruns", "f_dma_errors", "f_clock_errors", "f_read_dropped",
    "f_read_overwritten", "freeze_reserved",
]

# Incremental SRAM1 budget items (plan §4.3). "other" = private mutable state.
BUDGET_ITEMS = [
    ("g_waveform_ring", "ring", 13000),
    ("s_adc_slice", "adc_slice", 128),
    ("s_waveform_rms_history", "rms_history", 64),
    ("s_recorder", "shared", SHARED_MAX_BYTES),
    ("s_waveform_private", "other", 360),
    ("s_recorder_control_private", "other", 360),
    ("s_adc_sample_observer", "other", 360),
]
REQUIRED_SYMBOLS = ["s_recorder", "g_waveform_ring", "g_recorder_layout",
                    "g_firmware_version", "g_firmware_build"]


class LayoutError(SystemExit):
    pass


class Elf32:
    """Minimal little-endian ELF32 reader (section headers + symbol table)."""

    def __init__(self, data: bytes):
        if len(data) < 52 or data[:4] != b"\x7fELF":
            raise LayoutError("FAIL: not an ELF file")
        if data[4] != 1 or data[5] != 1:
            raise LayoutError("FAIL: expected little-endian ELF32")
        self.data = data
        (self.e_type, self.e_machine, _version, self.e_entry, _phoff, self.e_shoff,
         _flags, _ehsize, _phentsize, _phnum, self.e_shentsize, self.e_shnum,
         self.e_shstrndx) = struct.unpack_from("<HHIIIIIHHHHHH", data, 16)
        if self.e_machine != 40:
            raise LayoutError("FAIL: not an ARM ELF (e_machine != 40)")
        self.sections = []
        for i in range(self.e_shnum):
            off = self.e_shoff + i * self.e_shentsize
            (sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size,
             sh_link, sh_info, sh_addralign, sh_entsize) = struct.unpack_from("<IIIIIIIIII", data, off)
            self.sections.append({
                "index": i, "name_off": sh_name, "type": sh_type, "flags": sh_flags,
                "addr": sh_addr, "offset": sh_offset, "size": sh_size,
                "link": sh_link, "entsize": sh_entsize,
            })
        shstr = self.sections[self.e_shstrndx]
        for sec in self.sections:
            start = shstr["offset"] + sec["name_off"]
            end = data.index(b"\x00", start)
            sec["name"] = data[start:end].decode("ascii", "replace")
        self.symbols: dict[str, list[dict]] = {}
        for sec in self.sections:
            if sec["type"] != SHT_SYMTAB:
                continue
            strtab = self.sections[sec["link"]]
            count = sec["size"] // 16
            for j in range(count):
                off = sec["offset"] + j * 16
                st_name, st_value, st_size, st_info, _other, st_shndx = struct.unpack_from("<IIIBBH", data, off)
                if st_name == 0:
                    continue
                s_start = strtab["offset"] + st_name
                s_end = data.index(b"\x00", s_start)
                name = data[s_start:s_end].decode("ascii", "replace")
                self.symbols.setdefault(name, []).append({
                    "value": st_value, "size": st_size, "info": st_info, "shndx": st_shndx,
                })

    def symbol(self, name: str) -> dict:
        entries = self.symbols.get(name, [])
        if not entries:
            raise LayoutError(f"FAIL: missing ELF symbol {name}")
        if len(entries) > 1:
            raise LayoutError(f"FAIL: ambiguous ELF symbol {name}")
        return entries[0]

    def read(self, addr: int, size: int) -> bytes:
        for sec in self.sections:
            if sec["addr"] and sec["type"] != SHT_NOBITS and \
                    sec["addr"] <= addr and addr + size <= sec["addr"] + sec["size"]:
                start = sec["offset"] + (addr - sec["addr"])
                return self.data[start:start + size]
        raise LayoutError(f"FAIL: address 0x{addr:08X}+{size} not backed by file data")

    def cstring(self, addr: int, limit: int = 64) -> str:
        for sec in self.sections:
            if sec["addr"] and sec["type"] != SHT_NOBITS and \
                    sec["addr"] <= addr < sec["addr"] + sec["size"]:
                avail = min(limit, sec["addr"] + sec["size"] - addr)
                start = sec["offset"] + (addr - sec["addr"])
                raw = self.data[start:start + avail]
                end = raw.find(b"\x00")
                if end < 0:
                    raise LayoutError(f"FAIL: unterminated string at 0x{addr:08X}")
                return raw[:end].decode("ascii", "replace")
        raise LayoutError(f"FAIL: string address 0x{addr:08X} not backed by file data")

    def sram1_reserved_end(self) -> int:
        end = SRAM1_BEGIN
        for sec in self.sections:
            if (sec["flags"] & SHF_ALLOC) and sec["size"] and \
                    SRAM1_BEGIN <= sec["addr"] < SRAM1_END:
                end = max(end, sec["addr"] + sec["size"])
        return end


def parse_layout_descriptor(elf: Elf32) -> dict:
    sym = elf.symbol("g_recorder_layout")
    raw = elf.read(sym["value"], sym["size"])
    magic, version, header_bytes, struct_size, ring_capacity, field_count = struct.unpack_from("<6I", raw, 0)
    if magic != LAYOUT_MAGIC:
        raise LayoutError(f"FAIL: layout magic 0x{magic:08X} != 0x{LAYOUT_MAGIC:08X}")
    if version != LAYOUT_VERSION:
        raise LayoutError(f"FAIL: layout version {version} != {LAYOUT_VERSION}")
    if header_bytes != 24:
        raise LayoutError(f"FAIL: layout header_bytes {header_bytes} != 24")
    expected_size = header_bytes + field_count * FIELD_ENTRY_BYTES
    if sym["size"] != expected_size:
        raise LayoutError(f"FAIL: layout symbol size {sym['size']} != {expected_size}")
    fields = []
    for i in range(field_count):
        off = header_bytes + i * FIELD_ENTRY_BYTES
        name_raw = raw[off:off + FIELD_NAME_BYTES]
        name = name_raw.split(b"\x00", 1)[0].decode("ascii", "replace")
        offset, width, access = struct.unpack_from("<3I", raw, off + FIELD_NAME_BYTES)
        fields.append({"name": name, "offset": offset, "width": width,
                       "access": access, "raw_name": name_raw})
    return {"magic": magic, "version": version, "header_bytes": header_bytes,
            "struct_size": struct_size, "ring_capacity": ring_capacity,
            "field_count": field_count, "fields": fields}


def validate(elf: Elf32) -> dict:
    for name in REQUIRED_SYMBOLS:
        elf.symbol(name)
    descriptor = parse_layout_descriptor(elf)
    s_rec = elf.symbol("s_recorder")
    ring = elf.symbol("g_waveform_ring")
    version = elf.cstring(elf.symbol("g_firmware_version")["value"])
    build = elf.cstring(elf.symbol("g_firmware_build")["value"])
    if not version or not build:
        raise LayoutError("FAIL: firmware version/build strings are empty")

    if descriptor["struct_size"] != s_rec["size"]:
        raise LayoutError(f"FAIL: descriptor struct_size {descriptor['struct_size']} != s_recorder {s_rec['size']}")
    if s_rec["size"] > SHARED_MAX_BYTES:
        raise LayoutError(f"FAIL: s_recorder {s_rec['size']} exceeds {SHARED_MAX_BYTES} bytes")
    if descriptor["ring_capacity"] != RING_CAPACITY:
        raise LayoutError(f"FAIL: ring_capacity {descriptor['ring_capacity']} != {RING_CAPACITY}")
    if ring["size"] != RING_CAPACITY * RING_ELEMENT_BYTES:
        raise LayoutError(f"FAIL: g_waveform_ring size {ring['size']} != 13000")

    # s_recorder and ring must live in SRAM1 and not overlap.
    for name, sym, size in (("s_recorder", s_rec, s_rec["size"]), ("g_waveform_ring", ring, ring["size"])):
        if not (SRAM1_BEGIN <= sym["value"] and sym["value"] + size <= SRAM1_END):
            raise LayoutError(f"FAIL: {name} 0x{sym['value']:08X}+{size} is outside SRAM1")
    a0, a1 = s_rec["value"], s_rec["value"] + s_rec["size"]
    r0, r1 = ring["value"], ring["value"] + ring["size"]
    if a0 < r1 and r0 < a1:
        raise LayoutError("FAIL: s_recorder overlaps g_waveform_ring")

    # Validate field table: names, widths, access, bounds, no overlaps.
    names = [f["name"] for f in descriptor["fields"]]
    if len(names) != len(set(names)):
        raise LayoutError("FAIL: duplicate field names in layout table")
    for required in REQUIRED_FIELDS:
        if required not in names:
            raise LayoutError(f"FAIL: layout table missing field {required}")
    occupied = bytearray(descriptor["struct_size"])
    for f in descriptor["fields"]:
        if f["access"] not in ACCESS_NAMES:
            raise LayoutError(f"FAIL: field {f['name']} has invalid access {f['access']}")
        if not f["name"] or len(f["name"]) >= FIELD_NAME_BYTES:
            raise LayoutError(f"FAIL: invalid field name near offset {f['offset']}")
        expected = EXPECTED_WIDTHS.get(f["name"], 4)
        if f["width"] != expected:
            raise LayoutError(f"FAIL: field {f['name']} width {f['width']} != {expected}")
        if f["offset"] % 4 != 0 or f["offset"] + f["width"] > descriptor["struct_size"]:
            raise LayoutError(f"FAIL: field {f['name']} range [{f['offset']},{f['offset'] + f['width']}) out of struct")
        for b in range(f["offset"], f["offset"] + f["width"]):
            if occupied[b]:
                raise LayoutError(f"FAIL: field {f['name']} overlaps another field at byte {b}")
            occupied[b] = 1
    by_name = {f["name"]: f for f in descriptor["fields"]}

    # CRC canonical range and group boundaries.
    crc_start = by_name["request_seq"]["offset"]
    crc_end = by_name["request_crc"]["offset"]
    if not (by_name["command"]["offset"] + 4 == crc_start and crc_end > crc_start and
            (crc_end - crc_start) % 4 == 0 and by_name["ack_seq"]["offset"] == crc_end + 4):
        raise LayoutError("FAIL: request CRC range/group boundaries are inconsistent")
    if by_name["freeze_publish_seq"]["offset"] != by_name["status_reserved"]["offset"] + 16:
        raise LayoutError("FAIL: freeze group does not follow status_reserved")

    # Budget accounting from ELF symbol sizes.
    budget_items = []
    other_total = 0
    for symbol, kind, limit in BUDGET_ITEMS:
        sym = elf.symbol(symbol)
        size = sym["size"]
        budget_items.append({"symbol": symbol, "kind": kind, "bytes": size, "limit": limit})
        if kind == "other":
            other_total += size
        elif size > limit:
            raise LayoutError(f"FAIL: {symbol} uses {size} bytes > limit {limit}")
        if not (SRAM1_BEGIN <= sym["value"] and sym["value"] + size <= SRAM1_END):
            raise LayoutError(f"FAIL: {symbol} is not in SRAM1")
    if other_total > 360:
        raise LayoutError(f"FAIL: other private recorder state {other_total} bytes > 360")
    total = sum(item["bytes"] for item in budget_items)
    if total > BUDGET_LIMIT:
        raise LayoutError(f"FAIL: incremental recorder SRAM1 {total} bytes > {BUDGET_LIMIT}")
    # Guard: any other recorder-named variable placed in SRAM1 would be uncounted.
    known = {item["symbol"] for item in budget_items}
    for name, entries in elf.symbols.items():
        if name in known:
            continue
        if any(token in name.lower() for token in ("waveform", "recorder", "adc_slice", "adc_sample_observer")):
            for entry in entries:
                if SRAM1_BEGIN <= entry["value"] < SRAM1_END and entry["size"] > 0 and \
                        (entry["info"] & 0xF) in (1, 2):  # OBJECT symbols
                    raise LayoutError(f"FAIL: uncounted recorder SRAM1 symbol {name} ({entry['size']} bytes)")

    reserved_end = elf.sram1_reserved_end()
    if reserved_end > SRAM1_END:
        raise LayoutError("FAIL: SRAM1 reserved end exceeds SRAM1")
    free_bytes = SRAM1_END - reserved_end
    flash_elf_sha = hashlib.sha256(elf.data).hexdigest()

    fields_out = [{"name": f["name"], "offset": f["offset"], "width": f["width"],
                   "access": ACCESS_NAMES[f["access"]]} for f in descriptor["fields"]]
    return {
        "schema": 1,
        "generator": "tools/recorder_layout.py",
        "build_id": f"{version}-{flash_elf_sha[:12]}",
        "firmware": {"version": version, "build": build, "elf_sha256": flash_elf_sha},
        "layout": {"magic": descriptor["magic"], "version": descriptor["version"],
                   "header_bytes": descriptor["header_bytes"]},
        "protocol": {"magic": PROTOCOL_MAGIC, "abi": PROTOCOL_ABI, "shared_max_bytes": SHARED_MAX_BYTES},
        "struct": {"symbol": "s_recorder", "address": s_rec["value"],
                   "address_hex": f"0x{s_rec['value']:08X}", "size": s_rec["size"]},
        "ring": {"symbol": "g_waveform_ring", "address": ring["value"],
                 "address_hex": f"0x{ring['value']:08X}", "capacity": descriptor["ring_capacity"],
                 "element_bytes": RING_ELEMENT_BYTES, "bytes": ring["size"]},
        "sram1": {"start": SRAM1_BEGIN, "end": SRAM1_END,
                  "reserved_end": reserved_end, "free_bytes": free_bytes},
        "memory_budget": {"limit_bytes": BUDGET_LIMIT, "used_bytes": total, "items": budget_items},
        "fields": fields_out,
        "request_crc": {"start": crc_start, "end": crc_end, "crc_field_offset": crc_end},
        "waveform": WAVEFORM_INFO,
        "enums": {
            "access": {name: code for code, name in ACCESS_NAMES.items()},
            "state": STATE_NAMES,
            "reason": REASON_NAMES,
            "result": RESULT_NAMES,
            "opcode": OPCODE_NAMES,
            "cancel_scope": CANCEL_SCOPE_NAMES,
            "qualification": QUALIFICATION_NAMES,
        },
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("elf", type=Path)
    parser.add_argument("--out", type=Path, default=None,
                        help="write the manifest JSON to this path")
    parser.add_argument("--generated-utc", default=None,
                        help="override generated_utc timestamp (for reproducible archives)")
    args = parser.parse_args()
    elf = Elf32(args.elf.read_bytes())
    manifest = validate(elf)
    stamp = args.generated_utc or _dt.datetime.now(_dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    doc = {"schema": manifest.pop("schema"), "generator": manifest.pop("generator"),
           "generated_utc": stamp}
    doc.update(manifest)
    text = json.dumps(doc, ensure_ascii=False, indent=2) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(text, encoding="utf-8", newline="\n")
    budget = doc["memory_budget"]
    print(f"PASS: firmware {doc['firmware']['version']} ({doc['firmware']['build']}), "
          f"layout fields {len(doc['fields'])}, s_recorder {doc['struct']['size']} B @ {doc['struct']['address_hex']}, "
          f"ring {doc['ring']['capacity']}x2 @ {doc['ring']['address_hex']}, "
          f"new SRAM1 {budget['used_bytes']}/{budget['limit_bytes']} B, "
          f"free {doc['sram1']['free_bytes']} B")
    if args.out is not None:
        print(f"wrote {args.out}")


if __name__ == "__main__":
    sys.exit(main())
