; Папка игры. Сначала та, из которой Wild Commander запустил этот SPG (путь его
; активной панели), затем /GAMES/VDAC4/Metal Slug. FAT32_FIND поддерживает
; длинные имена: короткий псевдоним METALS~1 не угадываем. Ищутся только
; компоненты этих путей, каталоги остальных игр вообще не открываются.
LocateInstalledGame:
        call ScanGeometry
        jr nz,.io_error
        ; Папка запуска подходит, только если в ней есть оба файла игры.
        call WcPathDir
        jr c,.fixed
        call .files
        ret nc
.fixed:
        call FAT32_SET_ROOT
        jr c,.io_error
        ld hl,InstallGames
        call .enter
        ret c
        ld hl,InstallPlatform
        call .enter
        ret c
        ld hl,InstallTitle
        call .enter
        ret c
.files:
        ld hl,ElfSpec
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_elf
        ld hl,WadFull
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_dat
        ; TLSTCAT принимает адрес результата в DE, не в HL.
        ld de,GameDir
        call FAT32_GET_DIR_CLUSTER
        or a
        ret
.enter:
        call FAT32_FIND
        jr c,.io_error
        jr z,.missing_dir
        call FAT32_SET_DIR
        jr nz,.io_error
        or a
        ret
.missing_dir:
        ld hl,InstallMissing
        jr .not_found
.missing_elf:
        ld hl,MsgMissingElf
        jr .not_found
.missing_dat:
        ld hl,MsgMissingWad
.not_found:
        ld (BootMessage),hl
        ld a,#F1
        scf
        ret
.io_error:
        ld hl,MsgReadError
        ld (BootMessage),hl
        or a
        jr nz,.failed
        ld a,#E1
.failed:
        scf
        ret

; Путь активной панели WC в странице #F7 (WC держит её, пока работает SPG):
; #1000 — левая панель, #2000 — правая, #1FFC — активная ('A' или 'B').
; Путь вида "N:\папка\папка\", конец — #FF; N не важен, читается карта Evo.
; Путь копируется в PutBuf (до выгрузки модулей он свободен), каждый
; компонент — в PutBuf+256 как имя каталога для FAT32_FIND.
; Выход: NC — текущий каталог FAT32 = папка запуска; C — пути нет или он не проходится.
WC_PATH_PAGE equ #F7
WcPathDir:
        ld a,(WC_PAGE3)
        push af
        ld a,WC_PATH_PAGE
        call FastMap
        ld a,(#C000+#1FFC)
        ld hl,#C000+#1000
        cp 'A'
        jr z,.panel
        ld hl,#C000+#2000
        cp 'B'
        jr nz,.none
.panel:
        inc hl
        ld a,(hl)
        cp ':'
        jr nz,.none
        inc hl
        ld a,(hl)
        cp '\'
        jr nz,.none
        inc hl
        ld de,PutBuf
        ld bc,255
.copy:
        ; cp — до ldi: ldi оставляет Z и C, но пишет P/V (счётчик BC).
        ld a,(hl)
        cp #FF
        ldi
        jr z,.copied
        jp pe,.copy
.none:
        scf
.copied:
        ; Окно #C000 — на прежнюю страницу, флаг результата сохраняется.
        pop hl
        push af
        ld a,h
        call FastMap
        pop af
        ret c
        call FAT32_SET_ROOT
        ret c
        ld hl,PutBuf
.component:
        ld a,(hl)
        cp #FF
        ret z
        ld de,PutBuf+256
        ld a,#10
        ld (de),a
        inc de
.name:
        ld a,(hl)
        cp #FF
        jr z,.named
        inc hl
        cp '\'
        jr z,.named
        ld (de),a
        inc de
        jr .name
.named:
        xor a
        ld (de),a
        push hl
        ld hl,PutBuf+256
        call FAT32_FIND
        jr c,.fail
        jr z,.fail
        call FAT32_SET_DIR
        jr nz,.fail
        pop hl
        jr .component
.fail:
        pop hl
        scf
        ret

InstallGames: db #10,"GAMES",0
InstallPlatform: db #10,"VDAC4",0
InstallTitle: db #10,"Metal Slug",0
; Шрифт экрана ошибок: буквы, цифры, ':' и '-'; прочие знаки — точкой, '_' не рисуется.
; Строка экрана — 30 знаков: первая добита пробелами, чтобы перенос был между словами.
InstallMissing: db "NO MSLUG.ELF AND MSLUG.DAT    NEXT TO THE SPG",0
