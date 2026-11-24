; Metal Slug loader artwork + live segmented FT812 progress bar.
; SPDX-License-Identifier: GPL-2.0-or-later
        INCLUDE "../build/launcher/splash.inc"
SplashUpload:
        ld de,SPLASH_FIRST_PAGE
.page:
        push de
        call FtOn
        ld a,d
        rrca
        rrca
        and #3F
        or #80
        out (#57),a
        ld a,d
        rrca
        rrca
        and #C0
        out (#57),a
        xor a
        out (#57),a
        ld bc,#1AAF
        out (c),a
        inc b
        out (c),a
        inc b
        out (c),e
        ld bc,#26AF
        ld a,255
        out (c),a
        inc b
        inc b
        ld a,31
        out (c),a
        ld bc,#27AF
        ld a,#82
        out (c),a
.wait:
        in a,(c)
        rla
        jr c,.wait
        call FtOff
        pop de
        inc d
        inc e
        ld a,d
        cp SPLASH_PAGE_COUNT
        jr c,.page
        ret
SplashDraw:
        ld a,(FtOk)
        or a
        ret z
        ld a,#30
        ld de,#2054
        call FtRd32
        ld a,(FtBuf)
        or a
        ret nz
        ; The display list lives in page 58, outside code and SD ring.
        ld a,(WC_PAGE3)
        push af
        ld a,58
        call FastMap
        ld hl,(SplashFill)
        add hl,hl
        ld de,736
        or a
        sbc hl,de
        jr nc,.full
        add hl,de
        jr .patch
.full: ld hl,736
.patch:
        ld a,l
        rlca
        rlca
        rlca
        rlca
        and #F0
        ld (#C000+SPLASH_FILL_AT+1),a
        ld a,l
        rrca
        rrca
        rrca
        rrca
        and 15
        ld l,a
        ld a,h
        rlca
        rlca
        rlca
        rlca
        or l
        ld (#C000+SPLASH_FILL_AT+2),a
        call SplashPatchCaption
        ld hl,#C000
        ld bc,SPLASH_DL_SIZE
        ld a,#30
        ld de,0
        call FtWrite
        ld hl,2
        ld de,#2054
        call FtWrReg
        pop af
        jp FastMap
SplashFill: dw 0
SplashCaption: dw SplashText
SplashText: db "LOADING MSLUG.ELF",0
        ds 8
SplashLoading: db "LOADING "
SplashLinking: db "LINKING "
SplashCharLeft: db 0
SplashPassLeft: db 0

; HL -> filename. All stage labels share the same hardware glyph slots.
SplashFileText:
        push hl
        ld hl,SplashLoading
        ld de,SplashText
        ld bc,8
        ldir
        pop hl
        ld de,SplashText+8
        ld b,16
.copy: ld a,(hl)
        ld (de),a
        inc hl
        inc de
        or a
        jr z,.done
        djnz .copy
        xor a
        ld (de),a
.done: ld hl,SplashText
        ld (SplashCaption),hl
        ret
SplashLinkText:
        ld hl,SplashLinking
        ld de,SplashText
        ld bc,8
        ldir
        ret

; Page 58 is mapped. Patch each pass (shadow/outline/white face) identically.
SplashPatchCaption:
        ld hl,#C000+SPLASH_TEXT_AT
        ld a,SPLASH_TEXT_PASSES
        ld (SplashPassLeft),a
.pass: ld de,(SplashCaption)
        ld a,SPLASH_TEXT_SLOTS
        ld (SplashCharLeft),a
.char: ld a,(de)
        or a
        jr z,.space
        inc de
        jr .glyph
.space: ld a,32
.glyph: ld c,a
        ld b,0
        sla c
        rl b
        sla c
        rl b
        sla c
        rl b
        ld a,c
        add a,low SPLASH_FONT_LOW
        ld (hl),a
        inc hl
        ld a,b
        adc a,high SPLASH_FONT_LOW
        ld (hl),a
        ld bc,7
        add hl,bc
        ld a,(SplashCharLeft)
        dec a
        ld (SplashCharLeft),a
        jr nz,.char
        ld bc,SPLASH_TEXT_STRIDE-SPLASH_TEXT_SLOTS*8
        add hl,bc
        ld a,(SplashPassLeft)
        dec a
        ld (SplashPassLeft),a
        jr nz,.pass
        ret
