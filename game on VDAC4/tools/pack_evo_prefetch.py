"""Add an optional boot-time prefetch order from a recorded Evo-to-RAM_G trace."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import struct
import zlib

PAGE = 16384
BANK = 2 * PAGE
PLAN = 512
MAX_BANKS = 48


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def page_digest(data):
    return hashlib.blake2s(data, digest_size=16).digest()


def graphics_pages(dat, header):
    count = struct.unpack_from('<I', header, 16)[0]
    for i in range(count):
        name, offset, length, _, _ = struct.unpack_from('<16s4I', header, 64 + i * 32)
        if name.rstrip(b'\0') == b'NGPU':
            dat.seek(offset)
            catalogue = dat.read(128)
            if catalogue[:8] not in (b'MSOBJDM3', b'MSOBJDM4'):
                raise ValueError('Expected a native graphics catalogue')
            data_at = struct.unpack_from('<I', catalogue, 32)[0]
            if (offset | length | data_at) & (BANK - 1) or not 0 < data_at < length:
                raise ValueError('Graphics bank bounds or alignment')
            dat.seek(offset + data_at)
            pages = {}
            for at in range(offset + data_at, offset + length, PAGE):
                block = dat.read(PAGE)
                if len(block) != PAGE:
                    raise ValueError('Truncated graphics page')
                key = page_digest(block)
                bank = at & ~(BANK - 1)
                # Skip identical pages shared across distinct banks. Their
                # original source cannot be inferred from a RAM_G trace.
                pages[key] = bank if key not in pages or pages[key] == bank else None
            return pages
    raise ValueError('Missing NGPU section')


def bank_order(trace, pages, limit):
    banks = {}
    first = None
    swap = 0
    with trace.open('rb') as stream:
        while header := stream.read(8):
            if len(header) != 8:
                raise ValueError('Truncated FT trace header')
            address, words = struct.unpack('<II', header)
            if words > 8192:
                raise ValueError('Invalid FT trace record size')
            block = stream.read(words * 4)
            if len(block) != words * 4:
                raise ValueError('Truncated FT trace payload')
            if address == 0x302054:
                swap += 1
            if len(block) != PAGE // 2 or address >= 0x280000:
                first = None
                continue
            if first and first[0] + PAGE // 2 == address:
                bank = pages.get(page_digest(first[1] + block))
                if bank is not None:
                    banks.setdefault(bank, swap)
                    if len(banks) == limit:
                        break
                first = None
            else:
                first = address, block
    return banks


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('trace', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--banks', type=int, default=MAX_BANKS)
    args = parser.parse_args()
    if not 1 <= args.banks <= MAX_BANKS or len({p.resolve() for p in (args.source, args.trace, args.output)}) != 3:
        parser.error('Use 1–48 banks and separate input and output paths')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.source.open('rb') as dat:
        header = bytearray(dat.read(2048))
        if header[:12] != b'MSVDAC4\0\x05\0\0\0':
            raise ValueError('Expected MSVDAC4 v5')
        crc = struct.unpack_from('<I', header, 20)[0]
        struct.pack_into('<I', header, 20, 0)
        if zlib.crc32(header) != crc or any(header[PLAN:PLAN + 12 + 4 * MAX_BANKS]):
            raise ValueError('Invalid header or existing prefetch list')
        order = bank_order(args.trace, graphics_pages(dat, header), args.banks)
        if not order:
            raise ValueError('No page-sized graphics transfers matched the DAT')
        struct.pack_into('<8sI', header, PLAN, b'MSWARM01', len(order))
        for i, bank in enumerate(order):
            struct.pack_into('<I', header, PLAN + 12 + 4 * i, bank)
        struct.pack_into('<I', header, 20, zlib.crc32(header))
        tmp = args.output.with_suffix('.tmp')
        with tmp.open('wb') as out:
            out.write(header)
            dat.seek(2048)
            shutil.copyfileobj(dat, out, 1024 * 1024)
        tmp.replace(args.output)
    report = {'source_sha256': digest(args.source), 'trace_sha256': digest(args.trace),
              'sha256': digest(args.output), 'banks': [{'file': at, 'first_swap': swap} for at, swap in order.items()],
              'prefetch_bytes': len(order) * BANK}
    args.output.with_suffix('.prefetch.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'{len(order)} banks, {len(order) * BANK // 1024} KiB boot-time prefetch')


if __name__ == '__main__':
    main()
