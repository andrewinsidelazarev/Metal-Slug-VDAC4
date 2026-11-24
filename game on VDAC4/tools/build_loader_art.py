"""Export the approved artwork at 1024x768 and build native FT812 loader layers.

The source illustration is preserved. The artwork has no baked progress bar:
FT812 draws the metallic segmented bar and clips its fill to the real progress.
"""
from pathlib import Path
import argparse
import json
import struct
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
WIDTH, HEIGHT = 1024, 768
PALETTE, FONT = 0xC0000, 0xC0800
FIRST_PAGE = 64
UI_UP=16 # Keep the lower shadow inside a monitor's overscan-safe area.
BAR_X, BAR_Y, BAR_WIDTH, BAR_HEIGHT = 144, 716-UI_UP, 736, 16
# At 16:9 the old illustration stopped above a black footer. Stretch its
# painted 679 rows vertically across the full screen; UI remains an overlay.
ART_STEP_Y = 226 # FT812 Q8 inverse scale: 256 * 679 / 768, rounded down.
SHADOW_X, SHADOW_Y = 8, 10
LABEL_X,LABEL_Y,LABEL_PITCH,LABEL_SCALE,LABEL_SLOTS=128,670-UI_UP,18,3,24
DEFAULT_CAPTION='LOADING MSLUG.ELF'

# Five-by-seven UI glyphs. Original small font for the loader, not game ROM data.
GLYPHS = {
    'L': ('10000','10000','10000','10000','10000','10000','11111'),
    'O': ('01110','10001','10001','10001','10001','10001','01110'),
    'A': ('01110','10001','10001','11111','10001','10001','10001'),
    'D': ('11110','10001','10001','10001','10001','10001','11110'),
    'I': ('11111','00100','00100','00100','00100','00100','11111'),
    'N': ('10001','11001','11001','10101','10011','10011','10001'),
    'G': ('01110','10001','10000','10111','10001','10001','01110'),
}
GLYPHS.update({
    'B':('11110','10001','10001','11110','10001','10001','11110'),
    'C':('01111','10000','10000','10000','10000','10000','01111'),
    'E':('11111','10000','10000','11110','10000','10000','11111'),
    'F':('11111','10000','10000','11110','10000','10000','10000'),
    'H':('10001','10001','10001','11111','10001','10001','10001'),
    'J':('00111','00010','00010','00010','10010','10010','01100'),
    'K':('10001','10010','10100','11000','10100','10010','10001'),
    'M':('10001','11011','10101','10101','10001','10001','10001'),
    'P':('11110','10001','10001','11110','10000','10000','10000'),
    'Q':('01110','10001','10001','10001','10101','10010','01101'),
    'R':('11110','10001','10001','11110','10100','10010','10001'),
    'S':('01111','10000','10000','01110','00001','00001','11110'),
    'T':('11111','00100','00100','00100','00100','00100','00100'),
    'U':('10001','10001','10001','10001','10001','10001','01110'),
    'V':('10001','10001','10001','10001','10001','01010','00100'),
    'W':('10001','10001','10001','10101','10101','11011','10001'),
    'X':('10001','10001','01010','00100','01010','10001','10001'),
    'Y':('10001','10001','01010','00100','00100','00100','00100'),
    'Z':('11111','00001','00010','00100','01000','10000','11111'),
    '0':('01110','10001','10011','10101','11001','10001','01110'),
    '1':('00100','01100','00100','00100','00100','00100','01110'),
    '2':('01110','10001','00001','00010','00100','01000','11111'),
    '3':('11110','00001','00001','01110','00001','00001','11110'),
    '4':('00010','00110','01010','10010','11111','00010','00010'),
    '5':('11111','10000','10000','11110','00001','00001','11110'),
    '6':('01110','10000','10000','11110','10001','10001','01110'),
    '7':('11111','00001','00010','00100','01000','01000','01000'),
    '8':('01110','10001','10001','01110','10001','10001','01110'),
    '9':('01110','10001','10001','01111','00001','00001','01110'),
    '.':('00000','00000','00000','00000','00000','00100','00100'),
    '/':('00001','00001','00010','00100','01000','10000','10000'),
    ':':('00000','00100','00100','00000','00100','00100','00000'),
    ' ':('00000',)*7,
})


def font_bytes() -> bytes:
    result = bytearray(128 * 8)
    for char, rows in GLYPHS.items():
        for y, row in enumerate(rows):
            result[ord(char) * 8 + y] = int(row, 2) << 3
    return bytes(result)


def frame_rectangles():
    # Primitive order is shared by the preview and FT812 list.
    return [(x,y-UI_UP,w,h,color) for x,y,w,h,color in [(126, 706, 774, 42, 0x080B0A),
            (128, 708, 768, 36, 0xD6D6BD),
            (132, 712, 760, 28, 0x737B73),
            (136, 714, 752, 24, 0x182929),
            (140, 716, 744, 18, 0x080E0B),
            (130, 710, 4, 4, 0xFFFFDE), (890, 710, 4, 4, 0xFFFFDE),
            (130, 738, 4, 4, 0x44483D), (890, 738, 4, 4, 0x44483D)]]


