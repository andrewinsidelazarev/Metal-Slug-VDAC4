; Codex: сообщения загрузчика своим шрифтом, без ожидания шрифтов ESP и без буферов SD.
; SPDX-License-Identifier: GPL-2.0-or-later
        INCLUDE "ft_spi.asm"
ChooseWad:
        ld hl,WadFull
        jp FindWad
FtScreen_Start:
        ld bc,#00AF
        ld a,4
        out (c),a
        ld bc,#6800
        call FtCmd
        ld bc,#4400
        call FtCmd
        ld bc,#4100
        call FtCmd
        ld bc,#61C8
        call FtCmd
        ld bc,0
        call FtCmd
        ld hl,300
.wait:
        push hl
        ld bc,5000
        call FtDelay
        ld a,#30
        ld de,#2000
        call FtRd32
        pop hl
        ld a,(FtBuf)
        cp #7C
        jr z,.ready
        dec hl
        ld a,h
        or l
        jr nz,.wait
        xor a
        ld (FtOk),a
        ret
.ready:
        ld hl,FtModeTab
.mode:
        ld e,(hl)
        inc hl
        ld d,(hl)
        inc hl
        ld a,d
        or e
        jr z,.font
        ld c,(hl)
        inc hl
        ld b,(hl)
        inc hl
        push hl
        ld h,b
        ld l,c
        call FtWrReg
        pop hl
        jr .mode
.font:
        call SplashUpload
        ld a,1
        ld (FtOk),a
        jp FtLoading
FtProgress:
        ld de,(SplashFill)
        or a
        sbc hl,de
        ret c
        add hl,de
        ld (SplashFill),hl
        jp SplashDraw
; Клод: доли полосы по реальному времени этапов на плате (журнал 9FB12902):
; MSCODEn — ~5 с ожидания ответа ESP на запрос, ~13,6 с передачи 1 МБ,
; ~0,4 с связывания; MSLUG.ELF — ~2 с. Всего 368 делений, ESP продолжает
; с FT_AT_LINKED (target/esp/main/port.h, MS_LOAD_LINKED).
; Строка таблицы: dw начало этапа, db деления до ответа на запрос, db деления передачи.
FtModuleTable:
        dw 3
        db 1,7
        dw 11
        db 19,49
        dw 81
        db 19,49
        dw 151
        db 19,49
        dw 221
        db 19,49
; Выход: HL = начало этапа текущего модуля, B = доля запроса, C = доля передачи.
FtModuleEntry:
        ld a,(CodeModule)
        call FtModuleRank
        add a,a
        add a,a                 ; A = ранг * 4 (размер строки)
        ld e,a
        ld d,0
        ld hl,FtModuleTable
        add hl,de
        ld e,(hl)
        inc hl
        ld d,(hl)               ; DE = начало этапа
        inc hl
        ld b,(hl)               ; B = деления до ответа на запрос
        inc hl
        ld c,(hl)               ; C = деления передачи
        ex de,hl
        ret
FtModuleBase:
        call FtModuleEntry
        jp FtProgress
FtModuleQuery:
        ; ESP ответил на запрос модуля: ожидание позади.
        call FtModuleEntry
        ld e,b
        ld d,0
        add hl,de
        jp FtProgress
FtModuleEnd:
        ; Передача и проверка модуля закончены; связывание — до начала следующего.
        call FtModuleEntry
        ld a,b
        add a,c
        ld e,a
        ld d,0
        add hl,de
        jp FtProgress
FtModuleRank:
        inc a
        cp 5
        ret c
        xor a
        ret
; HL = A * C (8x8 бит, сдвиг-сложение от старшего бита). Портит B, DE.
FtMul:
        ld hl,0
        ld d,0
        ld e,c
        ld b,8
.bit:   add hl,hl
        rla
        jr nc,.next
        add hl,de
.next:  djnz .bit
        ret
FtUpload:
        ; Доля переданного ELF в Q8. Размер меньше 16 МиБ, поэтому
        ; после деления на 256 оба аргумента помещаются в 16 бит.
        ld hl,(Offset+1)
        ld de,(ElfSize+1)
        ld a,d
        or e
        ret z
        or a
        sbc hl,de
        ld a,255
        jr nc,.ratio
        add hl,de
        xor a
        ld b,8
.bit:
        add hl,hl
        or a
        sbc hl,de
        jr nc,.one
        add hl,de
        scf
        ccf
        jr .next
.one:
        scf
