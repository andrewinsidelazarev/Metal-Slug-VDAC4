; Подготовка PSRAM перед игровым ELF. APP_STOP останавливает чужое приложение,
; затем маленький MSMEM.ELF освобождает его оставшиеся общие ресурсы.
; Если в памяти уже R-Type, сюда не заходим: его код и ресурсы сохраняются.
        INCLUDE "../build/launcher/prepare.inc"
PrepareMemory:
        ld hl,PrepQuery
        ld bc,PrepQueryEnd-PrepQuery
        ld a,CMD_MOD_QUERY
        call Proto_Send
        ret c
        ld a,RESP_MOD_QUERY
        ld b,8
        call WaitLong
        ret c
        ld a,(ProtoBuf)
        or a
        jp z,.start
        cp 1
        jp nz,.bad
        ld hl,0
        ld (PrepOffset),hl
.put:
        ld hl,PREP_SIZE
        ld de,(PrepOffset)
        or a
        sbc hl,de
        jr z,.commit
        ld bc,512
        or a
        sbc hl,bc
        jr nc,.take
        add hl,bc
        ld b,h
        ld c,l
.take: ld (PrepChunk),bc
        ld a,#39
        call FastMap
        ld hl,(PrepOffset)
        ld (PutBuf),hl
        ld de,0
        ld (PutBuf+2),de
        set 6,h
        set 7,h
        ld de,PutBuf+4
        ld bc,(PrepChunk)
        ldir
        ld bc,(PrepChunk)
        inc bc
        inc bc
        inc bc
        inc bc
        ld hl,PutBuf
        ld a,CMD_MOD_PUT
        call Proto_Send
        ret c
        ld a,RESP_MOD_PUT
        ld b,16
        call WaitLong
        ret c
        ld a,(ProtoBuf)
        cp 1
        jr nz,.bad
        ld hl,(PrepOffset)
        ld bc,(PrepChunk)
        add hl,bc
        ld (PrepOffset),hl
        jr .put
.commit:
        ld a,CMD_MOD_COMMIT
        call Proto_SendEmpty
        ld a,RESP_MOD_COMMIT
        ld b,64
        call WaitLong
        ret c
        ld a,(ProtoBuf)
        cp 1
        jr nz,.bad
.start:
        ld hl,PrepName
        ld bc,10
        ld a,CMD_APP_START
        call Proto_Send
        ld a,RESP_APP_START
        ld b,16
        call WaitLong
        ret c
        ld a,(ProtoBuf)
        or a
        jr nz,.bad
        ld a,#7B
        call Proto_SendEmpty
        ld a,#FB
        ld b,8
        call WaitLong
        ret c
        ld a,(ProtoBuf)
        cp 1
        jr nz,.bad
        ld a,32
        jp FastMap
.bad:  scf
        ret
PrepQuery: db 0
        dd PREP_SIZE,PREP_STAMP
PrepName: db "MSMEM.ELF",0
PrepQueryEnd:
; Отдельные счётчики: подготовка не должна сдвигать чтение MSLUG.ELF.
PrepOffset: dw 0
PrepChunk: dw 0

; Самоопределение приложения: принимаем только собственную сигнатуру RTYP,
; а не просто любой ответ FA. На чужой или отсутствующий модуль ответ может
; не прийти — ожидание ограничено, затем освобождается чужая память.
FindRunningMetalSlug:
        ; Every fresh SPG launch starts a fresh game/transport instance.
        ; No stale file request or PSRAM pointer is inherited from an older host.
        scf
        ret
VerifyRunningMetalSlug:
        ld a,#7A
        call Proto_SendEmpty
        ret c
        ld a,#FA
        ld de,5000
        call Proto_WaitCmd
        ret c
        ld hl,(ProtoRxLen)
        ld de,9
        or a
        sbc hl,de
        jr nz,.different
        ld hl,(ProtoBuf)
        ld de,#534D
        or a
        sbc hl,de
        jr nz,.different
        ld hl,(ProtoBuf+2)
        ld de,#474C
        or a
        sbc hl,de
        jr nz,.different
        ; Метка содержимого приложения исключает подключение к прежнему
        ; ошибочному ELF с той же короткой сигнатурой. Текущий R-Type
        ; сохраняем; прежний загружается заново обычным путём MOD_QUERY.
        ld hl,(ProtoBuf+5)
        ld de,MS_APP_BUILD&#FFFF
        or a
        sbc hl,de
        jr nz,.different
        ld hl,(ProtoBuf+7)
        ld de,MS_APP_BUILD>>16
        or a
        sbc hl,de
        jr nz,.different
        xor a
        ret
.different:
        scf
        ret
