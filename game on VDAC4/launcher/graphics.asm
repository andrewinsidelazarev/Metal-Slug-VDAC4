; E6 passes raw bank bytes or zlib data straight from Evo RAM to SLOT1.
ServeGraphics:
        call GraphicsCountReset
        ld hl,(ProtoRxLen)
        ld de,8
        or a
        sbc hl,de
        jp z,ServeWarmGraphics
        ld hl,(ProtoRxLen)
        ld de,12
        or a
        sbc hl,de
        jr z,.raw
        jp ServePackedBatch     ; HL = length - 12: one to three packed streams
.raw:
        ld hl,ProtoBuf
        ld de,GraphicsRequest
        ld bc,12
        ldir
        ld a,1
        ld (GraphicsReply+2),a
        ld hl,(GraphicsRequest)
        ld (GraphicsReply),hl
        ld a,(WadMapped)
        or a
        jp z,.reply
        ; Codex: проверяем длину и границу RAM_G до первого DMA.
        ld hl,(GraphicsLeft)
        ld a,h
        or l
        jp z,.reply
        ld a,l
        or a
        jp nz,.reply
        bit 0,h
        jp nz,.reply
        ld a,(GraphicsSource)
        ld b,a
        ld a,(GraphicsSource+1)
        and 1
        or b
        jp nz,.reply
        ld de,(GraphicsTarget)
        add hl,de
        ld hl,(GraphicsTarget+2)
        ld de,0
        adc hl,de
        jp c,.reply
        ld de,#30
        or a
        sbc hl,de
        jr c,.setup
        jp nz,.reply
        ld hl,(GraphicsTarget)
        ld de,(GraphicsLeft)
        add hl,de
        ld a,h
        or l
        jp nz,.reply
.setup:
        ld hl,(GraphicsLeft)
        ld (Fx+10),hl
        ld hl,(GraphicsSource)
        ld (Fx+4),hl
        ld hl,(GraphicsSource+2)
        ld (Fx+6),hl
        call FastReadBegin
        jp nz,.reply
        xor a
        ld (FastSeqAhead),a     ; E7 handles upcoming graphics pages in bulk
.next:
        ; DMA uses the mapped cache page as its source. E6 can cover several
        ; pages, but each SPI transaction stays inside one Evo page.
        call FastDmaWindow
        jp nz,.restore
        ld (Chunk),de
        push hl
        call FtOn
        ld a,(GraphicsTarget+2)
        or #80
        out (#57),a
        ld a,(GraphicsTarget+1)
        out (#57),a
        ld a,(GraphicsTarget)
        out (#57),a
        pop hl
        ld bc,TS_DMASADDRL
        call SpiLink_DmaAddr
        ld b,high TS_DMALEN
        ld a,255
        out (c),a
        ld hl,(Chunk)
        ld a,h
        srl a
        dec a
        ld b,high TS_DMANUM
        out (c),a
        ld b,high TS_DMACTR
        ld a,TS_DMA_RAM_SPI
        out (c),a
.wait:
        in a,(c)
        rla
        jr c,.wait
        call FtOff
        ld de,(Chunk)
        ld hl,(GraphicsTarget)
        add hl,de
        ld (GraphicsTarget),hl
        jr nc,.target
        ld hl,(GraphicsTarget+2)
        inc hl
        ld (GraphicsTarget+2),hl
.target:
        ld hl,(FastRemaining)
        or a
        sbc hl,de
        ld (FastRemaining),hl
        ; FastReadDone expects the sector containing the last byte read.
        ld a,h
        or l
        push af
        ld a,d
        srl a
        ld c,a
        ld b,0
        pop af
        jr nz,.advance_sector
        dec bc
.advance_sector:
        ld hl,(FastSector)
        add hl,bc
        ld (FastSector),hl
        jr nc,.more
        ld hl,(FastSector+2)
        inc hl
        ld (FastSector+2),hl
.more:
        ld hl,(FastRemaining)
        ld a,h
        or l
        jp nz,.next
        ld (GraphicsReply+2),a
.restore:
        call FastReadDone
.reply:
    ; Both E6 forms use the same sequence/ack exchange.
GraphicsSendReply:
        ld hl,GraphicsReply
        ld bc,8
        ld a,#77
        call Proto_Send
        jp c,GraphicsAckRejected
        ld a,#F7
        ld b,16
        call WaitLong
        jp c,GraphicsAckFailed
        jp CheckGraphicsAck

; Short E6 [seq, DAT offset, length=16384] -> 77 [seq,status]. Fill one
; aligned Evo page while SLOT1 remains available to the renderer.
ServeWarmGraphics:
        ld hl,(ProtoBuf)
        ld (GraphicsReply),hl
        ld a,1
        ld (GraphicsReply+2),a
        ld a,(WadMapped)
        or a
        jr z,GraphicsSendReply
        ld hl,(ProtoBuf+6)
        ld de,#4000
        or a
        sbc hl,de
        jr nz,GraphicsSendReply
        ld hl,(ProtoBuf+2)
        ld a,h
        and #3F
        or l
        jr nz,GraphicsSendReply
        ld (Fx+4),hl
        ld hl,(ProtoBuf+4)
        ld (Fx+6),hl
        ld (Fx+10),de
        call FastReadBegin
        jr nz,GraphicsSendReply
        ld a,#FF
        ld (FastSeqAhead),a
        call FastBuffer
        jr nz,.restore
        ld (GraphicsReply+2),a
.restore:
        ld a,(FastOutPage)
        call FastMap
        jr GraphicsSendReply
GraphicsRequest:
        dw 0
GraphicsSource: dd 0
GraphicsTarget: dd 0
GraphicsLeft: dw 0
; 77 [seq, status, DMA busy polls (2), FIFO-space polls while waiting (2), SD sectors filled].
GraphicsReply: ds 8
