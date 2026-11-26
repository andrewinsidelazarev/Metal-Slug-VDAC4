; E6 [seq, 1-5 x (DAT offset, RAM_G destination | size/256 << 24, stored bytes,
; stream bytes)]: 14, 26, 38, 50 or 62 bytes (one ESP event holds 63). HL = length - 12.
; One exchange carries several banks: its fixed cost (three link messages,
; the wait behind an idle read-ahead step) is paid once. Streams go in order;
; 77 status 0 = all reached RAM_G, else failed status | its index << 4.
ServePackedBatch:
        ld b,5
.size:
        dec hl
        dec hl
        ld a,h
        or l
        jr z,.ok
        ld de,10
        sbc hl,de
        jp c,Fail
        djnz .size
        jp Fail
.ok:
        ld hl,(ProtoBuf)
        ld (GraphicsReply),hl
        ld hl,ProtoBuf+2
        ld (PackedEntry),hl
        xor a
        ld (PackedDone),a
.entry:
        call ServePackedGraphics
        or a
        jr nz,.failed
        ld hl,PackedDone
        ld a,(hl)
        add a,16
        ld (hl),a
        ld hl,(PackedEntry)
        ld de,12
        add hl,de
        ld (PackedEntry),hl
        ex de,hl
        ld hl,(ProtoRxLen)
        ld bc,ProtoBuf
        add hl,bc
        or a
        sbc hl,de
        ld a,0
        jr z,.reply
        ; The next entry replaces the finished one at ProtoBuf+2.
        ex de,hl
        ld de,ProtoBuf+2
        ld bc,12
        ldir
        jr .entry
.failed:
        ld hl,PackedDone
        or (hl)
.reply:
        ld (GraphicsReply+2),a
        jp GraphicsSendReply
PackedEntry: dw 0
PackedDone: db 0

; The counters after the 77 status start from zero for every E6.
GraphicsCountReset:
        xor a
        ld hl,GraphicsReply+3
        ld b,5
.zero:
        ld (hl),a
        inc hl
        djnz .zero
        ret

; One stream described at ProtoBuf+2..13. The application owns RAM_CMD for
; the entire transaction. The zlib stream has already been padded to a dword
; and never crosses an Evo cache page. Returns A = status, 0 = in RAM_G.
ServePackedGraphics:
        ld a,1
        ld (GraphicsReply+2),a
        ld a,(WadMapped)
        or a
        jr z,.fail

        ld hl,(ProtoBuf+2)
        ld (Fx+4),hl
        ld a,h
        and 1
        or l
        jr nz,.fail
        ld a,h
        and #3F
        ld h,a
        ld de,(ProtoBuf+10)
        ld a,d
        or e
        jr z,.fail
        ld a,d
        and 1
        or e
        jr nz,.fail
        ld (Fx+10),de
        add hl,de
        jr c,.fail
        ld bc,#4000
        or a
        sbc hl,bc
        jp nc,.page_boundary
        jr .stream
.fail:
        ld a,(GraphicsReply+2)
        ret
.page_boundary:
        jr nz,.fail
.stream:
        ld hl,(ProtoBuf+12)
        ld a,h
        or l
        jr z,.fail
        ld a,l
        and 3
        jr nz,.fail
        ld (PackedStreamLeft),hl
        ex de,hl
        or a
        sbc hl,de
        jr c,.fail

        ; Top byte of the RAM_G address: inflated size / 256 (0 = 32 KiB).
        ld a,(ProtoBuf+9)
        ld d,a
        ld e,0
        or a
        jr nz,.sized
        ld d,#80
.sized:
        xor a
        ld (ProtoBuf+9),a
        ld hl,(ProtoBuf+6)
        ld (PackedTarget),hl
        ld a,l
        and 3
        jr nz,.fail
        add hl,de
        ld (PackedExpectedEnd),hl
        ld hl,(ProtoBuf+8)
        ld (PackedTarget+2),hl
        ld de,0
        adc hl,de
        jr c,.fail
        ld (PackedExpectedEnd+2),hl
        ld de,#30
        or a
        sbc hl,de
        jr c,.target_ok
        jr nz,.fail
        ld hl,(PackedExpectedEnd)
        ld a,h
        or l
        jr nz,.fail
