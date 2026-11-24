"""Append checked row-opacity metadata to an already prepared P8 DAT."""

from argparse import ArgumentParser
from collections import Counter
import json
from pathlib import Path
import struct
import zlib


BANK_ALIGN = 32768
HEADER_BYTES = 2048
ZCOL_ROW = 1024
OBJECT_ROW = 64 + 9 * 32
SECTION = struct.Struct('<16s4I')
ROW = struct.Struct('<IHHI')
FOOTER = struct.Struct('<8s4I')
MAX_METADATA = 192 * 1024


def require(condition, error):
    if not condition:
        raise ValueError(error)


def read_at(stream, offset, size):
    stream.seek(offset)
    data = stream.read(size)
    require(len(data) == size, f'truncated input at {offset:#x}')
    return data


def trace_requests(path):
    requests = Counter()
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        if line.startswith('MASK '):
            _, offset, stride, rows, count = line.split()
            key = int(offset, 16), int(stride), int(rows)
            require(key[0] >= HEADER_BYTES and not key[0] & 255 and
                    1 <= key[1] <= 16 and 1 <= key[2] <= 1024 and int(count) > 0,
                    f'invalid mask request {line}')
            requests[key] += int(count)
    require(requests, 'trace has no opacity mask requests')
    return requests


def object_descriptors(source, at, size):
    raw = read_at(source, at, 128)
    head = struct.unpack('<32I', raw)
    require(raw[:8] == b'MSOBJDM4' and head[2] == 4 and head[9] == size and
            head[14] <= head[5] <= 65535 and head[7] + 16 * head[5] <= head[8] <= size and
            head[29] >= head[8] and head[30] == BANK_ALIGN and head[29] + head[30] <= size,
            'invalid object catalog')
    rows = read_at(source, at + head[7], head[5] * 16)
    require(zlib.crc32(rows) == head[11], 'object part directory CRC')
    parts = set()
    for offset, bounds, _, padded, _, _ in struct.iter_unpack('<IIIHBB', rows[:head[14] * 16]):
        width, height = ((bounds >> 15) & 31) + 1, ((bounds >> 20) & 1023) + 1
        require(head[8] <= offset and offset + padded <= size and width * height <= padded,
                'invalid object part extent')
        if width <= 16:
            parts.add((at + offset, width, height))
    tiles = read_at(source, at + head[29], head[30])
    require(zlib.crc32(tiles) == head[31], 'universal tile directory CRC')
    # Only resident, named universal tile payloads can supply row masks.
    tile_banks = {}
    for index, (offset,) in enumerate(struct.iter_unpack('<I', tiles[:4096])):
        if offset == 0xffffffff:
            continue
        require(not offset % BANK_ALIGN and head[8] <= offset <= size - BANK_ALIGN,
                'invalid universal tile bank')
        bits_at = 16384 + index * 16
        bits = int.from_bytes(tiles[bits_at:bits_at + 16], 'little')
        tile_banks[at + offset] = tile_banks.get(at + offset, 0) | bits
    return parts, tile_banks


