"""Pack single-pass SLOT1 P8 bitmaps and ARGB8888 palettes from the offline HQ catalogue."""
import hashlib
import json
import shutil
import struct
import tempfile
import zlib
from pathlib import Path
from hq_columns import compile_columns
from hq_materials import Materials, indexed
import numpy as np

BANK = 32768
SETS = ((b'C4', 131072, 32, 35, 16), (b'FIXC', 4096, 16, 18, 8),
        (b'FIXB', 4096, 16, 18, 8))
INFO_BYTES = sum(row[1] for row in SETS) // 2


def opaque_cross(recipe):
    """Every HQ texel outside the four corners has an opaque, nonzero ROM pen."""
    pairs=np.frombuffer(recipe,dtype="<u2").reshape(35,32)
    low=pairs&255
    high=pairs>>8
    solid=((low>>4!=0)&((low&15)==15))|((high>>4!=0)&((high&15)==15))
    return solid[1:-1].all() and solid[[0,-1],1:-1].all()


def read_catalog(path):
    raw = path.read_bytes()
    manifest = json.loads(path.with_suffix('.json').read_text(encoding='utf-8'))
    if (not manifest['complete'] or manifest['logical_frame'] != [640, 480]
            or manifest['reference_archive_sha256'] != 'b2dff73b3abd24a18a7cde78d5ff5ed8f0922296dce6ed734dce2264cd0a0fc9'
            or hashlib.sha256(raw).hexdigest() != manifest['sha256']
            or struct.unpack_from('<8s4I', raw) != (b'MSHQCEL1', 1, 2048, 3, 1)
            or struct.unpack_from('<I', raw, 28)[0] != len(raw)):
        raise ValueError('Complete 640x480 HQ catalogue required')
    return raw


def banks(raw, info, materials, cell_books):
    first = 0
    for i, (name, count, w, h, native) in enumerate(SETS):
        tag, cells, directory, *geometry = struct.unpack_from('<8s6I', raw, 64+i*32)
        if tag.rstrip(b'\0') != name or cells != count or geometry != [w, h, native, native]:
            raise ValueError('HQ catalogue geometry')
        size = w*h
        per = BANK//size
        for start in range(0, count, per):
            page = bytearray(BANK)
            for cell in range(start, min(start+per, count)):
                at, = struct.unpack_from('<I', raw, directory+cell*4)
                if not at:
                    continue
                packed, length = struct.unpack_from('<HH', raw, at)
                recipe = zlib.decompress(raw[at+4:at+4+packed])
                if len(recipe) != length or length != 2*size:
                    raise ValueError('HQ cell data')
                lo, hi = recipe[::2], recipe[1::2]
                if not any(lo) and not any(hi):
                    continue
                flags = 1
                if all((a & 15) == 15 or (b & 15) == 15 for a,b in zip(lo,hi)):
                    flags |= 4
                elif i==0 and opaque_cross(recipe):
                    flags |= 2
                n = first+cell
                info[n//2] |= flags << ((n%2)*4)
                pixels, recipe_table = indexed(np.frombuffer(recipe,dtype='<u2').reshape(h,w))
                hot=(i,cell) in materials.hot_fonts
                token=materials.add(recipe_table,hot)
                struct.pack_into('<I',cell_books,4*n,token)
                if hot:
                    materials.bindings[token].update(materials.font_bindings[i,cell])
                offset = (cell-start)*size
                page[offset:offset+size] = pixels
            yield page
        first += count


def pack(source, catalog, target, palette_page=32768):
    if source.resolve() == target.resolve():
        raise ValueError('HQ output must differ from input')
    raw = read_catalog(catalog)
    info = bytearray(INFO_BYTES)
    with source.open('rb') as inp:
        header = bytearray(inp.read(2048))
        if struct.unpack_from('<8s3I', header) != (b'MSVDAC4\0', 5, 2048, 15):
            raise ValueError('Native Metal Slug DAT required')
        checksum, = struct.unpack_from('<I', header, 20)
        struct.pack_into('<I', header, 20, 0)
        if zlib.crc32(header) != checksum or any(header[24:64]):
            raise ValueError('Invalid or already extended DAT header')
        zoom_at, zoom_bytes, zoom_crc = struct.unpack_from('<3I', header, 64+4*32+16)
        inp.seek(zoom_at)
        zoom = inp.read(zoom_bytes)
        if len(zoom)!=65536 or zlib.crc32(zoom)!=zoom_crc:
            raise ValueError('Invalid native zoom ROM')
        materials = Materials()
        cell_books = bytearray(8*INFO_BYTES)
        shapes, strips, count, parts = compile_columns(raw, zoom, catalog.parent.parent, materials)
        inp.seek(2048)
        old = source.stat().st_size
        directory = (old+BANK-1)//BANK*BANK
        textures = directory+((INFO_BYTES+BANK-1)//BANK)*BANK
        with tempfile.NamedTemporaryFile(dir=target.parent, delete=False) as tmp:
            temp = Path(tmp.name)
        try:
            with temp.open('w+b') as out:
                out.write(header)
                shutil.copyfileobj(inp, out, 1 << 20)
                out.seek(textures)
                for page in banks(raw, info, materials, cell_books):
                    out.write(page)
                variants,palettes,pal_count,var_count,palette_page=materials.variants(palette_page)
                metadata = cell_books+shapes+variants+materials.hot
                out.write(metadata)
                out.write(bytes(-len(metadata)%BANK))
                out.write(strips)
                out.write(palettes)
                out.write(materials.cold)
                out.write(bytes(-len(materials.cold)%2048))
                out.seek(directory)
                out.write(info)
                struct.pack_into('<8s4I', header, 24, b'MSHQ640B', old, directory, textures, zlib.crc32(info))
                struct.pack_into('<4I',header,48,count,parts,len(strips),len(materials.hot))
                # Space after the existing bank plans is not guaranteed. Embed
                # the metadata checksum in the padding after the nibble directory.
                out.seek(directory+INFO_BYTES)
                out.write(struct.pack('<5I',zlib.crc32(metadata),len(materials.cold),pal_count,var_count,len(palettes)))
                if palette_page == 16384:
                    out.write(b'MSPAL16\0')
                struct.pack_into('<I', header, 20, zlib.crc32(header))
                out.seek(0)
                out.write(header)
            temp.replace(target)
        finally:
            temp.unlink(missing_ok=True)
