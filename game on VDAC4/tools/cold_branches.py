"""Редкие ветки для lift_cpp.py --cold: из профиля ветвей ms_host -> build/cold-branches.txt.

Профиль снимается так:
  python tools/lift_cpp.py --profile --out <папка>     (счётчик в начале каждой ветки if/else
                                                         и каждой функции, ключи в ms_prof_keys.txt)
  ms_host со сценарием игры и без ввода (заставка), MS_PROF_OUT=<файл счётчиков>
  python tools/cold_branches.py <ms_prof_keys.txt> <счётчики> [<счётчики> ...]

В файл попадают функции, которые исполнялись (строка «имя -1 F»), и их редкие ветки: ветка
исполнялась не чаще RARE входов в функцию (счётчики всех прогонов складываются, так что
ветка, горячая хоть в игре, хоть в заставке, остаётся на месте). lift_cpp.py выносит такие
ветки в конец функции; смысл кода от этого не меняется, поэтому устаревший профиль портит
только раскладку, но не игру.
"""
import sys
from prepare_roms import ROOT

RARE = 0.02


def main():
    keys = open(sys.argv[1], encoding='ascii').read().split('\n')
    keys = [k for k in keys if k]
    total = [0] * len(keys)
    for path in sys.argv[2:]:
        counts = [int(x) for x in open(path, encoding='ascii').read().split()]
        if len(counts) != len(keys):
            raise SystemExit(f'{path}: {len(counts)} счётчиков, ключей {len(keys)}')
        total = [a + b for a, b in zip(total, counts)]
    entries = {k.split()[0]: n for k, n in zip(keys, total) if k.endswith(' F') and n}
    cold = [k for k, n in zip(keys, total)
            if not k.endswith(' F') and k.split()[0] in entries and n <= RARE * entries[k.split()[0]]]
    out = ROOT / 'build/cold-branches.txt'
    lines = [f'# Ветки if, исполнявшиеся не чаще {RARE:.0%} входов в функцию в профиле ms_host '
             '(tools/cold_branches.py): «функция номер_if T|E»']
    lines += sorted(f'{f} -1 F' for f in entries) + cold
    out.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    arms = sum(1 for k in keys if not k.endswith(' F') and k.split()[0] in entries)
    never = sum(1 for k in cold if not total[keys.index(k)])
    print(f'функций исполнялось {len(entries)}, веток в них {arms}, редких {len(cold)} (из них ни разу: {never}) -> {out}')


if __name__ == '__main__':
    main()
