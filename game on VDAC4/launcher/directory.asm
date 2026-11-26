; Codex: основа DOOM VDAC4; происхождение и лицензии — ../THIRD_PARTY.md.
; (Andrew Lazarev, MIT; licenses/R-Type-MIT.txt). No loader state is used.








ScanGeometry:
        ld hl,(#389E)
        ld (ScanVolume),hl
        ld (ScanLba),hl
        ld hl,(#38A0)
        ld (ScanVolume+2),hl
        ld (ScanLba+2),hl
        ld bc,ScanBuffer
        call ScanReadLba
        ret nz
        ld a,(ScanBuffer+13)
        ld (ScanSectorsPerCluster),a
        ld hl,ScanBuffer+44
        ld de,ScanRoot
        call ScanCopy32
        ld hl,ScanVolume
        ld de,ScanFatStart
        call ScanCopy32
        ld hl,(ScanBuffer+14)
        ld (ScanTemp),hl
        ld hl,0
        ld (ScanTemp+2),hl
        ld hl,ScanFatStart
        ld de,ScanTemp
        call ScanAdd32
        ld hl,ScanFatStart
        ld de,ScanDataStart
        call ScanCopy32
        ld a,(ScanBuffer+40)
        ld c,0
        bit 7,a
        jr z,.mirrored
        and 15
        ld c,a
.mirrored:
        ld a,(ScanBuffer+16)
        ld b,a
.fats:
        ld a,c
        or a
        jr z,.data
        push bc
        ld hl,ScanFatStart
        ld de,ScanBuffer+36
        call ScanAdd32
        pop bc
        dec c
.data:
        push bc
        ld hl,ScanDataStart
        ld de,ScanBuffer+36
        call ScanAdd32
        pop bc
        djnz .fats
        ld hl,ScanBuffer+32
        ld de,ScanEnd
        call ScanCopy32
        ld hl,ScanEnd
        ld de,ScanVolume
        call ScanAdd32
        xor a
        ret


ScanClusterLba:
        ld hl,(ScanCluster+2)
        ld a,h
        cp #10
        jr nc,.bad
        ld de,(ScanCluster)
        ld a,h
        or l
        jr nz,.valid
        ld a,d
        or a
        jr nz,.valid
        ld a,e
        cp 2
        jr c,.bad
.valid:
        ex de,hl
        ld bc,2
        or a
        sbc hl,bc
        jr nc,.no_borrow
        dec de
.no_borrow:
        ld a,(ScanSectorsPerCluster)
.multiply:
        srl a
        jr c,.multiplied
        add hl,hl
        rl e
        rl d
        jr c,.bad
        jr .multiply
.multiplied:
        ld a,(ScanSector)
        ld c,a
        ld b,0
        add hl,bc
        jr nc,.sector
        inc de
.sector:
        ld (ScanLba),hl
        ld (ScanLba+2),de
        ld hl,ScanLba
        ld de,ScanDataStart
        call ScanAdd32
        jr c,.bad
        ld hl,(ScanLba)
        ld de,(ScanEnd)
        or a
        sbc hl,de
        ld hl,(ScanLba+2)
        ld de,(ScanEnd+2)
        sbc hl,de
        jr nc,.bad
        or a
        ret
.bad:
        scf
        ret


ScanNextCluster:
        ld hl,(ScanCluster)
        ld de,(ScanCluster+2)
        ld a,l
        and 127
        ld (ScanFatEntry),a
        ld b,7
.shift:
        srl d
        rr e
        rr h
        rr l
        djnz .shift
        ld (ScanLba),hl
        ld (ScanLba+2),de
        ld hl,ScanLba
        ld de,ScanFatStart
        call ScanAdd32
        ld a,(ScanFatValid)
        or a
        jr z,.read
        ld hl,(ScanLba)
        ld de,(ScanFatCached)
        or a
        sbc hl,de
        jr nz,.read
        ld hl,(ScanLba+2)
        ld de,(ScanFatCached+2)
        sbc hl,de
        jr z,.cached
.read:
        ld bc,ScanFatBuffer
        call ScanReadLba
        jr nz,.error
        ld hl,ScanLba
        ld de,ScanFatCached
        call ScanCopy32
        ld a,1
        ld (ScanFatValid),a
.cached:
        ld a,(ScanFatEntry)
        ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        ld de,ScanFatBuffer
        add hl,de
        ld de,ScanCluster
        call ScanCopy32
        ld a,(ScanCluster+3)
        and #0F
        ld (ScanCluster+3),a
        ld hl,(ScanCluster)
        ld de,#FFF8
        or a
        sbc hl,de
        ld hl,(ScanCluster+2)
        ld de,#0FFF
        sbc hl,de
        jr nc,.end
        ld hl,(ScanCluster)
        ld de,#FFF0
        or a
        sbc hl,de
        ld hl,(ScanCluster+2)
        ld de,#0FFF
        sbc hl,de
        jr nc,.bad
        ld hl,(ScanCluster+2)
        ld a,h
        or l
        jr nz,.next
        ld hl,(ScanCluster)
        ld de,2
        or a
        sbc hl,de
        jr c,.bad
.next:
        xor a
        inc a
        ret
.end:
        xor a
        ret
.bad:
        ld a,#FE
.error:
        scf
        ret


ScanReadLba:
        ld hl,(ScanLba)
        ld de,(ScanLba+2)
        push ix
        call .port
        pop ix
        or a
        ret
.port:
        push hl
        ld hl,(#3902)
        ex (sp),hl
        ret
ScanCopy32:
        ld bc,4
        ldir
        ret
ScanAdd32:
        ld b,4
        or a
.byte:
        ld a,(de)
        adc a,(hl)
        ld (hl),a
        inc hl
        inc de
        djnz .byte
        ret

ScanMissing:
        ld hl,MsgMissingElf
        ld a,(SawElf)
        or a
        jr z,.message
        ld hl,MsgMissingWad
.message:
        ld a,#F1
        jr ScanError
ScanDepthLimit:
        ld hl,MsgDepthLimit
        ld a,#F5
        jr ScanError
ScanLimit:
        ld hl,MsgSearchLimit
        ld a,#F6
        jr ScanError
ScanCorrupt:
        ld a,#FE
ScanIoError:
        ld hl,MsgReadError
ScanError:
        ld (BootMessage),hl
        scf
        ret

ScanState:
ScanDir: dd 0
ScanCluster: dd 0
ScanSector: db 0
ScanEntry: db 0
ScanFiles: db 0
        db 0
ScanSteps: dw 0
        dw 0
        ASSERT $-ScanState == 16
ScanStack: dw ScanFrames
DirBudget: dw 0
SawElf: db 0
ScanSectorsPerCluster: db 0
ScanFatValid: db 0
ScanFatEntry: db 0
ScanChild: dd 0
ScanRoot: dd 0
ScanVolume: dd 0
ScanFatStart: dd 0
ScanDataStart: dd 0
ScanEnd: dd 0
ScanLba: dd 0
ScanTemp: dd 0
ScanFatCached: dd 0
ScanElfName: db "MSLUG   ELF"
ScanWad2Name: db "MSLUG   DAT"
ScanWadName: db "MSLUG   DAT"
ScanWad1Name: db "MSLUG   DAT"
ScanBuffer: equ #C000
; Codex: сектор FAT не исчезает при переключении страницы таблицы кластеров.
; В этот буфер штатный драйвер пишет процессором; DMA в кэшируемое окно нет.
ScanFatBuffer: equ #B800
ScanFrames: equ #C400
