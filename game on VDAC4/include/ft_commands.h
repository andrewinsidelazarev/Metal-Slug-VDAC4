// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
namespace mslug {
struct FtCommandIo {
    void* context;
    bool (*read)(void*,uint32_t,uint32_t*);
    bool (*write)(void*,uint32_t,const uint32_t*,unsigned);
    uint32_t (*millis)(void*);
    void (*yield)(void*);
    bool (*alive)(void*);
};
// Public FT812 RAM_CMD ring, executed by SLOT1's BL616 coprocessor. RAM_CMD
// wraps at 4096 bytes; never stream an array through a register's adjacent words.
class FtCommands {
public:
    // Public EVE command words, also used by prepared frame programs. BL616
    // still executes the transforms; preparing a program does no matrix math.
    static constexpr uint32_t dlstart_code=0xffffff00,identity_code=0xffffff26,
        translate_code=0xffffff27,scale_code=0xffffff28,matrix_code=0xffffff2a;
    bool start(FtCommandIo io);
    bool copy(uint32_t destination,uint32_t source,unsigned bytes);
    bool zero(uint32_t destination,unsigned bytes);
    bool write_memory(uint32_t destination,const uint32_t* words,unsigned bytes);
    bool begin();
    bool words(const uint32_t* words,unsigned count);
    bool append(uint32_t source,unsigned bytes,int x_q4=0,int y_q4=0);
    // BL616 owns matrix arithmetic. Parameters are visual transforms, 16.16;
    // negative scales reflect an object. SETMATRIX writes sampling coefficients.
    bool load_identity();
    bool translate(int32_t x_q16,int32_t y_q16);
    bool scale(int32_t x_q16,int32_t y_q16);
    bool rotate(uint16_t angle);
    bool set_matrix();
    bool swap(bool reset_translation=true);
    bool kick(); // send pending commands; do not wait for their execution
    // RAM_CMD offset where the next command word goes (after fence(): the end of everything sent).
    uint32_t write_offset() const {return write_;}
    bool fence();
    struct FenceStats {unsigned calls=0, wait_ms=0, max_ms=0;};
    FenceStats take_fence_stats(){auto stats=fence_stats_;fence_stats_={};return stats;}
    // Caller holds the FIFO producer lock across the external transfer.
    bool resync();
    // After a failed external transfer (Evo read error, a damaged INFLATE
    // stream that faulted BL616, a FIFO wait that ran out): the ring drains
    // within drain_ms, else the coprocessor restarts from an empty ring
    // (REG_CPURESET, FT81x programmer guide 5.7). Caller holds the producer
    // lock. True when the ring accepts commands again.
    // failed_read/write: the pointers as the failure left them (read 0xFFF:
    // BL616 faulted on the stream); read/write: after the recovery.
    struct Recovery {uint32_t failed_read=0,failed_write=0,read=0,write=0;bool reset=false;};
    static constexpr unsigned drain_ms=250;
    // reset: restart the coprocessor even when the ring looks drained. Any
    // transfer that stopped after it began writing RAM_CMD needs it: BL616
    // may still sit inside its INFLATE, waiting for the rest of the stream.
    bool recover(Recovery& seen,bool reset=false);
private:
    FtCommandIo io_{};
    uint32_t write_=0,read_=0;
    FenceStats fence_stats_{};
    static constexpr unsigned batch_words=1024;
    alignas(4) uint32_t pending_[batch_words]{};
    unsigned pending_count_=0;
    bool failed_=false;
    bool push(const uint32_t* words,unsigned count);
    bool flush();
    bool send(const uint32_t* words,unsigned count);
};
}
