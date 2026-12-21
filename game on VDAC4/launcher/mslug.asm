; Codex: основа DOOM VDAC4; происхождение и лицензии — ../THIRD_PARTY.md.
; SPDX-License-Identifier: GPL-2.0-or-later




        DEVICE ZXSPECTRUM128
        DEFINE ZIFI_SPI
        IFNDEF HSD_NO_DMA
        DEFINE ZIFI_SPI_DMA
        ENDIF
        INCLUDE "fat32.inc"
        INCLUDE "filex.inc"
        INCLUDE "../build/launcher/build_id.inc"
        ORG #8000
Start:
        di
        ld sp,#BFF0
        ; Клод: старт как у DOOM VDAC4 и исправления 3, проверенных на плате: частоту задаёт
        ; заголовок SPG (Clock = 2), кэш TS-Conf (#2BAF) не включаем. Сборка 28.10 с явными
        ; 14 МГц и кэшем #06 на плате не прошла этапы 3–4 (SD, FAT32) и встала в Halt.
        ld bc,#21AF
        ld a,#0E
        out (c),a
        ld bc,#10AF
        ld a,#0F
        out (c),a
        inc b
        ld a,#0E
        out (c),a
        ld bc,#13AF
        ld a,#20
        out (c),a
        xor a
        out (#FE),a
        ld a,1
        call BootMark
        call ZiFi_Init
        jp c,Fail
        call MediaProbe

        ld a,2
        call BootMark
        call FindRunningMetalSlug
        jr c,.other_app
        ld a,(ProtoBuf+4)
        cp 2
        jr nz,.kept_app
        ; R-Type уже работает: не трогаем его ELF, PSRAM и владение FT812.
        ld a,1
        ld (AppStarted),a
        ld (ReusingApp),a
        ld bc,#00AF
        ld a,4
        out (c),a
        jp .mount
.other_app:
        call StopApp
        jp c,StopFailed
        call PrepareMemory
        jp c,StopFailed
.kept_app:

        call FtScreen_Start
.mount:
        ld a,3
        call BootMark
        ld hl,#3900
        xor a
        call FAT32_BIND
        call FAT32_DEVICE_INIT
        jp nz,Fail
        ld a,4
        call BootMark
        call FAT32_MOUNT
        jp nz,Fail
        ld hl,FT_AT_MOUNT
        call FtProgress
        ld a,5
        call BootMark
        ; Папка, из которой WC запустил SPG, иначе /GAMES/VDAC4/Metal Slug.
        ; Всю карту не обходим и от сохранённого каталога другого приложения
        ; не зависим.
        call LocateInstalledGame
        jp c,Fail
.located:
        ; Текущий ELF сохраняется, но FAT32 и файловый сервис нового SPG
        ; нужны снова: большой HQ-пак продолжает читаться во время игры.
        ld a,(ReusingApp)
        or a
        jp nz,Uploaded
        ld a,CodeModules
        ld (CodeModule),a
NextElf:
        ld hl,ElfSpec+1
        call SplashFileText
        call FtModuleBase
        ld a,6
        call BootMark
        ld hl,ElfSpec
        call FAT32_FIND
        jp c,FileFindError
        jp z,Fail
        ld (ElfSize),hl
        ld (ElfSize+2),de
        ld (Query+1),hl
        ld (Query+3),de



        ; The main ELF and the code modules have content-specific cache names
        ; (CodeCacheName). A zero FAT stamp denotes an unknown time and permits
        ; reusing that exact image. The build ID as a stamp is not an age: with
        ; the firmware's USB copy (length same, stamp not older) MSCODE1/2 of
        ; another build were reused and left a hole in the code table.
        ld hl,0
        ld (Query+5),hl
        ld (Query+7),hl
        call FastOpen
        jr z,.mapped
        ld hl,MsgReadError
        ld (BootMessage),hl
        jp Fail
.mapped:
        ; Большой ELF всегда начинается с нулевого смещения. Это состояние
        ; относится только к нему, а не к встроенному помощнику подготовки.
        ld hl,0
        ld (Offset),hl
        ld (Offset+2),hl
        ld hl,Query
        ld a,7
        call BootMark
        ld bc,QueryEnd-Query
        ld a,CMD_MOD_QUERY
        call Proto_Send
        ld a,RESP_MOD_QUERY
        ld b,16
        call WaitLong
        jp c,Fail
        call FtModuleQuery
        ld a,(ProtoBuf)
        or a
        jp z,Uploaded
        cp 1
        jp nz,QueryFailed
Upload:
        ld a,8
        call BootMark

        ld hl,(ElfSize)
        ld de,(Offset)
        or a
        sbc hl,de
        push hl
        ld hl,(ElfSize+2)
        ld de,(Offset+2)
        sbc hl,de
        ld a,h
        or l
        pop hl
        ld bc,PUT_DATA           ; legacy MOD_PUT chunk: PutBuf holds 4 + PUT_DATA
        push af
        ld a,(MediaEnabled)
        or a
        jr z,.limit
        ld bc,8192
.limit:
        pop af
        jr nz,.length
        ld a,h
        or l
        jp z,Commit
        push hl
        or a
        sbc hl,bc
        pop hl
        jr nc,.length
        ld b,h
        ld c,l
.length:
        ld (Chunk),bc
        ld (Fx+10),bc
        ld hl,(Offset)
        ld (Fx+4),hl
        ld (PutBuf),hl
        ld hl,(Offset+2)
        ld (Fx+6),hl
        ld (PutBuf+2),hl
        ld hl,PutBuf+4
        ld a,(MediaEnabled)
        or a
        jr z,.buffer
        ld a,56
        call FastMap
        ld hl,#C000
.buffer:
        ld (Fx+8),hl
        call ReadAt
        jp nz,Fail
        ld a,(MediaEnabled)
        or a
        jr z,.legacy
        call MediaModuleSend
        jp c,Fail
        ld a,32
        call FastMap
        jr .reply
.legacy:
        ld hl,PutBuf
        ld bc,(Chunk)
        inc bc
        inc bc
        inc bc
        inc bc
        ld a,CMD_MOD_PUT
        call Proto_Send
.reply:
        ld a,RESP_MOD_PUT
        ld b,16
        call WaitLong
        jp c,Fail
        ld a,(ProtoBuf)
        cp 1
        jp nz,Fail
        ld hl,(Offset)
        ld bc,(Chunk)
        add hl,bc
        ld (Offset),hl
        ld hl,(Offset+2)
        ld bc,0
        adc hl,bc
        ld (Offset+2),hl
        call FtUpload
        jp Upload
Commit:
        ld a,9
        call BootMark
        ld a,CMD_MOD_COMMIT
        call Proto_SendEmpty
        ld a,RESP_MOD_COMMIT
        ld b,64
        call WaitLong
        jp c,Fail
        ld a,(ProtoBuf)
        cp 1
        jp nz,Fail
        call FtModuleEnd
Uploaded:
        ld a,(AppStarted)
        or a
        jp z,AllUploaded
        call SplashLinkText
.load:
        call SplashDraw
        ld hl,CodeModule
        ld bc,1
        ld a,#78
        call Proto_Send
        jp c,Fail
        ld a,#F8
        ld b,64
        call WaitLong
        jp c,Fail
        ld a,(ProtoBuf)
        or a
        jr z,.load
        cp 1
        jp nz,ModuleLoadFailed
        ld a,(CodeModule)
        inc a
        ld (CodeModule),a
        cp CodeModules
        jp z,ModulesUploaded
        ld e,a
        ld d,0
        ld hl,CodeOrder
        add hl,de
        ld a,(hl)
        call CodeCacheName
        add a,'0'
        ld (ElfSpec+7),a
        jp NextElf
AllUploaded:
        ld a,10
        call BootMark
        ld bc,#00AF
        ld a,4
        out (c),a
        ld hl,MainElfName
        ld bc,QueryEnd-MainElfName
        ld a,CMD_APP_START
        call Proto_Send
        ld a,RESP_APP_START
        ld b,32
        call WaitLong
        jp c,Fail
        ld a,(ProtoBuf)
        or a
        jr z,.app_started
        ld hl,MsgStart
        cp #FE
        jr nz,.start_error
        ld hl,MsgEspMemory
.start_error:
        ld (BootMessage),hl
        jp Fail
.app_started:
        ld a,1
        ld (AppStarted),a
        call VerifyRunningMetalSlug
        jr nc,.verified
        ld hl,MsgWrongBuild
        ld (BootMessage),hl
        ld a,#FF
        jp Fail
.verified:
        xor a
        ld (CodeModule),a
        ; первый модуль — тоже по CodeOrder (порядок по убыванию размера)
        ld a,(CodeOrder)
        call CodeCacheName
        add a,'0'
        ld (CodeElfName+6),a
        ld hl,CodeElfName
        ld de,ElfSpec+1
        ld bc,12
        ldir
        jp NextElf

; A = номер модуля (сохраняется). Имя модуля в кэше ESP — «M», номер, 6 знаков по его байтам
; (build/launcher/module_names.inc, приложение открывает модуль под тем же именем) и «.ELF» —
; в Query+9. На карте файл остаётся MSCODEn.ELF.
CodeCacheName:
        push af
        ld hl,Query+9
        ld (hl),'M'
        inc hl
        add a,'0'
        ld (hl),a
        inc hl
        sub '0'
        ld e,a
        add a,a
        add a,e
        add a,a
        ld e,a
        ld d,0
        ex de,hl
        ld bc,CodeCacheNames
        add hl,bc
        ld bc,6
        ldir
        ld hl,CodeElfName+7
        ld bc,5
        ldir
        pop af
        ret
ModuleLoadFailed:
        ld a,#73
        call Proto_SendEmpty
        ld a,#F3
        ld b,8
        call WaitLong
        jp nc,AppFailed
        jp Fail
ModulesUploaded:
        ld hl,WadFull+1
        call SplashFileText
        ld hl,FT_AT_LINKED
        call FtProgress
        call SplashDraw
        call ChooseWad
        jr nz,.wad
        ld hl,MsgMissingWad
        ld (BootMessage),hl
        ld a,#F1
        jp Fail
.wad:
        call FtHandover
        ld a,11
        call BootMark
ConfigureApp:
        ld hl,WadConfig
        ld bc,(ConfigLength)
        ld a,#70
        call Proto_Send
        ld a,#F0
        ld b,8
        call WaitLong
        jp c,Fail
        ld a,(ProtoBuf)
        cp 1
        jp nz,Fail
        ld a,12
        call BootMark
Run:
        call Proto_Poll
        jr nc,.idle
        cp #F5
        call z,KeysAcknowledged
        cp #E4
        call z,ServeRead
        cp #E6
        call z,ServeGraphics
        cp #E7
        call z,ServePrefetch
        cp #E8
        call z,ServePin
        cp #F3
        jr nz,.keys
        xor a
        ld (StatusPending),a
        ld a,(ProtoBuf)
        cp #FF
        jp z,AppFailed
        cp 3
        jp z,Stop
        jr .keys
.idle:
        ; Клод: в простое сначала закрепляем раздел HOT (по ячейке за шаг).
        ld a,(FastPinLeft)
        or a
        jr z,.unpinned
        ld a,1
        ld (KeyHeartbeat),a
        ld (KeyDivider),a
        call FastPinStep
        jr .keys
.unpinned:
        ; Клод: только когда от ESP ничего нет — Z80 читает MSLUG.DAT вперёд
        ; в кольцо 2 МиБ; поток запросов подряд не задерживается.
        ld a,(FastPrefetchLeft)
        or a
        jr nz,.prefetch
        ld a,(FastAheadLeft)
        or a
        jr z,.keys
        ; Долгое чтение вперёд не должно растянуть heartbeat по числу
        ; оборотов: после него ближайший опрос обязательно отправит ввод.
        ld a,1
        ld (KeyHeartbeat),a
        ld (KeyDivider),a
        call FastIdle
        jr .keys
.prefetch:
        ld a,1
        ld (KeyHeartbeat),a
        ld (KeyDivider),a
        call FastWarmStep
.keys:
        ld hl,KeyDivider
        dec (hl)
        jr nz,Run
        ld (hl),8
        call SendKeys
        jp Run

AppFailed:
        call CaptureAppError
        ld a,#FF
        jp Fail









PS2_DRAIN       equ 24
SendKeys:
        ; Codex: максимум один пакет ввода до F5. Иначе быстрый Z80 заполняет
        ; входное кольцо ESP, и ответ SD ждёт за сотнями пакетов 75.
        ld a,(KeysPending)
        ; Если F5 потерян, следующий снимок всё равно дойдёт. Между
        ; повторами оставляем 32 периода опроса, чтобы не забивать SPI.
        or a
        jr z,.ready
        dec a
        ld (KeysPending),a
        ret nz
.ready:
        ld hl,KeyBuf
        ld bc,#001F
        in a,(c)
        cp #FF
        jr nz,.kempston
        xor a
.kempston:
        and #7F
        ; Добавляем уровни родной матрицы ZX к тем же битам джойстика.
        ; PS/2 ниже по-прежнему передаёт стрелки, AltGr, Esc и F12.
        ld e,a
        ld bc,#DFFE
        in a,(c)
        bit 0,a
        jr nz,.o
        set 0,e
.o:     bit 1,a
        jr nz,.q
        set 1,e
.q:     ld b,#FB
        in a,(c)
        bit 0,a
        jr nz,.a
        set 3,e
.a:     ld b,#FD
        in a,(c)
        bit 0,a
        jr nz,.space
        set 2,e
.space: ld b,#7F
        in a,(c)
        bit 0,a
        jr nz,.enter
        set 4,e
.enter: bit 2,a
        jr nz,.enter_key
        set 6,e
.enter_key: ld b,#BF
        in a,(c)
        bit 0,a
        jr nz,.sampled
        set 4,e
.sampled:
        ld a,e
        ld (hl),a





        inc hl
        call Ps2Open
        ld e,PS2_DRAIN
.drain:
        in a,(c)
        or a
        jr z,.send
        ld (hl),a
        inc hl
        dec e
        jr nz,.drain
.send:
        ld de,KeyBuf
        or a
        sbc hl,de
        ld b,h
        ld c,l
        ; Одинаковые уровни без PS/2 событий не требуют нового пакета 75.
        ; Раньше каждый быстрый оборот Z80 тратил CPU ESP на тот же ввод,
        ; SPI и ответ F5. Изменение мыши/джойстика и любые make/break идут
        ; сразу. Редкий повтор неизменённого снимка сохраняет heartbeat.
        push bc
        ld a,c
        cp 1
        jr nz,.changed
        ld hl,KeyBuf
        ld de,KeyLast
        ld b,1
.compare:
        ld a,(de)
        cp (hl)
        jr nz,.changed
        inc hl
        inc de
        djnz .compare
        ld hl,KeyHeartbeat
        dec (hl)
        jr z,.changed
        pop bc
        ret
.changed:
        ld hl,KeyBuf
        ld de,KeyLast
        ld bc,1
        ldir
        pop bc
        ld a,32
        ld (KeysPending),a
        ld (KeyHeartbeat),a
        ld hl,KeyBuf
        ld a,#75
        call Proto_Send
        jp c,Fail


        ld hl,StatusDivider
        dec (hl)
        ret nz
        ld (hl),32
        ld a,(StatusPending)
        or a
        ret nz
        inc a
        ld (StatusPending),a
        ld a,#73
        jp Proto_SendEmpty

KeysAcknowledged:
        push af
        xor a
        ld (KeysPending),a
        pop af
        ret



Ps2Open:
        ld bc,#EFF7
        ld a,#80
        out (c),a
        ld a,(Ps2Ready)
        or a
        jr nz,.queue
        inc a
        ld (Ps2Ready),a
        ld b,#DF
        ld a,#0C
        out (c),a
        ld b,#BF
        ld a,1
        out (c),a
        ld b,#DF
        ld a,#F0
        out (c),a
        ld b,#BF
        ld a,2
        out (c),a
.queue:
        ld b,#DF
        ld a,#F0
        out (c),a
        ld b,#BF
        ret


ServeRead:
        ; Периодические уровни ввода сохраняются и при непрерывном SD.
        ; Ограничение одинаковых пакетов применяется к быстрому простою.
        ld a,1
        ld (KeyHeartbeat),a
        ld (KeyDivider),a
        ld hl,(ProtoRxLen)
        ld de,8
        or a
        sbc hl,de
        jp nz,Fail
        ld a,#E4
        call RememberRequest
        ld hl,(ProtoBuf)
        ld (PutBuf),hl
        ld hl,(ProtoBuf+2)
        ld (Fx+4),hl
        ld hl,(ProtoBuf+4)
        ld (Fx+6),hl
        ld hl,(ProtoBuf+6)
        ld (StreamLeft),hl
        ld de,32769
        or a
        sbc hl,de
        jp nc,Fail
        ld hl,0
        ld (StreamAt),hl
        ld hl,(StreamLeft)
        ld de,PUT_DATA+1         ; up to PUT_DATA: one plain packet (ESP plain_limit)
        or a
        sbc hl,de
        ld a,0
        jr c,.mode
        inc a
.mode:
        ld (StreamMode),a
        or a
        jr z,.plain
        ld a,(MediaEnabled)
        or a
        jr z,.plain
        ld a,2
        ld (StreamMode),a
.plain:
        ld a,(WadSelected)
        or a
        jr nz,.read
        ; Клод: таблица кластеров DAT уже построена — FastReadAt не зависит от
        ; текущего файла драйвера. Повторный FAT32_FIND после каждого E5 стоил ~3 с.
        ld a,(WadMapped)
        or a
        jr nz,.read
        ld hl,WadFind
        call FAT32_FIND
        jr c,.bad
        jr z,.bad
        ld a,(WadMapped)
        or a
        jr nz,.selected
        call FastOpen
        jr nz,.bad
        ld a,1
        ld (WadMapped),a
.selected:
        ld a,1
        ld (WadSelected),a
.read:
        ; Codex: весь E4 обслуживается потоком; полного круга E4/F1 на 1 КиБ нет.
        ; Заголовок большого ответа включает смещение для проверки порядка на ESP.
        ld hl,(StreamLeft)
        ld de,PUT_DATA-2
        ld a,(StreamMode)
        cp 2
        jr nz,.legacy_limit
        ld de,7680
        jr .limit
.legacy_limit:
        or a
        jr nz,.limit
        ld de,PUT_DATA
.limit:
        push hl
        or a
        sbc hl,de
        pop hl
        jr c,.length
        ex de,hl
.length:
        xor a
        ld (PacketMedia),a
        ld a,(StreamMode)
        cp 2
        jr nz,.chosen
        ld a,(Fx+4)
        and 1
        jr z,.aligned
        ; Codex: нечётное начало — один байт обычным кадром, затем выровненный DMA.
        ld hl,1
        jr .chosen
.aligned:
        ld a,1
        ld (PacketMedia),a
.chosen:
        ld (Chunk),hl
        ld (Fx+10),hl
        ld hl,PutBuf+4
        ld a,(StreamMode)
        or a
        jr z,.dest
        inc hl
        inc hl
.dest:
        ld (Fx+8),hl
        ld a,(PacketMedia)
        or a
        jr z,.load
        ld a,56
        call FastMap
        ld hl,#C006
        ld (Fx+8),hl
.load:
        call ReadAt
        jr z,.ok
.bad:
        ld hl,0
        jr .answer
.ok:
        ld a,(PacketMedia)
        or a
        jr z,.ordinary
        ld hl,(PutBuf)
        ld (#C000),hl
        ld hl,(StreamAt)
        ld (#C002),hl
        ld hl,(Chunk)
        ld (#C004),hl
        call MediaSend
        push af
        ld a,32
        call FastMap
        pop af
        jp c,FileReplyFailed
        jr .advance
.ordinary:
        ld hl,(Chunk)
.answer:
        ld (PutBuf+2),hl
        ld b,h
        ld c,l
        ld a,(StreamMode)
        or a
        jr z,.header
        ld (PutBuf+4),hl
        ld hl,(StreamAt)
        ld (PutBuf+2),hl
        inc bc
        inc bc
.header:
        inc bc
        inc bc
        inc bc
        inc bc
        ld hl,PutBuf
        ld a,#71
        call Proto_Send
        jp c,FileReplyFailed
        ld a,(StreamMode)
        or a
        ret z
        ld hl,(PutBuf+4)
        ld a,h
        or l
        ret z
.advance:
        ld de,(Chunk)
        ld hl,(StreamAt)
        add hl,de
        ld (StreamAt),hl
        ld hl,(Fx+4)
        add hl,de
        ld (Fx+4),hl
        ld hl,(Fx+6)
        ld de,0
        adc hl,de
        ld (Fx+6),hl
        ld hl,(StreamLeft)
        ld de,(Chunk)
        or a
        sbc hl,de
        ld (StreamLeft),hl
        ld a,h
        or l
        jp nz,.read
        xor a
        ret

StreamLeft: dw 0
StreamAt: dw 0
StreamMode: db 0
PacketMedia: db 0
WadMapped: db 0

FileReplyFailed:
        ld hl,MsgFileReply
        ld (BootMessage),hl
        ld a,#E1
        jp Fail

ReadAt:
        ; Codex: переполнение карты адресов — явная ошибка, FILEX не вызывается.
        jp FastReadAt

FindWad:
        push hl
        call FAT32_FIND
        pop bc
        jp c,FileFindError
        ret z
        ld (WadConfig),hl
        ld (WadConfig+2),de
        inc bc
        ld h,b
        ld l,c
        ld de,WadConfig+4
        ld bc,4
.copy:
        ld a,(hl)
        ld (de),a
        inc hl
        inc de
        inc bc
        or a
        jr nz,.copy
        ld (ConfigLength),bc
        ld hl,WadConfig+4
        ld de,WadFind+1
        ld bc,13
        ldir
        ; Codex: таблица DAT готовится до запуска ELF, пока запросы приложения ещё не идут.
        call FastOpen
        jp nz,FileFindError
        ld a,1
        ld (WadMapped),a
        ld (WadSelected),a
        or a
        ret

FileFindError:
        ld hl,MsgFileRead
        ld (BootMessage),hl
        jp Fail

Stop:
        call StopApp
        jr c,StopFailed
        xor a
        jr Exit
; Codex: успешен только ED с одним байтом 01; отправка и ожидание тоже могут отказать.
StopApp:
        ld a,CMD_APP_STOP
        call Proto_SendEmpty
        ret c
        ld a,RESP_APP_STOP
        ld b,64
        call WaitLong
        ret c
        ld hl,(ProtoRxLen)
        dec hl
        ld a,h
        or l
        jr nz,.bad
        ld a,(ProtoBuf)
        cp 1
        jr nz,.bad
        xor a
        ld (AppStarted),a
        ret
.bad:
        ld a,#E1
        scf
        ret
; Codex: при отказе остановки не открываем FT812 для экрана ошибки; отпускаем M_SEL.
StopFailed:
        ld (BootError),a
        ld a,2
        jr Exit
Fail:
        ld (BootError),a
        call BootTrace
        ld a,(AppStarted)
        or a
        jr z,.border
        call StopApp
        jr c,StopFailed
.border:
        call EspRestart
        call ShowBootError
        call FtScreen_Start
        call FtError
        call BootTrace
        call LogBootError
        ld a,2
        out (#FE),a
        jp Halt
Exit:
        out (#FE),a
        ld bc,#00AF
        xor a
        out (c),a
Halt:
        jr Halt
WaitLong:
        ld (WaitWanted),a
.again:
        push bc
        ld a,(WaitWanted)
        ld de,#FFFF
        call Proto_WaitCmd
        pop bc
        ret nc
        djnz .again
        ld a,#E0
        scf
        ret

; Отказ ESP в памяти при запуске: код игры не получил внутреннее ОЗУ («ESP CODE RAM …
; REFUSED» от приложения) или APP_START ответил «нет памяти». Сброс ZX ESP не
; перезапускает, и её память остаётся такой, какой её оставило приложение, запущенное
; до игры. Один раз за запуск загрузчик сам перезапускает ESP (SYS_RESET), ждёт, пока
; она загрузится (канал SPI поднят и PING получает READY), и начинает запуск заново.
; Возврат — перезапуска не было: показать ошибку.
ESP_BOOT_TRIES  equ 100                  ; попыток «канал + PING»: около 30 с
ESP_BOOT_WAIT   equ 12000                ; опросов READY на попытку, как у FTP, SMB и NTP после их сброса
EspRestart:
        ld a,(EspRestarted)
        or a
        ret nz
        ld hl,(BootMessage)
        ld de,MsgEspMemory
        or a
        sbc hl,de
        jr z,.refused
        ld hl,AppErrorText
        ld de,MsgCodeRam
        ld b,MsgCodeRamEnd-MsgCodeRam
.compare:
        ld a,(de)
        cp (hl)
        ret nz
        inc hl
        inc de
        djnz .compare
.refused:
        ld a,1
        ld (EspRestarted),a
        call LogBootError               ; в журнал ESP до сброса: MSLUG-E<этап><код>
        ld hl,MsgRestart
        ld (SplashCaption),hl
        call SplashDraw
        ld a,CMD_SYS_RESET
        call Proto_SendEmpty
        ; Ответ на SYS_RESET не ждём: ESP уходит в сброс через 100 мс после него.
        ; Пока прежняя прошивка ещё жива, канал может найтись, но на PING она уже
        ; не ответит — READY приходит только от загрузившейся заново.
        ld b,ESP_BOOT_TRIES
.boot:
        push bc
        call ZiFi_Init                  ; новый сеанс канала: ESP сбрасывает свою очередь к Z80
        jr c,.down
        call Proto_ResetRx              ; и приём Z80 — с начала кадра
        ld hl,0
        ld (ProtoBurstLeft),hl
        ld a,CMD_PING
        call Proto_SendEmpty
        ld a,RESP_READY
        ld de,ESP_BOOT_WAIT
        call Proto_WaitCmd
.down:
        pop bc
        jr nc,.ready
        djnz .boot
        ld hl,MsgEsp
        ld (BootMessage),hl
        ret
.ready:
        ; Запуск с начала, как из WC: состояние, которое прошлый проход изменил.
        xor a
        ld (BootError),a
        ld (AppStarted),a
        ld (ReusingApp),a
        ld (FtLastStage),a
        ld hl,0
        ld (BootMessage),hl
        ld (SplashFill),hl
        ld hl,MainElfCopy
        ld de,MainElfName
        ld bc,MainElfCopyEnd-MainElfCopy
        ldir
        ld hl,ElfNameCopy
        ld de,ElfSpec+1
        ld bc,ElfNameCopyEnd-ElfNameCopy
        ldir
        ld hl,ElfNameCopy
        call SplashFileText
        jp Start
EspRestarted: db 0
MsgCodeRam: db "ESP CODE RAM "
MsgCodeRamEnd:
MsgRestart: db "ESP32 RESTART",0
ElfNameCopy: db "MSLUG.ELF",0,0,0
ElfNameCopyEnd:
MainElfCopy: db MS_MAIN_CACHE_NAME,0
MainElfCopyEnd:
        ASSERT ElfNameCopyEnd-ElfNameCopy == CodeElfName-ElfSpec-1
        ASSERT MainElfCopyEnd-MainElfCopy == QueryEnd-MainElfName

QueryFailed:
        ld hl,MsgCache
        cp 2
        jr nz,.invalid
        ld hl,MsgCacheFull
        jr .fail
.invalid:
        cp 3
        jr nz,.fail
        ld hl,MsgQueryInvalid
.fail:
        ld (BootMessage),hl
        jp Fail

WC_PAGE2: db 2
WC_PAGE3: db #20
GameDir: dd 0
WadFind: db 0
        ds 13
ElfSpec: db 0,"MSLUG.ELF",0,0,0
CodeElfName: db "MSCODE0.ELF",0
Wad2: db 0,"MSLUG.DAT",0
WadFull: db 0,"MSLUG.DAT",0
WadShare: db 0,"MSLUG.DAT",0
Query: db 0
        ds 8
MainElfName: db MS_MAIN_CACHE_NAME,0
QueryEnd:
WadConfig: ds 17
ConfigLength: dw 0
ElfSize: dd 0
Offset: dd 0
Chunk: dw 0
WaitWanted: db 0
BootStage: db 0
BootError: db 0
AppStarted: db 0
ReusingApp: db 0
WadSelected: db 0
KeyDivider: db 1
StatusDivider: db 32
KeysPending: db 0
KeyHeartbeat: db 1
KeyLast: ds 1
StatusPending: db 0
Ps2Ready: db 0
KeyBuf: ds 1+PS2_DRAIN
Fx: db 32,1,1,0
        ds 28
; PutBuf: 4 header bytes + PUT_DATA. A plain E4 reply (request <= PUT_DATA bytes) is one packet
; from here, so FileChannel::plain_limit on the ESP must equal PUT_DATA.
PUT_DATA equ 792
PutBuf: ds 4+PUT_DATA
        INCLUDE "diagnostic.asm"
        INCLUDE "display.asm"
        INCLUDE "directory.asm"
        INCLUDE "installed_path.asm"
        INCLUDE "fastread.asm"
        INCLUDE "fastcache.asm"
        INCLUDE "prefetch.asm"
        INCLUDE "media.asm"
        INCLUDE "sd_fast.asm"
        ; У R-Type нет файловых операций записи: E5 не обслуживается.
        INCLUDE "prepare.asm"
        INCLUDE "graphics_zlib.asm"




        INCLUDE "zifi_link.asm"
        INCLUDE "proto.asm"
        INCLUDE "../build/launcher/module_names.inc"
CodeEnd:
        ASSERT CodeEnd < #B800
        ; Codex: B800..B9FF — сектор FAT, BA00..BBFF — метки кольца; код их не занимает.
        ORG #BC00
        INCLUDE "graphics.asm"
        ; Codex: построитель таблицы занимает свободный хвост страницы кода, ниже стека.
        INCLUDE "fastopen.asm"
        ; Номер и порядок модулей кода — здесь: под #B800 с пятым модулем не хватало двух байт.
CodeModule: db CodeModules
        INCLUDE "../build/launcher/module_order.inc"
GraphicsCodeEnd:
        ASSERT GraphicsCodeEnd < #BF00
        SAVEBIN "../build/launcher/mslug_z80.bin",Start,GraphicsCodeEnd-Start
