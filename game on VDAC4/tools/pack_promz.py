"""Append an optional compressed program ROM to a v5 Metal Slug DAT."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import tempfile
import zlib


HEADER_BYTES = 2048
SECTION_ROW = struct.Struct("<16s4I")
TABLE_AT = 64
PAGE_BYTES = 2048
PAGE_COUNT = 1024
SLAB_BYTES = 16384
TRANSFER_BYTES = 32768


def section_table(header, file_size):
    magic, version, width, count, crc = struct.unpack_from("<8s4I", header)
    if (magic, version, width, count) != (b"MSVDAC4\0", 5, HEADER_BYTES, 13):
        raise ValueError("Expected a v5 DAT with 13 sections")
    crc_data = bytearray(header)
    struct.pack_into("<I", crc_data, 20, 0)
    if zlib.crc32(crc_data) != crc:
        raise ValueError("DAT header CRC")

    rows = {}
    end = HEADER_BYTES
    for i in range(count):
        name, start, length, crc, flags = SECTION_ROW.unpack_from(header, TABLE_AT + i * SECTION_ROW.size)
        name = name.rstrip(b"\0")
        if not name or name in rows or start < end or not length or length > file_size - start or flags:
            raise ValueError("DAT section table")
        rows[name] = (start, length, crc)
        end = start + length
    return rows, count


def compressed_section(prom):
    directory = bytearray(TRANSFER_BYTES)
    blob = bytearray()
    for page in range(PAGE_COUNT):
        start = page * PAGE_BYTES
        stream = zlib.compress(prom[start:start + PAGE_BYTES], 6)
        if len(stream) > SLAB_BYTES - len(blob) % SLAB_BYTES:
            blob.extend(bytes(-len(blob) % SLAB_BYTES))
        struct.pack_into("<IHH", directory, 32 + page * 8, len(blob), len(stream), 0)
        blob.extend(stream)
    struct.pack_into(
        "<8s6I", directory, 0, b"MSPROMZ1", PAGE_BYTES, PAGE_COUNT,
        SLAB_BYTES, TRANSFER_BYTES, len(blob), 0,
    )
    packed_bytes = len(blob)
    blob.extend(bytes(-len(blob) % HEADER_BYTES))
    return directory + blob, packed_bytes


def append(source, output, expected_sha256):
    if source.resolve() == output.resolve():
        raise ValueError("Input and output must be different files")

    source_size = source.stat().st_size
    with source.open("rb") as original:
        source_sha256 = hashlib.file_digest(original, "sha256").hexdigest()
        if expected_sha256 is not None and source_sha256 != expected_sha256.lower():
            raise ValueError("Input DAT SHA-256 does not match the expected build")
        original.seek(0)
        header = bytearray(original.read(HEADER_BYTES))
        if len(header) != HEADER_BYTES:
            raise ValueError("Incomplete DAT header")
        sections, count = section_table(header, source_size)
        if b"PROM" not in sections:
            raise ValueError("Missing PROM")
        prom_at, prom_bytes, prom_crc = sections[b"PROM"]
        if prom_bytes != PAGE_COUNT * PAGE_BYTES:
            raise ValueError("Unexpected program ROM size")
        original.seek(prom_at)
        prom = original.read(prom_bytes)
        if len(prom) != prom_bytes or zlib.crc32(prom) != prom_crc:
            raise ValueError("Program ROM CRC")

        section, packed_bytes = compressed_section(prom)
        section_at = source_size + (-source_size % TRANSFER_BYTES)
        section_crc = zlib.crc32(section)
        row_at = TABLE_AT + count * SECTION_ROW.size
        if any(header[row_at:row_at + SECTION_ROW.size]):
            raise ValueError("PROMZ section table row is occupied")
        SECTION_ROW.pack_into(header, row_at, b"PROMZ", section_at, len(section), section_crc, 0)
        struct.pack_into("<2I", header, 16, count + 1, 0)
        struct.pack_into("<I", header, 20, zlib.crc32(header))

        temporary = None
        try:
            with tempfile.NamedTemporaryFile(dir=output.parent, prefix=output.stem + "-", suffix=".tmp",
                                             delete=False) as staged:
                temporary = Path(staged.name)
                staged.write(header)
                original.seek(HEADER_BYTES)
                shutil.copyfileobj(original, staged, length=1024 * 1024)
                staged.write(bytes(section_at - source_size))
                staged.write(section)
            temporary.replace(output)
        finally:
            if temporary is not None:
                temporary.unlink(missing_ok=True)

    with output.open("rb") as staged:
        result_sha256 = hashlib.file_digest(staged, "sha256").hexdigest()
    return {
        "source_sha256": source_sha256,
        "sha256": result_sha256,
        "file_bytes": section_at + len(section),
        "promz_at": section_at,
        "promz_bytes": len(section),
        "promz_crc32": f"{section_crc:08x}",
        "blob_bytes": packed_bytes,
        "slabs": (packed_bytes + SLAB_BYTES - 1) // SLAB_BYTES,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--source-sha256")
    args = parser.parse_args()
    print(json.dumps(append(args.source, args.output, args.source_sha256), indent=2))


if __name__ == "__main__":
    main()
