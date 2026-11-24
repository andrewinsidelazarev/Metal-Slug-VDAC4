"""Read captured native display plans without guessing C structure padding."""
import ctypes as C

class Strip(C.Structure):
    _fields_=[('next',C.c_uint16),('palette',C.c_uint16),('x',C.c_int16),('y',C.c_uint8),('width',C.c_uint8),('height',C.c_uint8),('reserved',C.c_uint8),('rows',C.c_uint32*64),('row_palettes',C.c_uint16*64)]

class Fix(C.Structure):
    _fields_=[('cells',C.c_uint16*40),('palettes',C.c_uint16*16),('bios',C.c_uint8),('reserved',C.c_uint8)]

class Plan(C.Structure):
    _fields_=[('palettes',(C.c_uint32*16)*1024),('strips',Strip*512),('fix',Fix*224),('backdrop',C.c_uint32*224),('first',C.c_uint16*381),('last',C.c_uint16*381),('palette_ids',C.c_uint16*512),('roots',C.c_uint16*381),('owners',C.c_uint32*381),('writers',C.c_uint32*381),('palette_serials',C.c_uint32*512),('strip_count',C.c_uint16),('palette_count',C.c_uint16),('failed',C.c_uint8)]

def read(path):
    raw=path.read_bytes()
    if len(raw)!=C.sizeof(Plan):raise ValueError(f'Capture needs rebuilding: {path}, {len(raw)} != {C.sizeof(Plan)}')
    return Plan.from_buffer_copy(raw)

def sprite_strips(plan,sprite):
    at=plan.first[sprite]
    while at!=65535:
        strip=plan.strips[at];yield strip;at=strip.next
