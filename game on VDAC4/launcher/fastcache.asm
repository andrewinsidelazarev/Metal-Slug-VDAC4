; Общий ассоциативный кэш 4-МиБ ОЗУ Evo. Страница #3F — каталог,
; #F7 — пути WC. Код/драйвер, DMA, живой DL и таблица кластеров исключены.
FAST_META_PAGE equ #3F
FastCacheInit:
        ld a,(WC_PAGE3)
        push af
        ld a,FAST_META_PAGE
        call FastMap
        ld hl,#C000
        ld de,#C001
        ld bc,#0AFF
        ld (hl),#FF
        ldir
        ; Клод: #CB00 — признаки закреплённых ячеек (раздел HOT DAT), изначально 0.
        ld hl,#CB00
        ld de,#CB01
        ld bc,255
        ld (hl),0
        ldir
        xor a
        ld (FastPinCount),a
        ld (FastPinLeft),a
        ld bc,0
.pages:
        ld a,b
        call FastCacheAllowed
        jr c,.skip
        ld h,#C8
        ld l,c
        ld (hl),b
        inc c
.skip:
        inc b
        jr nz,.pages
        ld a,c
        ld (FastCacheCount),a
        dec a
        ld (FastNewest),a
        xor a
        ld (FastOldest),a
        ld (FastPrefetchLeft),a
        ld (FastPrefetchHead),a
        ld b,c
        ld c,0
.lru:
        ld h,#C6
        ld l,c
        ld a,c
        dec a
        ld (hl),a
        inc h
        ld a,c
        inc a
        ld (hl),a
        inc c
        djnz .lru
        dec c
        ld l,c
        ld (hl),#FF
        pop af
        jp FastMap

FastCacheAllowed:
        cp 2
        jr z,.no
        cp 14
        jr z,.no
        cp 15
        jr z,.no
        cp 32
        jr z,.no
        cp 56
        jr z,.no
        cp 58
        jr z,.no
        cp FAST_META_PAGE
        jr z,.no
        cp #F7
        jr z,.no
        cp 64
        jr c,.yes
        ld e,a
        ld a,(FastTablePage)
        cp e
        jr nc,.no
.yes:
        or a
        ret
.no:
        scf
        ret

FastCacheTag:
        ld l,a
        ld h,0
        add hl,hl
        add hl,hl
        set 6,h
        set 7,h
        ret

FastCacheSelect:
        ld a,FAST_META_PAGE
        call FastMap
        ld hl,(FastBase)
        ld a,l
        and #E0
        rlca
        rlca
        rlca
        ld c,a
        ld a,h
        and 15
        add a,a
        add a,a
        add a,a
        or c
        ld (FastHash),a
        ld h,#C4
        ld l,a
        ld a,(hl)
.find:
        cp #FF
        jr z,.miss
        ld (FastRing),a
        call FastCacheTag
        ld (FastTag),hl
        ld de,FastBase
        ld a,(hl)
        and #F0
        ld c,a
        ld a,(de)
        cp c
        jr nz,.next
        ld b,3
.compare:
        inc hl
        inc de
        ld a,(de)
        cp (hl)
        jr nz,.next
        djnz .compare
        ld hl,(FastTag)
        ld a,(hl)
        and 15
        push af
        call FastCacheTouch
        pop af
        ret
.next:
        ld a,(FastRing)
        ld h,#C5
        ld l,a
        ld a,(hl)
        jr .find
.miss:
        ld a,(FastOldest)
        ld (FastRing),a
        ld c,a
        ld h,#C9
        ld l,c
        ld a,(hl)
        cp #FF
        jr z,.insert
        ld d,a
        inc h
        ld b,(hl)
        ld h,#C5
        ld e,(hl)
        ld a,b
        cp #FF
        jr nz,.previous
        ld h,#C4
        ld l,d
        jr .unlink
.previous:
        ld h,#C5
        ld l,b
.unlink:
        ld (hl),e
        ld a,e
        cp #FF
        jr z,.insert
        ld h,#CA
        ld l,e
        ld (hl),b
.insert:
        ld a,(FastHash)
        ld d,a
        ld h,#C4
        ld l,a
        ld e,(hl)
        ld (hl),c
        ld h,#C5
        ld l,c
        ld (hl),e
        ld h,#C9
        ld (hl),d
        inc h
        ld (hl),#FF
        ld a,e
        cp #FF
        jr z,.linked
        ld l,e
        ld (hl),c
.linked:
        ld a,c
        call FastCacheTag
        ld (FastTag),hl
        ld (hl),#FF
        call FastCacheTouch
        xor a
        ret

FastCacheTouch:
        ld a,(FastRing)
        ld c,a
        ; Клод: закреплённая ячейка не стоит в очереди вытеснения.
        ld h,#CB
        ld l,a
        ld a,(hl)
        or a
        ret nz
        ld a,(FastNewest)
        cp c
        ret z
        ld h,#C6
        ld l,c
        ld b,(hl)
        inc h
        ld e,(hl)
        ld a,b
        cp #FF
        jr nz,.previous
        ld a,e
        ld (FastOldest),a
        jr .next
.previous:
        ld l,b
        ld (hl),e
.next:
        ld h,#C6
        ld l,e
        ld (hl),b
        ld l,c
        ld a,(FastNewest)
        ld (hl),a
        inc h
        ld (hl),#FF
        ld l,a
        ld (hl),c
        ld a,c
        ld (FastNewest),a
        ret

FastCachePage:
        ld a,FAST_META_PAGE
        call FastMap
        ld a,(FastRing)
        ld h,#C8
        ld l,a
        ld a,(hl)
        jp FastProtectPage

; Клод: A — ячейка; закрепляет её навсегда: признак #CB00 и выход из очереди
; вытеснения (#C600 — более старая соседка, #C700 — более новая). Каталог подключён.
FastPinRing:
        ld c,a
        ld h,#CB
        ld l,a
        ld a,(hl)
        or a
        ret nz
        ld (hl),1
        ld h,#C6
        ld b,(hl)
        inc h
        ld e,(hl)
        ld a,b
        cp #FF
        jr nz,.older
        ld a,e
        ld (FastOldest),a
        jr .newer
.older:
        ld l,b
        ld (hl),e
.newer:
        ld a,e
        cp #FF
        jr nz,.linked
        ld a,b
        ld (FastNewest),a
        ret
.linked:
        ld h,#C6
        ld l,e
        ld (hl),b
        ret

FastCacheCount: db 0
FastPinCount: db 0
FastPinLeft: db 0
FastPinSector: dd 0
FastOldest: db 0
FastNewest: db 0
FastHash: db 0
FastPrefetchLeft: db 0