.target_ok:
        ld hl,(ProtoBuf+4)
        ld (Fx+6),hl
        call FastReadBegin
        jr nz,.fail
        xor a
        ld (FastSeqAhead),a
        call FastDmaWindow
        jr nz,.restore
        ld (PackedCursor),hl
.cache_next:
        ; The first window may cover only part of the cached page. All
        ; remaining windows have the same tag and the same mapped Evo page.
        ld hl,(FastRemaining)
        or a
        sbc hl,de
        ld (FastRemaining),hl
        jr z,.inflate
        ld a,d
        srl a
        ld c,a
        ld b,0
        ld hl,(FastSector)
        add hl,bc
        ld (FastSector),hl
        jr nc,.cache_window
        ld hl,(FastSector+2)
        inc hl
        ld (FastSector+2),hl
.cache_window:
        call FastDmaWindow
        jr z,.cache_next
        jr .restore
.inflate:
        ; Status 2 means the command FIFO may have started consuming data.
        ld a,2
        ld (GraphicsReply+2),a
        call PackedInflate
        jr c,.restore
        ld (GraphicsReply+2),a
.restore:
        call FastReadDone
        jp .fail

PackedInflate:
        ld a,8
        ld (PackedHeaderBytes),a
        ld hl,#0FFC
        call PackedWaitSpace
        ret c
        jr .choose
.more:
        ; Avoid sending tiny byte ranges while the previous burst drains.
        ld hl,(PackedStreamLeft)
        ld de,8
        add hl,de
        ld a,h
        cp 4
        jr c,.threshold
        ld hl,1024
.threshold:
        call PackedWaitSpace
        ret c
.choose:
        ld a,(PackedHeaderBytes)
        ld e,a
        ld d,0
        or a
        sbc hl,de
        ld de,(PackedStreamLeft)
        or a
        sbc hl,de
        jr c,.partial
        ld de,8
        or a
        sbc hl,de
        jr c,.all_payload
        ld a,1
        jr .all
.all_payload:
        xor a
.all:
        ld hl,(PackedStreamLeft)
        jr .send
.partial:
        add hl,de
        xor a
.send:
        ld (PackedChunk),hl
        ld (PackedTrailer),a
        call PackedSendChunk
        ret c
        ld a,(PackedTrailer)
        or a
        jr nz,.finish
        ld de,(PackedChunk)
        ld hl,(PackedCursor)
        add hl,de
        ld (PackedCursor),hl
        ld hl,(PackedStreamLeft)
        or a
        sbc hl,de
        ld (PackedStreamLeft),hl
        jr .more
.finish:
        ld hl,#0FFC
        call PackedWaitSpace
        ret c
        ; CMD_GETPTR wrote the actual output end at the last FIFO word.
        ld a,#30
        ld de,#20FC
        call FtRd32
        ld hl,(FtBuf)
        dec hl
        dec hl
        dec hl
        dec hl
        ld a,h
        and #0F
        or #80
        ld d,a
        ld e,l
        ld a,#30
        call FtRd32
        ld hl,(FtBuf)
        ld de,(PackedExpectedEnd)
        or a
        sbc hl,de
        jr nz,.wrong_size
        ld hl,(FtBuf+2)
        ld de,(PackedExpectedEnd+2)
        or a
        sbc hl,de
        jr nz,.wrong_size
        xor a
        ret
.wrong_size:
        ; Status 5: GETPTR end is not destination + the requested size.
        ld a,5
        ld (GraphicsReply+2),a
        scf
        ret

; HL is minimum free FIFO bytes. Return the actual free bytes or carry
; on a coprocessor fault or timeout; the E6 status then says which:
; 3 BL616 fault (REG_CMD_READ 0xFFF) or REG_CMDB_SPACE invalid,
; 4 the FIFO did not free in time. One bad SPI read is read again.
PackedWaitSpace:
        ld (PackedNeeded),hl
        ld hl,4096
        ld (PackedTries),hl
        xor a
        ld (PackedInvalid),a
.poll:
        call .space
        jr nz,.invalid
        ld de,(PackedNeeded)
        or a
        sbc hl,de
        jr nc,.confirm
        ; Not enough room yet. A faulted BL616 never frees it, and the FPGA
        ; keeps REG_CMDB_SPACE aligned then: look at REG_CMD_READ itself.
        ld a,#30
        ld de,#20F8
        call FtRd32
        ld hl,(FtBuf)
        ld de,#0FFF
        or a
        sbc hl,de
        jr z,.invalid
        xor a
        ld (PackedInvalid),a
