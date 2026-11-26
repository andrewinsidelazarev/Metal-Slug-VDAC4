"""Модули кода игры для VDAC4: build/cpp (tools/lift_cpp.py) -> build/esp/MSCODE0..3.ELF.

Каждый модуль — свои 8 файлов кода, ms_regK.cpp (вход app_main, запись своих
функций в общую таблицу ms_funcs) и локальная часть среды cpp/ms_rt.cpp.
Всё остальное модуль берёт у приложения через RtApi (cpp/ms_rt.h).
"""
import base64
import concurrent.futures
import hashlib
import os
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BIN = Path('E:/zx/esp/.espressif/tools/xtensa-esp-elf/esp-15.2.0_20251204/xtensa-esp-elf/bin')
GEN = ROOT / 'build/cpp'
OBJ = ROOT / 'build/cpp_xtensa'
OUT = ROOT / 'build/esp'
MODULES = 4
FILES = 32
CHECK = 'E:/zx/R-Type VDAC4/Source/Tools/vdac4_check_symbols.py'
PY = 'C:/Users/andre/.cache/codex-runtimes/codex-primary-runtime/dependencies/python/python.exe'

# Без -fPIC: с ним GCC для Xtensa вызывает функцию из другого файла (rb/rw/wb…, функции
# игры соседних файлов) только через адрес в регистре (l32r из пула литералов + callx8),
# и компоновщик такой вызов не сокращает. Без него каждый вызов — call8: ассемблер
# (-mlongcalls) удлиняет его, а ld снова делает прямым, если цель в пределах ±512 КБ.
# Код модуля -6%, l32r -27%, а кэш команд ESP32-S3 — узкое место логики. Модуль по-прежнему
# -shared со всеми символами hidden: перемещения те же R_XTENSA_RELATIVE. ld не берёт
# перемещений в .rodata, поэтому без таблиц переходов (-fno-jump-tables), а наборы меток
# lift_cpp.py пишет в записываемые данные.
FLAGS = ['-Os', '-std=gnu++20', '-mlongcalls', '-fno-jump-tables', '-fvisibility=hidden', '-fdata-sections',
         '-ffunction-sections', '-fno-exceptions', '-fno-rtti', '-fno-threadsafe-statics',
         '-fno-asynchronous-unwind-tables', '-fno-use-cxa-atexit', '-DMS_MODULE', '-DNDEBUG',
         '-Wno-unused-label', '-Wno-unused-variable', '-Wno-unused-but-set-variable',
         '-I' + str(ROOT / 'cpp'), '-I' + str(GEN)]
C_FLAGS = ['-O2', '-mlongcalls', '-fno-jump-tables', '-fvisibility=hidden', '-ffunction-sections', '-fno-expensive-optimizations']


def compile_one(src, obj):
    flags = FLAGS if src.suffix == '.cpp' else C_FLAGS
    common = (ROOT / 'cpp/ms_rt.h').read_bytes() + b''.join(p.read_bytes() for p in sorted(GEN.glob('ms_mod*.h')))
    source = src.read_bytes()
    if b'#include "ms_palette_fade.h"' in source:
        common += (ROOT / 'cpp/ms_palette_fade.h').read_bytes()
    digest = hashlib.sha256(source + common + str(flags).encode()).hexdigest()
    stamp = obj.with_suffix('.sha256')
    if obj.exists() and stamp.exists() and stamp.read_text() == digest:
        return
    cc = 'xtensa-esp32s3-elf-g++.exe' if src.suffix == '.cpp' else 'xtensa-esp32s3-elf-gcc.exe'
    r = subprocess.run([str(BIN / cc), *flags, '-c', str(src), '-o', str(obj)],
                       capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f'{src.name}\n{r.stderr}')
    stamp.write_text(digest)
    print(src.name, flush=True)


def text_bytes(elf):
    """Размер секции .text ELF32."""
    import struct
    raw = elf.read_bytes()
    offset = struct.unpack_from('<I', raw, 32)[0]
    size, count, names = struct.unpack_from('<HHH', raw, 46)
    headers = [struct.unpack_from('<10I', raw, offset + i * size) for i in range(count)]
    table = raw[headers[names][4]:headers[names][4] + headers[names][5]]
    for h in headers:
        if table[h[0]:].split(b'\0', 1)[0] == b'.text':
            return h[5]
    raise ValueError(f'{elf.name}: no .text')