.next:
        rla
        djnz .bit
.ratio:
        ; Полоса = начало + доля запроса + доля * деления передачи / 256.
        push af
        call FtModuleEntry
        ld a,b
        add a,l
        ld l,a
        jr nc,.carry
        inc h
.carry:
        pop af
        push hl
        call FtMul
        ld e,h
        ld d,0
        pop hl
        add hl,de
        jp FtProgress
FtTick:
        ret
FtHandover:
        xor a
        ld (FtOk),a
        ret
FT_AT_MOUNT equ 2
FT_AT_LINKED equ 291
FtGap: db 0
FtLoading:
        ld a,(FtOk)
        or a
        ret z
        ld a,(BootError)
        or a
        ret nz
        ld a,(BootStage)
        ld b,a
        ld a,(FtLastStage)
        cp b
        ret z
        ld a,b
        ld (FtLastStage),a
        ld a,(BootStage)
        cp 6
        jr c,.early
        cp 12
        ret c
.early:
        dec a
        cp 12
        ret nc
        add a,a
        ld e,a
        ld d,0
        ld hl,SplashStages
        add hl,de
        ld e,(hl)
        inc hl
        ld d,(hl)
        ex de,hl
        jp FtProgress
FtError:
        ld a,(FtOk)
        or a
        ret z
        ; An ESP watchdog may bypass normal game-canvas teardown.
        ld de,#2034
        ld hl,1024
        call FtWrReg
        ld de,#2048
        ld hl,768
        call FtWrReg
        ; Экран уже составлен ShowBootError в RAM Evo. Преобразуем
        ; нелинейные строки Spectrum в один L1-битмап. FT получает только
        ; фиксированный список команд: текст не становится его командами
        ; или адресами глифов. Страница #20 и буфер E000..F7FF свободны
        ; после остановки файлового сервиса; страницу путей WC #F7 не трогаем.
        ld bc,#13AF
        ld a,#20
        out (c),a
        ld de,#E000
        xor a
.row:
        push af
        ld c,a
        and 7
        ld h,a
        ld a,c
        and #C0
        rrca
        rrca
        rrca
        or h
        or #C0
        ld h,a
        ld a,c
        and #38
        rlca
        rlca
        ld l,a
        ld bc,32
        ldir
        pop af
        inc a
        cp 192
        jr c,.row
        ld a,7
        ld de,0
        ld hl,#E000
        ld bc,6144
        call FtWrite
        ld a,#30
        ld de,0
        ld hl,FtErrorDl
        ld bc,FtErrorDlEnd-FtErrorDl
        call FtWrite
        ld de,#2054
        ld hl,2
        jp FtWrReg
FtErrorDl:
        dd #020A1020,#1B000000,#1C400300,#26000007
        dd #04FFFFFF,#100000FF,#09000700,#0B000014,#27000004
        dd #05000000,#06000000,#01070000,#070840C0,#28000000
        dd #08000100,#29000009
        dd #15000040,#16000000,#17000000,#18000000,#19000040,#1A000000
        dd #1F000001,#40000000,#21000000,0
FtErrorDlEnd:
AsciiHex:
        push af
        rrca
        rrca
        rrca
        rrca
        call .digit
        inc hl
        pop af
.digit:
        and 15
        add a,'0'
        cp '9'+1
        jr c,.put
        add a,7
.put:
        ld (hl),a
        ret
; Codex: PATH_GET — только чтение; штатный обработчик пишет имя запроса в журнал ESP.
; MSLUG-Esscc кодирует этап и отказ, не создаёт записей path.cfg. При обрыве LINK
; остаются экран и пассивный FT_SEEN, доставить сообщение отключённой ESP невозможно.
LogBootError:
        ld a,(BootStage)
        ld hl,ErrorQuery+11
        call AsciiHex
        ld a,(BootError)
        ld hl,ErrorQuery+13
        call AsciiHex
        ld hl,ErrorQuery
        ld bc,ErrorQueryEnd-ErrorQuery
        ld a,#2A
        jp Proto_Send
ErrorQuery: dd 0
        db "MSLUG-E0000",0
ErrorQueryEnd:
ErrorLine: db "STAGE 00 CODE 00",0
TimeoutLine: db "ESP RESPONSE TIMEOUT",0
SplashStages: dw 0,0,1,2,3,3,3,3,3,3,3,291
        INCLUDE "splash.asm"
FtOk: db 0
FtLastStage: db 0
FtBuf: ds 4
