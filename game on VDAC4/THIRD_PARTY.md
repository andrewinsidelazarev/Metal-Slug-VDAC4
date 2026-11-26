# Происхождение

Собственные инструменты адаптации, асинхронный кэш и управление — MIT (`LICENSE`).

| Компонент | Источник и использование | Лицензия |
| --- | --- | --- |
| metalslug | https://github.com/sp00nznet/metalslug — описание NGH-201, сценарий проверки, проверочный main | MIT |
| neogeorecomp | https://github.com/sp00nznet/neogeorecomp — декодер/эмиттер 68000, модель платы и эталонный стенд | MIT |
| Musashi | https://github.com/kstenerud/Musashi — эталон 68000 и дизассемблер | Уведомление MIT в исходниках |
| superzazu/z80 | https://github.com/superzazu/z80 — звуковой Z80 на ПК и ESP | MIT |
| ymfm | https://github.com/aaronsgiles/ymfm — YM2610 на ПК и ESP | BSD-3-Clause |
| VDAC4 ABI | https://github.com/andrewinsidelazarev/VDAC4 — `zm_app.h`, локальная версия из SDK R-Type | MIT, копия в `third_party/vdac4_sdk/LICENSE` |
| PCM normalization | `zm_level.h` из SDK R-Type VDAC4: общий нормализатор TRACKER/OPL, используется без изменения алгоритма | SDK MIT, `third_party/vdac4_sdk/LICENSE` |
| libfoxenflac | Andreas Stöckel; потоковый FLAC-декодер из R-Type VDAC4, локально инициализированы временные значения для GCC 15 | LGPL-2.1-or-later, `third_party/foxen_flac/LICENSE` |
| em_inflate | Emmanuel Marty; вариант R-Type VDAC4 со статическими таблицами и выровненным CRC, `third_party/em_inflate/` | zlib; уведомления в исходнике |
| HQ assets | xBRZ 1.9, офлайн-инструмент из R-Type VDAC2; xBRZ6 → Lanczos и сохранение индексов исходных перьев | GPL-3.0 для xBRZ; отдельный инструмент ПК, исходники и COPYING в локальном архиве R-Type |
| Z80 launcher | Локальный R-Type VDAC4, происходящий от DOOM VDAC4; адаптирован в `launcher/` | GPL-2.0-or-later, `licenses/GPL-2.0.txt` |
| FAT32 driver | Копия драйвера из того же R-Type, `launcher/fat32/` | MIT, `launcher/fat32/LICENSE` |

Версии внешних исходников закреплены в `sources.lock.json` и их git-submodules.
`tools/fetch_sources.ps1` восстанавливает checkout и накладывает локальный патч
`patches/neogeorecomp-vdac4.patch`: упорядоченное чтение слов и исключение
счётчика проверочного стенда из целевого кода. Уведомления исходников сохранены.

Из R-Type VDAC4 использованы архитектурные идеи: однократная генерация команд
по страницам ROM, сверка с эталоном, ограниченный блочный кэш и защита поколений
кадров. Его исходники не изменялись; загрузчик скопирован и изменён только
здесь. V30-декодер и
код игры R-Type в этот проект не скопированы.

YMFM применяется только инструментом оцифровки на ПК. Целевой ELF не содержит
синтезатора; звук — заранее записанные дорожки в IMA ADPCM и нормализатор. Исходный Z80-драйвер
сохранён для команд, таймеров и ответов 68000; флаги окончания ADPCM считаются
по времени, без декодирования ADPCM в звук на плате.

Данные Metal Slug и Neo Geo принадлежат их правообладателям. Локальные ROM,
производный переведённый код, изображения игры и DAT не входят в исходный пакет.