def build_masks(source, requests, parts, tile_banks, cols, bank_origin, limit):
    packed = bytearray()
    locations = {}
    entries = {}
    # Prefer frequently reused sources with substantial alpha coverage area.
    rank = sorted(requests, key=lambda key: (-requests[key] * key[1] * key[2], key))
    eligible = 0
    for key in rank:
        at, width, height = key
        within = (at - bank_origin) % BANK_ALIGN
        tile = (width == height == 16 and (tile_banks.get(at - within, 0) >> (within // 256)) & 1)
        require(key in parts or tile or (at, width * height) in cols,
                f'trace request does not describe a catalog payload {at:#x} {width}×{height}')
        texels = read_at(source, at, width * height)
        masks = [sum(1 << x for x, pen in enumerate(texels[y:y+width]) if pen & 15)
                 for y in range(0, len(texels), width)]
        if not any(masks):
            continue
        eligible += 1
        payload = struct.pack(f'<{height}H', *masks)
        loc = locations.get(payload)
        additional = ROW.size + (len(payload) if loc is None else 0)
        if len(entries) * ROW.size + len(packed) + additional > limit:
            continue
        if loc is None:
            loc = len(packed)
            locations[payload] = loc
            packed.extend(payload)
        entries[key] = loc
    require(entries, 'no opacity metadata selected')
    index_bytes = len(entries) * ROW.size
    body = b''.join(ROW.pack(*key, index_bytes + entries[key]) for key in sorted(entries)) + packed
    for row in range(len(entries)):
        at, width, height, offset = ROW.unpack_from(body, row * ROW.size)
        texture = read_at(source, at, width * height)
        for y, (mask,) in enumerate(struct.iter_unpack('<H', body[offset:offset + height * 2])):
            require(all(bool(mask & (1 << x)) == bool(texture[y * width + x] % 16) for x in range(width)),
                    f'mask readback mismatch at {at:#x} row {y}')
    return body, len(entries), eligible, len(locations)


def append(base, output, trace, limit):
    require(1 <= limit <= MAX_METADATA, 'opacity metadata budget')
    temporary = output.with_name(output.name + '.tmp')
    require(base.resolve() not in (output.resolve(), temporary.resolve()), 'output would overwrite input')
    requests = trace_requests(trace)
    with base.open('rb') as source:
        header = bytearray(read_at(source, 0, HEADER_BYTES))
        magic, version, alignment, sections, crc = struct.unpack_from('<8s4I', header)
        require((magic, version, alignment, sections) == (b'MSVDAC4\0', 5, HEADER_BYTES, 15) and
                zlib.crc32(header[:20] + bytes(4) + header[24:]) == crc, 'invalid DAT header')
        name, object_at, object_size, _, flags = SECTION.unpack_from(header, OBJECT_ROW)
        require(name.rstrip(b'\0') == b'NGPU' and not flags, 'invalid object section row')
        name, zcol_at, zcol_size, crc, flags = SECTION.unpack_from(header, ZCOL_ROW)
        require(name.rstrip(b'\0') == b'ZCOL' and not flags and
                zcol_at % BANK_ALIGN == zcol_size % BANK_ALIGN == 0 and zcol_size >= BANK_ALIGN and
                object_at + object_size <= zcol_at and base.stat().st_size == zcol_at + zcol_size,
                'invalid terminal ZCOL section row')
        zcol = bytearray(read_at(source, zcol_at, zcol_size))
        require(zlib.crc32(zcol) == crc and zcol[:8] == b'MSZCOL01' and
                zcol[-FOOTER.size:-FOOTER.size+8] != b'MSOPAC01', 'invalid ZCOL CRC or already extended')
        count, data_at, size, bank, unused0, unused1 = struct.unpack_from('<6I', zcol, 8)
        require(32 + count * 24 <= data_at <= size == zcol_size and bank == BANK_ALIGN and
                not (unused0 or unused1), 'invalid ZCOL header')
        columns = set()
        for *_key, offset, count, flags in struct.iter_unpack('<4IIHH', zcol[32:32 + 24 * count]):
            if flags == 2:
                continue
            require(flags in (0, 1) and data_at <= offset <= zcol_size - count and offset % 512 == 0,
                    'invalid ZCOL payload extent')
            columns.add((zcol_at + offset, count))
        parts, tile_banks = object_descriptors(source, object_at, object_size)
        body, selected, eligible, unique = build_masks(source, requests, parts, tile_banks, columns, object_at, limit)
        footer = FOOTER.pack(b'MSOPAC01', len(body), zlib.crc32(body), selected, 0)
        extra = ((len(body) + len(footer) + BANK_ALIGN - 1) // BANK_ALIGN) * BANK_ALIGN
        zcol.extend(bytes(extra - len(body) - len(footer)))
        zcol.extend(body)
        zcol.extend(footer)
        struct.pack_into('<I', zcol, 16, len(zcol))
        struct.pack_into('<II', header, ZCOL_ROW + 20, len(zcol), zlib.crc32(zcol))
        struct.pack_into('<I', header, 20, 0)
        struct.pack_into('<I', header, 20, zlib.crc32(header))
        with temporary.open('wb') as final:
            final.write(header)
            source.seek(HEADER_BYTES)
            remain = zcol_at - HEADER_BYTES
            while remain:
                data = source.read(min(remain, 1 << 20))
                require(data, 'base body changed while writing opacity metadata')
                final.write(data)
                remain -= len(data)
            final.write(zcol)
    with temporary.open('rb') as final:
        require(read_at(final, 0, HEADER_BYTES) == header and read_at(final, zcol_at, len(zcol)) == zcol,
                'opacity DAT readback mismatch')
    temporary.replace(output)
    return {'requests': len(requests), 'eligible': eligible, 'sources': selected, 'unique_masks': unique,
            'metadata_bytes': len(body), 'appended_dat_bytes': extra}


if __name__ == '__main__':
    parser = ArgumentParser(description=__doc__)
    parser.add_argument('--base', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--trace', type=Path, required=True)
    parser.add_argument('--max-bytes', type=int, default=128 * 1024)
    args = parser.parse_args()
    print(json.dumps(append(args.base, args.output, args.trace, args.max_bytes), indent=2))