.again:
        ld hl,(GraphicsReply+5)
        inc hl
        ld (GraphicsReply+5),hl
        ld hl,(PackedTries)
        dec hl
        ld (PackedTries),hl
        ld a,h
        or l
        jr nz,.poll
        ld a,4
        jr .fail
.invalid:
        ld a,(PackedInvalid)
        inc a
        ld (PackedInvalid),a
        cp 8
        jr c,.again
        ld a,3
.fail:
        ld (GraphicsReply+2),a
        scf
        ret
.confirm:
        ; The FPGA reads REG_CMDB_SPACE byte by byte: a BL616 REG_CMD_READ
        ; update between the bytes tears it (low byte old, high byte new). Torn,
        ; it can show more room than there is (the chunk then overwrites data
        ; BL616 has not read: a broken stream, st=3) or an empty FIFO with
        ; GETPTR still queued (st=5). The smaller of two reads in a row never
        ; exceeds the room after the second one.
        add hl,de
        ld (PackedFirst),hl
        call .space
        jr nz,.invalid
        ld de,(PackedFirst)
        or a
        sbc hl,de
        jr c,.second
        ex de,hl
        jr .room
.second:
        add hl,de
.room:
        ld de,(PackedNeeded)
        or a
        sbc hl,de
        jr c,.again
        add hl,de
        or a
        ret

; HL = REG_CMDB_SPACE; NZ when it is not a FIFO size (a bad SPI read).
.space:
        ld a,#30
        ld de,#2574
        call FtRd32
        ld hl,(FtBuf)
        ld a,l
        and 3
        ret nz
        ld a,h
        and #F0
        ret

PackedSendChunk:
        call FtOn
        ld a,#B0
        out (#57),a
        ld a,#25
        out (#57),a
        ld a,#78
        out (#57),a
        ld a,(PackedHeaderBytes)
        or a
        jr z,.data
        xor a
        ld (PackedHeaderBytes),a
        ld hl,PackedInflateHeader
        call PackedOut8
.data:
        call PackedSendDma
        jr c,.failed
        ld a,(PackedTrailer)
        or a
        jr z,.end
        ld hl,PackedGetPtr
        call PackedOut8
.end:
        call FtOff
        or a
        ret
.failed:
        call FtOff
        scf
        ret

PackedOut8:
        ld bc,#0857
        otir
        ret

; 512-byte repetitions plus one exact 4-byte-aligned tail use the
; same FT chip select as the command header and result slot.
PackedSendDma:
        ld hl,(PackedChunk)
        ld a,h
        or l
        ret z
        ld hl,(PackedCursor)
        ld bc,TS_DMASADDRL
        call SpiLink_DmaAddr
        ld hl,(PackedChunk)
        ld a,h
        srl a
        jr z,.tail
        dec a
        ld b,high TS_DMANUM
        out (c),a
        ld b,high TS_DMALEN
        ld a,255
        out (c),a
        call PackedDmaRun
        ret c
.tail:
        ld hl,(PackedChunk)
        ld a,h
        and 1
        ld h,a
        or l
        ret z
        srl h
        rr l
        ld b,high TS_DMALEN
        ld a,l
        dec a
        out (c),a
        ld b,high TS_DMANUM
        xor a
        out (c),a
PackedDmaRun:
        ld b,high TS_DMACTR
        ld a,TS_DMA_RAM_SPI
        out (c),a
        ld de,4096
.wait:
        in a,(c)
        rla
        jr nc,.done
        dec de
        ld a,d
        or e
        jr nz,.wait
        scf
        ret
.done:
        ; DMA busy polls (49 T each) for the 77 reply.
        ld hl,4096
        or a
        sbc hl,de
        ld de,(GraphicsReply+3)
        add hl,de
        ld (GraphicsReply+3),hl
        or a
        ret

PackedInflateHeader:
        dd #FFFFFF22
PackedTarget: dd 0
PackedGetPtr: dd #FFFFFF23,#DEADBEEF
PackedExpectedEnd: dd 0
PackedCursor: dw 0
PackedStreamLeft: dw 0
PackedChunk: dw 0
PackedNeeded: dw 0
PackedTries: dw 0
PackedFirst: dw 0
PackedInvalid: db 0
PackedHeaderBytes: db 0
PackedTrailer: db 0