def shadow_rectangles():
    for pad, alpha in ((6,64),(4,96),(2,144),(0,232)):
        yield 126+SHADOW_X-pad,706-UI_UP+SHADOW_Y-pad,774+pad*2,42+pad*2,alpha


def text_passes():
    yield 5,6,0,224
    for dx,dy in ((-2,-2),(0,-2),(2,-2),(-2,0),(2,0),(-2,2),(0,2),(2,2)):
        yield dx,dy,0,255
    yield 0,0,0xffffff,255


def segments(empty=False):
    for i in range(46):
        x = BAR_X + i * 16
        if empty:
            yield x, BAR_Y, 12, 16, 0x182931
            yield x, BAR_Y, 12, 2, 0x394A4A
        else:
            # Blue checker fill + steel bevel of the game's ARMOUR gauge.
            yield x, BAR_Y, 6, 8, 0x29638C
            yield x + 6, BAR_Y, 6, 8, 0x5A94AD
            yield x, BAR_Y + 8, 6, 8, 0x5A94AD
            yield x + 6, BAR_Y + 8, 6, 8, 0x29638C


def display_list() -> tuple[list[int], int, int]:
    words = []
    def emit(*values): words.extend(values)
    def vertex(x, y): emit(0x40000000 | ((x * 16) << 15) | y * 16)
    def bitmap(handle, fmt, source, stride, height, width, out_height):
        emit(0x05000000 | handle, 0x01000000 | source,
             0x07000000 | (fmt << 19) | ((stride & 1023) << 9) | (height & 511),
             0x28000000 | ((stride >> 10) << 2) | (height >> 9),
             0x08000000 | ((width & 511) << 9) | (out_height & 511),
             0x29000000 | ((width >> 9) << 2) | (out_height >> 9))
    def rect(x, y, width, height, color):
        emit(0x04000000 | color, 0x1F000009)
        vertex(x, y); vertex(x + width, y + height); emit(0x21000000)
    emit(0x02000000, 0x1B000000, 0x1C400300, 0x26000007, 0x27000004,
         0x04FFFFFF, 0x100000FF, 0x0B000014)
    bitmap(0, 16, 0, WIDTH, HEIGHT, WIDTH, HEIGHT)
    emit(0x19000000 | ART_STEP_Y, 0x2A000000 | PALETTE, 0x1F000001); vertex(0, 0); emit(0x21000000)
    emit(0x0E000008) # 0.5-pixel rectangular pen, crisp small bevels
    for x,y,width,height,alpha in shadow_rectangles():
        emit(0x10000000|alpha);rect(x,y,width,height,0)
    emit(0x100000FF)
    for values in frame_rectangles(): rect(*values)
    for values in segments(True): rect(*values)
    emit(0x1B000000 | (BAR_X << 11) | BAR_Y)
    fill_at = len(words) * 4
    emit(0x1C000000 | BAR_HEIGHT) # width is patched, 0 at the first frame
    for values in segments(): rect(*values)
    emit(0x1B000000, 0x1C400300)
    bitmap(1, 1, FONT, 1, 8, 24, 24)
    emit(0x15000055, 0x16000000, 0x17000040,
         0x18000000, 0x19000055, 0x1A000040,0x1F000001)
    text_at=len(words)+2
    for dx,dy,color,alpha in text_passes():
        emit(0x04000000|color,0x10000000|alpha)
        for i,char in enumerate(DEFAULT_CAPTION.ljust(LABEL_SLOTS)):
            emit(0x01000000|(FONT+ord(char)*8));vertex(LABEL_X+i*LABEL_PITCH+dx,LABEL_Y+dy)
    emit(0x21000000, 0)
    if len(words) > 2048: raise ValueError('Loader display list exceeds RAM_DL')
    return words, fill_at, text_at


