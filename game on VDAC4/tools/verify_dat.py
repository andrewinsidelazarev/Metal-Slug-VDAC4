"""Verify a streaming DAT before handing it to the future Evo loader."""
import argparse
from pathlib import Path
import struct
import zlib
from prepare_roms import ROOT


def verify(path: Path) -> None:
    size = path.stat().st_size
    with path.open("rb") as file:
        header = bytearray(file.read(2048))
        if len(header) != 2048:
            raise ValueError("DAT header is truncated")
        magic, version, alignment, count, crc = struct.unpack_from("<8sIIII", header)
        if magic != b"MSVDAC4\0" or version not in (1,2,3,4,5) or alignment != 2048 or not 1 <= count <= 62:
            raise ValueError("Unsupported DAT format")
        struct.pack_into("<I", header, 20, 0)
        if zlib.crc32(header) != crc:
            raise ValueError("DAT header CRC mismatch")
        previous_end = 2048
        names = set()
        sections = {}
        for i in range(count):
            raw_name, offset, length, crc, flags = struct.unpack_from("<16sIIII", header, 64 + i * 32)
            name = raw_name.split(b"\0", 1)[0].decode("ascii")
            if not name or name in names or flags or not length or offset % 2048 or offset < previous_end or offset + length > size:
                raise ValueError(f"Invalid DAT section: {name}")
            names.add(name)
            sections[name] = (offset, length)
            if name=='NGPU' and (version!=5 or offset%4096):raise ValueError('Native graphics must be 4096-aligned DAT v5')
            file.seek(offset)
            data = file.read(length)
            if len(data) != length or zlib.crc32(data) != crc:
                raise ValueError(f"DAT section CRC mismatch: {name}")
            previous_end = (offset + length + 2047) // 2048 * 2048
        if previous_end != size:
            raise ValueError("Unexpected trailing bytes or truncated DAT padding")
        # v4: HOT — копии секторов из HOTIDX (возрастающий список), выровнен на 16 КиБ.
        if "HOT" in sections or "HOTIDX" in sections:
            hot_at, hot_len = sections["HOT"]; idx_at, idx_len = sections["HOTIDX"]
            if hot_at % 16384: raise ValueError("HOT is not 16 KiB aligned")
            if idx_len % 4: raise ValueError("HOTIDX length is not a multiple of 4")
            file.seek(idx_at); sectors = list(struct.unpack(f"<{idx_len // 4}I", file.read(idx_len)))
            if sectors != sorted(set(sectors)) or len(sectors) * 512 > hot_len:
                raise ValueError("HOTIDX is not a strictly increasing sector list")
            for i, sector in enumerate(sectors):
                file.seek(sector * 512); original = file.read(512)
                file.seek(hot_at + i * 512); copy = file.read(len(original))
                if original != copy: raise ValueError(f"HOT copy differs at sector {sector}")
            print(f"HOT verified: {len(sectors)} sectors copied byte-exact")
    print(f"DAT verified: {count} sections, header/data CRCs, bounds, non-overlap and alignment")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", nargs="?", type=Path, default=ROOT / "build/assets/MSLUG.DAT")
    verify(parser.parse_args().path)
