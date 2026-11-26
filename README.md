# Metal Slug для ZX Evolution + VDAC4

![Экран загрузки Metal Slug на VDAC4](docs/loading.png)

**Metal Slug** (SNK / Nazca, 1996) — аркадный боевик для Neo Geo: солдат
Марко бежит, стреляет, кидает гранаты, освобождает пленных и забирается в
танк SV-001. Здесь игра перенесена на компьютер **ZX Evolution** с платой
**VDAC4**.

Процессор 68000 не эмулируется. Код игры разобран и переведён сначала в Python,
затем в C++ и работает на ESP32-S3 как обычная программа. Графика и звук
заранее подготовлены на ПК из ПЗУ игры.

Статьи об игре на сайте [ZX-Evolution Global](https://zx-evolution.com/):

- [Metal Slug для ZX Evolution / VDAC4](https://zx-evolution.com/our-products/metal-slug-vdac4/) — на русском;
- [Metal Slug for ZX Evolution / VDAC4](https://zx-evolution.com/en/our-products-en/metal-slug-vdac4-en/) — in English.

## Железо

| часть | что делает в игре |
|---|---|
| ZX Evolution (TS-Config, Z80) | загрузчик `_MSLUG.SPG`: заставка с полосой загрузки, затем чтение SD-карты по запросам ESP32-S3: сжатая графика уходит прямо в эмулятор FT812, остальные данные — в ESP32-S3 |
| VDAC4: ESP32-S3 | логика игры (переведённый код 68000), смешение звука, список отрисовки для каждого кадра |
| VDAC4: эмулятор видеоконтроллера FT812 (Tang Nano 20K и BL616) | распаковывает графику прямо в свою видеопамять и рисует картинку; видеорежим и в заставке, и в игре — 1024×768 |

Графика лежит в `MSLUG.DAT` банками, сжатыми zlib; звук — в IMA ADPCM, 44,1 кГц.

Проверено на прошивке VDAC4 `vdac4-0.1.175`, эмулятор FT812 — версии 1.45 и новее.

## Установка

Файлы игры лежат на SD-карте в папке `/GAMES/VDAC4/Metal Slug/`:
`_MSLUG.SPG`, `MSLUG.ELF`, `MSCODE0.ELF` … `MSCODE4.ELF`, `MSLUG.DAT`.
Запуск — `_MSLUG.SPG` из Wild Commander.

Готовых файлов в репозитории нет: `MSLUG.DAT` и `MSCODE*.ELF` сделаны из ПЗУ
игры, а оно принадлежит правообладателю. Их собирают из своего набора ПЗУ
(набор MAME `mslug`) — см. [game on VDAC4](game%20on%20VDAC4/README.md).

## Управление

Клавиатура PS/2 или джойстик Kempston.

| клавиша | джойстик | действие |
|---|---|---|
| стрелки или Q / A / O / P | направления | движение, прицел вверх и вниз, выбор в меню |
| Z, Пробел, Enter | огонь | выстрел; вне игры — старт |
| X, правый Alt | вторая кнопка | прыжок |
| C, M | третья кнопка | граната |
| Esc | | пауза |
| F12 | | выход из игры |

В меню OPTION, кроме сложности и числа жизней, есть громкость музыки (MUSIC) и
эффектов (SFX) от 0 до 10.

## Состояние

Игра проходит заставку и миссию 1. Логика идёт с частотой 59 кадров/с. Вывод
картинки на плате — в среднем 52 кадра/с, в самых тяжёлых сценах (босс,
большие взрывы) он проседает до 28–41 кадра/с. Цель — 59 кадров/с без потерь в
картинке.

## Что в репозитории

| папка | что это |
|---|---|
| [game on Python](game%20on%20Python/README.md) | игра, переведённая из кода 68000 в Python, — первый шаг и эталон для проверки |
| [game on VDAC4](game%20on%20VDAC4/README.md) | версия для ZX Evolution + VDAC4: перевод в C++, приложение ESP32-S3, загрузчик Z80, подготовка графики и звука |

## Спасибо

Без этих проектов работы бы не было:

- [sp00nznet/metalslug](https://github.com/sp00nznet/metalslug) — описание
  платы и игры NGH-201, сценарий проверки;
- [sp00nznet/neogeorecomp](https://github.com/sp00nznet/neogeorecomp) — разбор
  кода 68000 (m68krecomp), из которого получен перевод игры, модель платы Neo Geo
  и эталонный стенд;
- [kstenerud/Musashi](https://github.com/kstenerud/Musashi) — эталонный 68000 и
  дизассемблер для сверки перевода;
- [superzazu/z80](https://github.com/superzazu/z80) — звуковой процессор Z80;
- [aaronsgiles/ymfm](https://github.com/aaronsgiles/ymfm) — звуковая микросхема
  YM2610, через неё на ПК записаны музыка и эффекты;
- [MAME](https://github.com/mamedev/mame) — описание наборов ПЗУ, по нему
  проверяются файлы игры;
- [astoeckel/libfoxenflac](https://github.com/astoeckel/libfoxenflac) —
  потоковый декодер FLAC;
- [emmanuel-marty/em_inflate](https://github.com/emmanuel-marty/em_inflate) —
  распаковка zlib;
- [Opus, opusfile, libogg, speexdsp](https://xiph.org/) — декодер Opus и
  передискретизация;
- [ESP-IDF](https://github.com/espressif/esp-idf) — среда сборки ESP32-S3.

Подробности о стороннем коде и лицензиях — в
[THIRD_PARTY.md](game%20on%20VDAC4/THIRD_PARTY.md).

Metal Slug и Neo Geo принадлежат их правообладателям (SNK). Репозиторий содержит
только собственный код переноса и инструменты; ПЗУ, графика, звук и
переведённый код игры в него не входят.