def preview(art: Image.Image, progress: float) -> Image.Image:
    result = art.convert('RGB').transform((WIDTH,HEIGHT),Image.Transform.AFFINE,
        (1,0,0,0,ART_STEP_Y/256,0),Image.Resampling.BILINEAR)
    shade=Image.new('RGBA',result.size);shade_draw=ImageDraw.Draw(shade)
    for x,y,width,height,alpha in shadow_rectangles():
        shade_draw.rectangle((x,y,x+width-1,y+height-1),fill=(0,0,0,alpha))
    result=Image.alpha_composite(result.convert('RGBA'),shade).convert('RGB');draw=ImageDraw.Draw(result)
    def rect(x, y, width, height, color):
        rgb = (color >> 16, (color >> 8) & 255, color & 255)
        draw.rectangle((x, y, x + width - 1, y + height - 1), fill=rgb)
    for values in frame_rectangles(): rect(*values)
    for values in segments(True): rect(*values)
    end = BAR_X + round(BAR_WIDTH * max(0, min(1, progress)))
    for x, y, width, height, color in segments():
        width = min(width, end - x)
        if width > 0: rect(x, y, width, height, color)
    for dx,dy,color,alpha in text_passes():
        layer=Image.new('RGBA',result.size);d=ImageDraw.Draw(layer)
        for index,char in enumerate(DEFAULT_CAPTION):
            for y,row in enumerate(GLYPHS[char]):
                for x,value in enumerate(row):
                    if value=='1':
                        px=LABEL_X+index*LABEL_PITCH+x*LABEL_SCALE+dx;py=LABEL_Y+y*LABEL_SCALE+dy
                        d.rectangle((px,py,px+LABEL_SCALE-1,py+LABEL_SCALE-1),fill=(color>>16,(color>>8)&255,color&255,alpha))
        result=Image.alpha_composite(result.convert('RGBA'),layer).convert('RGB')
    return result


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, default=ROOT / 'assets/loader/metal-slug-loader-source.png')
    args = parser.parse_args()
    art = Image.open(args.source).convert('RGB')
    # Technical export to the user's requested display dimensions; composition is unchanged.
    art = art.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS)
    final = ROOT / 'assets/loader/metal-slug-loader-1024x768.png'
    art.save(final)
    indexed = art.quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    palette = indexed.getpalette()
    payload = bytearray(indexed.tobytes())
    payload.extend(struct.pack('<256I', *[
        0xFF000000 | (palette[i * 3] << 16) | (palette[i * 3 + 1] << 8) | palette[i * 3 + 2]
        for i in range(256)]))
    payload.extend(bytes(FONT - len(payload)))
    payload.extend(font_bytes())
    payload.extend(bytes((-len(payload)) % 16384))
    out = ROOT / 'build/launcher'; out.mkdir(parents=True, exist_ok=True)
    pages = len(payload) // 16384
    for i in range(pages): (out / f'splash_{i:02}.bin').write_bytes(payload[i * 16384:(i + 1) * 16384])
    words, fill_at, text_at = display_list()
    passes=len(list(text_passes()));text_stride=2+LABEL_SLOTS*2
    (out / 'splash.dl').write_bytes(struct.pack(f'<{len(words)}I', *words))
    (out / 'splash.inc').write_text(f'SPLASH_FILL_AT EQU {fill_at}\nSPLASH_FIRST_PAGE EQU {FIRST_PAGE}\nSPLASH_PAGE_COUNT EQU {pages}\nSPLASH_DL_SIZE EQU {len(words) * 4}\n'
        +f'SPLASH_TEXT_AT EQU {text_at*4}\nSPLASH_TEXT_STRIDE EQU {text_stride*4}\nSPLASH_TEXT_PASSES EQU {passes}\nSPLASH_TEXT_SLOTS EQU {LABEL_SLOTS}\nSPLASH_FONT_LOW EQU #{FONT&65535:04X}\n', encoding='ascii')
    (out / 'splash.h').write_text('#pragma once\n#include <stdint.h>\n'
        + f'constexpr unsigned MS_SPLASH_FILL={fill_at // 4},MS_SPLASH_TEXT={text_at},MS_SPLASH_TEXT_STRIDE={text_stride},MS_SPLASH_TEXT_PASSES={passes},MS_SPLASH_TEXT_SLOTS={LABEL_SLOTS};\nconstexpr uint32_t MS_SPLASH_FONT=0x{FONT:x};\nconstexpr uint32_t MS_SPLASH_DL[]={{\n'
        + ',\n'.join(','.join(f'0x{x:08x}u' for x in words[i:i+8]) for i in range(0,len(words),8)) + '\n};\n', encoding='ascii')
    preview(indexed.convert('RGB'), 0.5).save(out / 'loader-preview-50.png')
    preview(indexed.convert('RGB'),0.5).resize((1280,720),Image.Resampling.LANCZOS).save(out/'loader-preview-16x9.png')
    (out / 'splash.json').write_text(json.dumps({'width': WIDTH, 'height': HEIGHT,
        'format': 'PALETTED8 + ARGB8888 palette', 'bytes': len(payload), 'pages': pages,
        'first_page': FIRST_PAGE, 'dl_words': len(words), 'fill_word': fill_at // 4,
        'bar_pixels': BAR_WIDTH, 'progress_units': 368,
        'text_word':text_at,'text_stride':text_stride,'text_passes':passes,'text_slots':LABEL_SLOTS,
        'art_inverse_y_q8':ART_STEP_Y,'display_aspect':'16:9',
        'shadows':'FT812 COLOR_A rectangles + L1 glyphs; not baked into artwork'}, indent=2) + '\n', encoding='utf-8')
    print(f'Loader: {WIDTH}x{HEIGHT}, {pages} SPG pages, {len(words)} FT812 words, live segmented bar')


if __name__ == '__main__': main()
