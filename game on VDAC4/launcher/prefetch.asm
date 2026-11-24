; E7 queues optional cache warming without issuing SD reads. The FIFO lives
; in the existing metadata bank. Each row stores the upper 3 bytes of a
; 16 KiB offset, the requested 4 KiB lines and the lines still pending.
; Thirty-two eight-byte rows fit in #D000..#D0FF; the low byte wraps.
FAST_PREFETCH_QUEUE equ #D0
FAST_PREFETCH_CAPACITY equ 32
FAST_PREFETCH_STRIDE equ 8
FAST_PREFETCH_BUDGET equ 32    ; bounds both raw rows inspected and page visits
FAST_PREFETCH_SCAN_BUDGET equ 256 ; IXL decrements to zero before comparison 256

ServePrefetch:
        ld a,(WadMapped)
        or a
        ret z
        ld a,(ProtoBuf)
        or a
        ret z
        cp 129
        ret nc
        ld c,a
        ld b,0
        ld h,b
        ld l,c
        add hl,hl
        add hl,bc
        add hl,hl
        inc hl
        ld de,(ProtoRxLen)
        or a
        sbc hl,de
        ret nz
        push ix
        ld ix,FAST_PREFETCH_SCAN_BUDGET
        ld a,(WC_PAGE3)
        push af
        push bc
        ld a,FAST_META_PAGE
        call FastMap
        ld a,FAST_PREFETCH_BUDGET
        ld (FastWarmBudget),a
        pop bc
        cp c
        jr c,.bounded
        ld a,c
.bounded:
        ld b,a
        ld hl,ProtoBuf+1
.next:
        push bc
        ld de,FastWarmOffset
        ld bc,6
        ldir
        push hl
        call FastPrefetchRange
        pop hl
        pop bc
        jr c,.done             ; full or search limit: keep admitted work
        djnz .next
.done:
        pop af
        call FastMap
        pop ix
        xor a
        ret

FastPrefetchRange:
        ld hl,(FastWarmLeft)
        ld a,h
        or l
        ret z
        ex de,hl
        ld hl,(FastWarmOffset)
        add hl,de
        ld (FastWarmEnd),hl
        ld hl,(FastWarmOffset+2)
        ld de,0
        adc hl,de
        jp c,.invalid
        ld de,(FastSize+2)
        or a
        sbc hl,de
        jr c,.page
        jp nz,.invalid
        ld hl,(FastWarmEnd)
        ld de,(FastSize)
        or a
        sbc hl,de
        jr c,.page
        jr nz,.invalid
.page:
        ld hl,FastWarmBudget
        ld a,(hl)
        or a
        jr z,.budget
        dec (hl)
        ld hl,(FastWarmOffset)
        ld a,h
        and #3F
        ld d,a
        ld e,l                 ; position in current 16 KiB page
        ld hl,#4000
        or a
        sbc hl,de
        ld bc,(FastWarmLeft)
        or a
        sbc hl,bc
        jr nc,.span
        add hl,bc
        ld b,h
        ld c,l                 ; bytes up to this page boundary
.span:
        ld (FastWarmPart),bc
        ld h,d
        ld l,e
        add hl,bc
        dec hl
        ld a,h
        rrca
        rrca
        rrca
        rrca
        and 3
        ld c,a
        ld b,0
        ld hl,FastWarmLastMasks
        add hl,bc
        ld c,(hl)
        ld a,d
        rrca
        rrca
        rrca
        rrca
        and 3
        ld e,a
        ld d,0
        ld hl,FastWarmStartMasks
        add hl,de
        ld a,c
        and (hl)
        ld c,a
        ld a,(FastWarmPart+1)
        cp #40
        ld a,c
        jr nz,.mask
        or #80                 ; a single validated range covers the full page
.mask:
        ld (FastWarmMask),a
        call FastPrefetchEnqueue
        ret c
        ld hl,(FastWarmLeft)
        ld de,(FastWarmPart)
        or a
        sbc hl,de
        ret z
        ld (FastWarmLeft),hl
        ld hl,(FastWarmOffset)
        add hl,de
        ld (FastWarmOffset),hl
        jr nc,.page
        ld hl,(FastWarmOffset+2)
        inc hl
        ld (FastWarmOffset+2),hl
        jr .page
.invalid:
        xor a                  ; invalid row, continue with the next row
        ret
.budget:
        scf
        ret

FastPrefetchEnqueue:
        ld a,(FastWarmOffset+1)
        and #C0
        ld e,a
        ld a,(FastWarmOffset+2)
        ld d,a
        ld a,(FastWarmOffset+3)
        ld c,a
        ld a,(FastPrefetchHead)
        ld l,a
        ld h,FAST_PREFETCH_QUEUE
        ld a,(FastPrefetchLeft)
        ld b,a
        or a
        jr z,.append
.search:
        dec ixl
        jr z,.full
        ld a,(hl)
        cp e
        jr nz,.next
        inc l
        ld a,(hl)
        cp d
        jr nz,.next
        inc l
        ld a,(hl)
        cp c
        jr z,.merge
.next:
        ld a,l
        and #F8
        add a,FAST_PREFETCH_STRIDE
        ld l,a
        djnz .search
