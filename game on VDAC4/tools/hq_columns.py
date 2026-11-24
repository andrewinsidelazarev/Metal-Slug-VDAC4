"""Pack reusable HQ object columns. Locations and live palette colours are not part of a key."""
from functools import lru_cache
import struct
import zlib

import numpy as np
from pack_zcol import Recipes, X_SAMPLES, read_capture, align
from hq_materials import indexed

BANK = 32768
CAPTURE_DIRS = ('audio-scenes-20261119/scroll-native-attract',
                'audio-scenes-20261119/scroll-native-gameplay',
                'disasm-integration-20261118/candidate/captures')


def transparent_edges(lo, hi):
    """Whole native columns outside the possible alpha of either HQ pen."""
    visible = ((lo >> 4 != 0) & (lo & 15 != 0)) | ((hi >> 4 != 0) & (hi & 15 != 0))
    columns = np.flatnonzero(visible.any(axis=0))
    if not len(columns):
        return 0
    left = int(columns[0]) // 2
    right = (lo.shape[1] - 1 - int(columns[-1])) // 2
    return left << 4 | right


def compile_columns(raw, zoom, capture_root, materials):
    directory, = struct.unpack_from('<I', raw, 64+12)
    @lru_cache(maxsize=4096)
    def cell(code):
        at, = struct.unpack_from('<I', raw, directory+code*4)
        if not at:
            return np.zeros((35,32,2), dtype=np.uint8)
        length, size = struct.unpack_from('<HH', raw, at)
        if size != 2240:
            raise ValueError('HQ sprite geometry')
        return np.frombuffer(zlib.decompress(raw[at+4:at+4+length]), dtype=np.uint8).reshape(35,32,2)

    recipes = Recipes(zoom, b'')
    shapes = {}
    for folder in CAPTURE_DIRS:
        files = sorted((capture_root/folder).glob('scene-*.bin'))
        if not files:
            raise ValueError(f'Missing native scene captures in {folder}')
        for path in files:
            scene = read_capture(path, include_full_size=True)
            header = path.read_bytes()
            fields = struct.unpack_from('<16I',header)
            native=np.frombuffer(header,dtype='<u2',count=4096,offset=fields[8]+fields[12]*8192).astype(np.uint32)
            rgb=np.full(4096,0xff000000,dtype=np.uint32)
            for shift,high,low in ((16,7,14),(8,3,13),(0,-1,12)):
                c=(((native>>high if high>=0 else native<<1)&30)|((native>>low)&1))
                rgb|=((2*c+1-(native>>15))*255//63)<<shift
            rgb[::16]=0
            palettes=[tuple(map(int,row)) for row in rgb.reshape(256,16)]
            fix = np.frombuffer(header,dtype='<u2',offset=fields[4]+2*0x7000,count=40*32).reshape(40,32)
            for entry in np.unique(fix[1:39,2:30]):
                glyph=(1+fields[13],int(entry)&4095)
                materials.hot_fonts.add(glyph)
                materials.font_bindings[glyph].add(palettes[int(entry)>>12])
            for column in scene.columns:
                recipe = recipes.recipe(column, scene.phase)
                if recipe is not None:
                    bindings=shapes.setdefault(recipe,[set() for _ in range(recipe.palette_count)])
                    ids=dict.fromkeys(tile>>24 for i,tile in enumerate(column.tiles) if recipe.mask>>i&1)
                    for slot,pal in enumerate(ids):
                        bindings[slot].add(palettes[pal])

    payload = bytearray()
    offsets = {}
    index, parts = [], bytearray()
    for recipe in shapes:
        lines, mask = recipes.row_samples(recipe.rows, recipe.zy)
        tiles = dict(zip((i for i in range(32) if mask>>i&1), recipe.normalized))
        width = (recipe.zx+1)*2
        xx = np.array([2*x+i for x in X_SAMPLES[recipe.zx] for i in (0,1)])
        yy = np.arange(len(lines)*35//16)
        logical = ((yy+1)*16-1)//35
        sy = np.asarray(lines)[logical]
        sub = yy-logical*35//16
        slot = np.asarray([tiles[s//16]>>19 for s in lines])
        image = np.empty((len(yy),width,2), dtype=np.uint8)
        for tile in np.unique(sy//16):
            select = sy//16==tile
            word = tiles[tile]
            row = sy[select]%16
            rows = (row+1)*35//16-row*35//16
            destrows = (logical[select]+1)*35//16-logical[select]*35//16
            ry = row*35//16+((2*sub[select]+1)*rows//(2*destrows))
            image[select] = cell(word&0x1ffff)[(34-ry if word&(1<<18) else ry)[:,None],
                                                (31-xx if word&(1<<17) else xx)[None,:]]
        occupied = np.bitwise_or.reduceat(np.any(image,axis=(1,2)), np.arange(len(lines))*35//16)
        first = len(parts)//16
        y = 0
        while y<len(lines):
            if not occupied[y]:
                y += 1
                continue
            end = y+1
            while end<len(lines) and slot[end]==slot[y] and (end+1)*35//16-y*35//16 <= min(511,BANK//(2*width)):
                end += 1
            stop = end
            while stop>y+1 and not occupied[stop-1]:
                stop -= 1
            stripe = image[y*35//16:stop*35//16]
            lo, hi = stripe[:,:,0], stripe[:,:,1]
            opaque = np.all(((lo&15)==15)|((hi&15)==15))
            flags = 1+4*int(opaque)
            data,book = indexed(lo.astype('<u2')|(hi.astype('<u2')<<8))
            material = materials.add(book,True)
            materials.bindings[material].update(shapes[recipe][slot[y]])
            at = offsets.get(data)
            if at is None:
                at = align(len(payload), 4)
                if at%BANK+len(data)>BANK:
                    at = align(at,BANK)
                payload.extend(bytes(at-len(payload)))
                payload.extend(data)
                offsets[data] = at
            parts.extend(struct.pack('<IHH4BI', at, y, stop-y, width, slot[y], flags,
                                     transparent_edges(lo, hi), material))
            y = end
        index.append((recipe.key(), first, len(parts)//16-first))
    index.sort()
    if any(a[0]==b[0] for a,b in zip(index,index[1:])):
        raise ValueError('HQ column key collision')
    directory = b''.join(struct.pack('<6I',*key,first,count) for key,first,count in index)+parts
    payload.extend(bytes(-len(payload)%BANK))
    return directory, payload, len(index), len(parts)//16
