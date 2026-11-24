"""Add a recorded, optional demo-prefetch plan to a separate local DAT copy."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import zlib


ROOT = Path(__file__).resolve().parent.parent
HEADER_BYTES = 2048
ZCOL_ROW = 1024
TABLE_OFFSET = 832
BANK_BYTES = 32768
MAX_BANKS = 3
TABLE_END = TABLE_OFFSET + 20 + MAX_BANKS * 8


def header_with_plan(stream, file_bytes, plan):
    header = bytearray(stream.read(HEADER_BYTES))
    if len(header) != HEADER_BYTES:
        raise ValueError("Truncated DAT header")
    magic, version, size, count, header_crc = struct.unpack_from("<8s4I", header)
    if (magic, version, size, count) != (b"MSVDAC4\0", 5, HEADER_BYTES, 15):
        raise ValueError("Expected a version-5 DAT with a ZCOL section")
    struct.pack_into("<I", header, 20, 0)
    if zlib.crc32(header) != header_crc:
        raise ValueError("DAT header CRC")
    name, section, extent, section_crc, flags = struct.unpack_from("<16s4I", header, ZCOL_ROW)
    if (name.rstrip(b"\0") != b"ZCOL" or flags or section < HEADER_BYTES or
            section % BANK_BYTES or extent < BANK_BYTES or extent % BANK_BYTES or
            section + extent > file_bytes):
        raise ValueError("Invalid ZCOL section")

    stream.seek(section)
    columns = stream.read(extent)
    if len(columns) != extent or zlib.crc32(columns) != section_crc:
        raise ValueError("ZCOL section CRC")
    magic, entries, data_at, length, bank_bytes, reserved_a, reserved_b = struct.unpack_from("<8s6I", columns)
    if (magic != b"MSZCOL01" or length != extent or bank_bytes != BANK_BYTES or
            data_at < BANK_BYTES or data_at % BANK_BYTES or data_at > extent or
            entries > min(8192, (data_at - 32) // 24) or reserved_a or reserved_b):
        raise ValueError("Invalid ZCOL catalogue")
    used_banks = set()
    for i in range(entries):
        offset, length, flags = struct.unpack_from("<IHH", columns, 32 + i * 24 + 16)
        if flags != 2 and data_at <= offset < extent:
            used_banks.add(offset - offset % BANK_BYTES)

    mode = plan["requires_bios_user_mode"]
    threshold = plan["integer_scroll_threshold"]
    hints = plan["first_unscheduled_banks"]
    if (mode != 1 or not 0 < threshold <= 0x7fff or not 0 < len(hints) <= MAX_BANKS or
            len(plan["demo_triggers"]) != 1 or plan["play_triggers"]):
        raise ValueError("Expected a validated demo-only crossing")
    fields = []
    previous_lead = 0
    for hint in hints:
        offset = int(hint["bank"], 16) - section
        lead = hint["lead_ticks"]
        if (offset not in used_banks or offset in fields[::2] or hint["previous_prefetch_plan"] or
                not 0 < lead <= 60 or lead < previous_lead or hint["frame"] - plan["demo_triggers"][0] != lead):
            raise ValueError(f"Unexpected ZCOL hint {hint}")
        fields.extend((offset, lead))
        previous_lead = lead

    if any(header[TABLE_OFFSET:TABLE_END]):
        raise ValueError("DAT demo table area is already in use")
    struct.pack_into(f"<8s{3 + len(fields)}I", header, TABLE_OFFSET,
                     b"MSDEMO01", len(hints), threshold, mode, *fields)
    struct.pack_into("<I", header, 20, zlib.crc32(header))
    return header, fields[::2]


def digest_at(stream, offset):
    stream.seek(offset)
    return hashlib.file_digest(stream, "sha256").hexdigest()


def write_trial(source, output, report):
    source, output = source.resolve(), output.resolve()
    if source == output or output.parent != ROOT or output.suffix.lower() != ".dat":
        raise ValueError("Use a separate DAT filename in the scratch prefetch directory")
    staged = None
    try:
        with source.open("rb") as original:
            source_sha = digest_at(original, 0)
            if source_sha != report["dat_sha256"]:
                raise ValueError("Source DAT differs from the traced DAT")
            file_bytes = source.stat().st_size
            original.seek(0)
            base_header = original.read(HEADER_BYTES)
            original.seek(0)
            header, offsets = header_with_plan(original, file_bytes, report["candidate_for_this_demo_only"])
            original.seek(HEADER_BYTES)
            with tempfile.NamedTemporaryFile(dir=ROOT, suffix=".tmp", delete=False) as out:
                staged = Path(out.name)
                out.write(header)
                shutil.copyfileobj(original, out, 1024 * 1024)
            with staged.open("rb") as out:
                if out.read(HEADER_BYTES) != header or digest_at(original, HEADER_BYTES) != digest_at(out, HEADER_BYTES):
                    raise ValueError("DAT readback mismatch")
                if (base_header[24:TABLE_OFFSET] != header[24:TABLE_OFFSET] or
                        base_header[TABLE_END:] != header[TABLE_END:]):
                    raise ValueError("Unexpected change outside the cue table")
                result_sha = digest_at(out, 0)
        staged.replace(output)
    finally:
        if staged is not None:
            staged.unlink(missing_ok=True)
    return {"scope": "Local DAT header overlay only", "source_sha256": source_sha, "sha256": result_sha,
            "bytes": file_bytes, "payload_unchanged": True, "previous_plans_unchanged": True,
            "zcol_section_relative_offsets": offsets}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    report = json.loads(args.report.read_text(encoding="utf-8"))
    print(json.dumps(write_trial(args.source, args.output, report), indent=2))