def main():
    scratch = OBJ / 'tmp'
    scratch.mkdir(parents=True, exist_ok=True)
    os.environ['TMP'] = os.environ['TEMP'] = str(scratch)
    OUT.mkdir(parents=True, exist_ok=True)
    per = FILES // MODULES
    # Пятый модуль (lift_cpp.py: assets/cpp-iram-functions.txt) — файл ms_code_32.cpp, ms_reg4.cpp.
    modules = MODULES + (1 if (GEN / f'ms_reg{MODULES}.cpp').exists() else 0)
    files = {m: list(range(m * per, (m + 1) * per)) for m in range(MODULES)}
    if modules > MODULES:
        files[MODULES] = [FILES]
    for stale in OUT.glob('MSCODE*.ELF'):
        if int(stale.stem[6:]) >= modules:
            stale.unlink()
    jobs = []
    for m in range(modules):
        jobs += [(GEN / f'ms_code_{k:02d}.cpp', OBJ / f'ms_code_{k:02d}.o') for k in files[m]]
        jobs.append((GEN / f'ms_reg{m}.cpp', OBJ / f'ms_reg{m}.o'))
    jobs.append((ROOT / 'cpp/ms_rt.cpp', OBJ / 'ms_rt.o'))
    jobs.append((ROOT / 'cpp/ms_libgcc.c', OBJ / 'ms_libgcc.o'))
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        list(pool.map(lambda j: compile_one(*j), jobs))
    for m in range(modules):
        out = OUT / f'MSCODE{m}.ELF'
        # Среда (rb/rw/wb/rl …) и libgcc — в начале модуля, рядом с горячим кодом (lift_cpp.py
        # ставит его первым): вызовы из него укладываются в ±512 КБ, и компоновщик заменяет
        # l32r+callx8 на call8 — без загрузки адреса из пула литералов через кэш команд.
        objs = [OBJ / 'ms_rt.o', OBJ / 'ms_libgcc.o'] + [OBJ / f'ms_code_{k:02d}.o' for k in files[m]] + [OBJ / f'ms_reg{m}.o']
        subprocess.run([str(BIN / 'xtensa-esp32s3-elf-g++.exe'), '-nostdlib', '-nostartfiles', '-shared', '-e', 'app_main',
                        '-Wl,--gc-sections', '-Wl,--strip-all', '-Wl,--no-undefined', *map(str, objs), '-o', str(out)],
                       check=True)
        subprocess.run([str(BIN / 'xtensa-esp32s3-elf-strip.exe'), '--strip-unneeded', '--remove-section=.comment',
                        '--remove-section=.got.loc', '--remove-section=.dynamic', '--remove-section=.xt.lit',
                        '--remove-section=.xt.prop', '--remove-section=.xtensa.info', str(out)], check=True)
        subprocess.run([PY, CHECK, str(out)], check=True)
        print(f'{out.name}: {out.stat().st_size} байт', flush=True)
    # Загрузчик VDAC4 берёт модули по убыванию размера (место под перемещение
    # переиспользуется): порядок — в include/module_order.h до сборки приложения.
    order = sorted(range(modules), key=lambda m: -(OUT / f'MSCODE{m}.ELF').stat().st_size)
    header = ROOT / 'include/module_order.h'
    text = header.read_text(encoding='utf-8')
    new = re.sub(r'^#define MS_MODULE_BOOT_ORDER [0-9,]+$', '#define MS_MODULE_BOOT_ORDER ' + ','.join(map(str, order)),
                 text, flags=re.M)
    # MSCODE4: сколько исполняемого внутреннего ОЗУ просить у прошивки (code_ram, ABI minor 19) —
    # размер .text с запасом на выравнивание; 0 — модуля нет.
    code_ram = 0
    if modules > MODULES:
        code_ram = (text_bytes(OUT / f'MSCODE{MODULES}.ELF') + 64 + 255) & ~255
    # Имя модуля в кэше ESP — по его байтам, как у главного ELF (build_launcher.py): прошивка 0.1.171+ берёт копию
    # с флешки USB, если совпали длина и «время» не меньше, а модуль после перевода бывает той же длины с другим
    # содержимым (k18: MSCODE1/2) — старая копия давала «CODE TABLE HOLE». На карте файлы остаются MSCODEn.ELF.
    names = []
    for m in range(modules):
        digest = hashlib.sha256((OUT / f'MSCODE{m}.ELF').read_bytes()).digest()
        names.append(f'M{m}' + base64.b32encode(digest[:5]).decode('ascii')[:6] + '.ELF')
    lines = [l for l in new.split('\n') if not l.startswith(('#define MS_CODE_RAM_MODULE', '#define MS_CODE_RAM_BYTES',
                                                          '// имена модулей в кэше ESP', '#define MS_MODULE_CACHE_NAMES'))]
    while lines and not lines[-1]:
        lines.pop()
    lines += [f'#define MS_CODE_RAM_MODULE {MODULES}', f'#define MS_CODE_RAM_BYTES {code_ram}u',
              '// имена модулей в кэше ESP по номеру модуля (по их байтам)',
              '#define MS_MODULE_CACHE_NAMES ' + ','.join(f'"{n}"' for n in names), '']
    new = '\n'.join(lines)
    if new != text:
        header.write_text(new, encoding='utf-8')
    print('порядок загрузки:', order)


if __name__ == '__main__':
    main()
