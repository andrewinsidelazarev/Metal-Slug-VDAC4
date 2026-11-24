"""Статистика загружаемых секторов DAT и список сектров для закрепления в ОЗУ Evo.

Сценарии ПК (игровой 19000 кадров и автоигра 120000 кадров) исполняют тот же
рендер и тот же страничный кэш ПЗУ, что ESP. Записываются:
- каждый сектор (512 байт) DAT, данные которого понадобились при построении
  текстуры (графика C4/FIX);
- каждая страница ПЗУ программы, прочитанная при промахе кэша ESP.
Все использованные страницы ПЗУ закрепляются целиком; остальной бюджет
занимают секторы графики в порядке убывания числа загрузок.
Результат: build/assets/hot-sectors.json — абсолютные номера секторов DAT.
"""
import argparse, json, os, subprocess
from pathlib import Path
import numpy as np
from prepare_roms import ROOT

TMP = Path(os.environ.get('MS_TMP', r'E:\zx\cache\tmp\mslug-hot'))
SCENARIOS = [('play', 'third_party/metalslug/tests/play_long.txt', 19000),
             ('auto', 'build/autoplay-right.txt', 120000)]


def run(exe, frames, scenario, env):
    full = os.environ.copy(); full.update(env)
    subprocess.run([str(ROOT / 'build/native/Release' / exe), '--headless', '--rom-path', 'build/roms', '--frames', str(frames),
                    '--input', scenario], cwd=ROOT, env=full, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--budget', type=int, default=2560 * 1024, help='bytes of DAT pinned in Evo RAM')
    parser.add_argument('--reuse', action='store_true', help='reuse traces already recorded in the temp folder')
    args = parser.parse_args()
    TMP.mkdir(parents=True, exist_ok=True)
    sections = json.loads((ROOT / 'build/assets/MSLUG.json').read_text())['sections']
    prom = sections['PROM']['offset']
    for name, scenario, frames in SCENARIOS:
        graphics, program = TMP / f'sectors-{name}.bin', TMP / f'prom-{name}.bin'
        if not (args.reuse and graphics.exists()):
            run('mslug_nat_host.exe', frames, scenario, {'MS_GPU_SEQUENCE': f'900:{frames - 1}', 'MS_GPU_BLOCKS': '128',
                'MS_GPU_DUMP': str(TMP / 'gpu'), 'MS_SECTOR_TRACE': str(graphics)})
        if not (args.reuse and program.exists()):
            run('mslug_module_native.exe', frames, scenario, {'MS_PROM_SLOTS': '256', 'MS_PROM_TRACE': str(program)})
    # Графика: подряд идущие обращения к одному сектору — одна загрузка.
    loads = {}
    for name, _, _ in SCENARIOS:
        s = np.fromfile(TMP / f'sectors-{name}.bin', dtype=np.uint32)
        keep = np.ones(len(s), bool); keep[1:] = s[1:] != s[:-1]
        u, c = np.unique(s[keep], return_counts=True)
        for sector, count in zip(u.tolist(), c.tolist()): loads[sector] = loads.get(sector, 0) + count
    pages = set()
    for name, _, _ in SCENARIOS:
        a = np.fromfile(TMP / f'prom-{name}.bin', dtype=np.uint32).reshape(-1, 2)
        for offset, size in a.tolist():
            for sector in range((prom + offset) // 512, (prom + offset + size + 511) // 512): pages.add(sector)
    budget = args.budget // 512
    chosen = set(pages)
    ranked = sorted(loads, key=lambda s: -loads[s])
    total = sum(loads.values()); covered = 0
    for sector in ranked:
        if len(chosen) >= budget: break
        if sector not in chosen: chosen.add(sector)
        covered += loads[sector]
    result = {'sectors': sorted(chosen), 'bytes': len(chosen) * 512, 'program_sectors': len(pages),
              'graphics_sectors': len(chosen) - len(pages), 'graphics_distinct': len(loads),
              'graphics_load_coverage': round(covered / total, 5) if total else 1.0,
              'scenarios': [s[0] for s in SCENARIOS], 'budget': args.budget}
    (ROOT / 'build/assets/hot-sectors.json').write_text(json.dumps(result) + '\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'sectors'}))


if __name__ == '__main__':
    main()