.append:
        ld a,(FastPrefetchLeft)
        cp FAST_PREFETCH_CAPACITY
        jr nc,.full
        inc a
        ld (FastPrefetchLeft),a
        ld (hl),e
        inc l
        ld (hl),d
        inc l
        ld (hl),c
        inc l
        ld a,(FastWarmMask)
        ld c,a
        and #0F
        ld (hl),a
        inc l
        ld (hl),c
        or a
        ret
.merge:
        inc l
        ld a,(hl)
        cpl
        ld d,a
        ld a,(FastWarmMask)
        and d
        and #0F                ; lines already serviced in the head stay serviced
        ld b,a
        or (hl)
        ld (hl),a
        inc l
        ld a,b
        or (hl)
        ld (hl),a
        ret
.full:
        scf
        ret

FastWarmStep:
        ld a,(FastPrefetchLeft)
        or a
        ret z
        ld a,(WC_PAGE3)
        push af
        ld a,FAST_META_PAGE
        call FastMap
        ld a,(FastPrefetchHead)
        ld l,a
        ld h,FAST_PREFETCH_QUEUE
        ld d,(hl)
        inc l
        ld e,(hl)
        inc l
        ld b,(hl)
        inc l
        inc l
        ld a,(hl)
        bit 7,a
        jr z,.partial
        ld (hl),0
        ld a,#FF
        jr .fill
.partial:
        ld c,a
        dec a
        and (hl)
        ld (hl),a              ; remove the least-significant pending line
        ld a,c
        ld c,0
.line:
        rrca
        jr c,.line_found
        inc c
        jr .line
.line_found:
        ld a,c
        rlca
        rlca
        rlca
        rlca
        or d
        ld d,a
        xor a
.fill:
        ld (FastSeqAhead),a
        ld a,(hl)
        ld (FastWarmMask),a
        ld h,d
        ld l,0
        ld d,b
        call FastSectorOf
        ld hl,512
        ld (FastRemaining),hl
        call FastBuffer
        jr nz,.pop_head       ; skip only this failed speculative page
        ld a,(FastWarmMask)
        or a
        jr nz,.return
.pop_head:
        ld a,(FastPrefetchHead)
        add a,FAST_PREFETCH_STRIDE
        ld (FastPrefetchHead),a
        ld hl,FastPrefetchLeft
        dec (hl)
.return:
        pop af
        jp FastMap

FastPrefetchHead: db 0
FastWarmOffset: dd 0
FastWarmLeft: dw 0
FastWarmPart: dw 0
FastWarmEnd: dw 0
FastWarmMask: db 0
FastWarmBudget: db 0
FastWarmStartMasks: db #0F,#0E,#0C,#08
FastWarmLastMasks: db #01,#03,#07,#0F

; Клод: E8 [offset32, bytes32] — закрепить раздел HOT DAT в ОЗУ Evo. Смещение
; кратно 16 КиБ. Чтение идёт в простое по одной ячейке (32 сектора одним
; CMD18), как чтение вперёд; E4 и ввод обслуживаются раньше каждого шага.
FAST_PIN_SPARE equ 48
ServePin:
        ld a,(WadMapped)
        or a
        jr z,.done
        ld hl,(ProtoRxLen)
        ld de,8
        or a
        sbc hl,de
        jr nz,.done
        ld hl,(ProtoBuf)
        ld de,(ProtoBuf+2)
        call FastSectorOf
        ld hl,(FastSector)
        ld (FastPinSector),hl
        ld hl,(FastSector+2)
        ld (FastPinSector+2),hl
        ; ячеек = bytes >> 14 = байт6*4 + (байт5 >> 6), не больше 255
        ld a,(ProtoBuf+7)
        or a
        jr nz,.many
        ld a,(ProtoBuf+6)
        cp 64
        jr nc,.many
        add a,a
        add a,a
        ld l,a
        ld a,(ProtoBuf+5)
        rlca
        rlca
        and 3
        or l
        jr .count
.many:
        ld a,255
.count:
        ld (FastPinLeft),a
.done:
        xor a
        ret

FastPinStep:
        ld a,(FastCacheCount)
        sub FAST_PIN_SPARE
        jr c,.stop
        ld b,a
        ld a,(FastPinCount)
        cp b
        jr nc,.stop
        ld a,(WC_PAGE3)
        push af
        ld hl,(FastPinSector)
        ld (FastSector),hl
        ld hl,(FastPinSector+2)
        ld (FastSector+2),hl
        ld hl,#FFFF
        ld (FastRemaining),hl
        ld a,#FF                 ; complete HOT page, unlike ordinary reads
        ld (FastSeqAhead),a
        call FastBuffer
        jr nz,.failed
        ld a,FAST_META_PAGE
        call FastMap
        ld a,(FastRing)
        call FastPinRing
        ld hl,FastPinCount
        inc (hl)
        ld hl,(FastPinSector)
        ld de,32
        add hl,de
        ld (FastPinSector),hl
        jr nc,.next
        ld hl,(FastPinSector+2)
        inc hl
        ld (FastPinSector+2),hl
.next:
        ld hl,FastPinLeft
        dec (hl)
        pop af
        jp FastMap
.failed:
        pop af
        call FastMap
.stop:
        xor a
        ld (FastPinLeft),a
        ret
