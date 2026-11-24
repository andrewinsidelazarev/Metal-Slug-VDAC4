"""Group co-visible object parts in the existing native P8 banks."""
import hashlib
import json
import struct
import zlib

BANK = 32768
SECTOR = 512
PART = struct.Struct("<IIIHBB")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def relocate(source, output, layout):
    plan = json.loads(layout.read_text())
    data = bytearray(source.read_bytes())
    require(source.resolve() != output.resolve(), "Source and destination coincide")
    require(data[:8] == b"MSVDAC4\0" and data[1280:1288] == bytes(8), "Expected unpacked DAT")
    expected, = struct.unpack_from("<I", data, 20)
    struct.pack_into("<I", data, 20, 0)
    require(zlib.crc32(memoryview(data)[:2048]) == expected, "Invalid DAT header CRC")

    def section(slot, name):
        row = 1024 if slot == 14 else 64 + slot * 32
        label, offset, length, crc, flags = struct.unpack_from("<16s4I", data, row)
        require(label.rstrip(b"\0") == name and not flags and offset + length <= len(data)
                and zlib.crc32(memoryview(data)[offset:offset + length]) == crc, "Invalid " + name.decode())
        return offset, length

    base, length = section(9, b"NGPU")
    hot, hot_size = section(11, b"HOT")
    idx, idx_size = section(12, b"HOTIDX")
    zoom, zoom_size = section(14, b"ZCOL")
    original = bytes(data[base:base + length])
    require(hashlib.sha256(original).hexdigest() == plan["object_bank_sha256"]
            and plan["alignment"] == SECTOR, "Layout belongs to a different object catalog")
    h = struct.unpack_from("<32I", original)
    require(original[:8] == b"MSOBJDM4" and h[23] == BANK, "Expected banked P8 catalog")
    parts = list(PART.iter_unpack(original[h[7]:h[7] + h[5] * PART.size]))
    sizes = {at: size for at, _, _, size, _, _ in parts}
    require(all(sizes[at] == size for at, _, _, size, _, _ in parts), "Ambiguous part extent")
    moves = {p["from"]: p["to"] for p in plan["parts"]}
    require(len(moves) == len(plan["parts"]) and all(sizes.get(p["from"]) == p["bytes"] for p in plan["parts"]),
            "Invalid relocation directory")
    protected = {p[0] for p in parts[h[14]:]}
    fixed_banks = set()
    for at, tag, limit in ((512, b"MSWARM01", 48), (768, b"MSNEXT01", 3)):
        if data[at:at + 8] == tag:
            count, = struct.unpack_from("<I", data, at + 8)
            require(count <= limit, "Invalid warm plan")
            fixed_banks.update(struct.unpack_from(f"<{count}I", data, at + 12))
    footer = zoom + zoom_size - 24
    tag, size, crc, count, flags = struct.unpack_from("<8s4I", data, footer)
    require(tag == b"MSOPAC01" and not flags and count * 12 <= size <= zoom_size - 24
            and zlib.crc32(memoryview(data)[footer-size:footer]) == crc, "Invalid opacity metadata")
    for at, _, _, _ in struct.iter_unpack("<IHHI", data[footer-size:footer-size+count*12]):
        protected.add(at - base)
    occupied = set()
    for old, size in sizes.items():
        new = moves.get(old, old)
        if new != old:
            require(old not in protected and (base + old) // BANK * BANK not in fixed_banks
                    and (base + new) // BANK * BANK not in fixed_banks, "Reserved part or warm bank")
            require(h[8] <= new and new + size <= min(h[24], h[25]), "Outside native object atlas")
        require(new % SECTOR == size % SECTOR == 0 and new % BANK + size <= BANK, "Misaligned part")
        sectors = range(new // SECTOR, (new + size) // SECTOR)
        require(occupied.isdisjoint(sectors), "Overlapping parts")
        occupied.update(sectors)
    for old, new in moves.items():
        data[base+new:base+new+sizes[old]] = original[old:old+sizes[old]]
    for i, (old, _, _, size, _, _) in enumerate(parts):
        new = moves.get(old, old)
        if new != old:
            struct.pack_into("<I", data, base + h[7] + i * PART.size, new)
        require(data[base+new:base+new+size] == original[old:old+size], "Part payload mismatch")
    # Validate each phase of each logical object separately, including uncaptured objects.
    checked = 0
    for *_, first, count, width, height in struct.iter_unpack("<4I4H", original[h[6]:h[6]+h[4]*24]):
        rows = parts[first:first+count]
        if not any(p[0] in moves for p in rows):
            continue
        for phase in range(8):
            used = [p[0] for p in rows if p[5] & (1 << phase)]
            require(len({moves.get(at, at)//BANK for at in used}) <= len({at//BANK for at in used}),
                    "Extra bank required by an object")
            checked += 1
    view = memoryview(data)
    struct.pack_into("<I", data, base + 44, zlib.crc32(view[base+h[7]:base+h[7]+h[5]*PART.size]))
    struct.pack_into("<I", data, 64 + 9*32 + 24, zlib.crc32(view[base:base+length]))
    require(idx_size % 4 == 0 and idx_size // 4 * SECTOR == hot_size, "Invalid HOT index")
    for i, (sector,) in enumerate(struct.iter_unpack("<I", view[idx:idx+idx_size])):
        at = sector * SECTOR
        require(2048 <= at and at + SECTOR <= hot, "HOT source outside immutable sections")
        if base <= at < base + length:
            data[hot+i*SECTOR:hot+(i+1)*SECTOR] = view[at:at+SECTOR]
        require(view[hot+i*SECTOR:hot+(i+1)*SECTOR] == view[at:at+SECTOR], "HOT sector mismatch")
    struct.pack_into("<I", data, 64 + 11*32 + 24, zlib.crc32(view[hot:hot+hot_size]))
    struct.pack_into("<I", data, 20, 0)
    struct.pack_into("<I", data, 20, zlib.crc32(view[:2048]))
    output.write_bytes(data)
    return {"relocated_parts": len(moves), "verified_part_rows": len(parts),
            "affected_object_phases_checked": checked, "hot_sectors_verified": idx_size // 4}
