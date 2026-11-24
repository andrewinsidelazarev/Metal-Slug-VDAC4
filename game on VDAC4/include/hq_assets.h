// SPDX-License-Identifier: MIT
#pragma once
#include "ft_video.h"
#include <atomic>
namespace mslug {
// The I/O worker prepares the required recipes for the next image. cell()
// reads resident recipes and can wait for an outstanding asynchronous job.
class HqAssets {
public:
    ~HqAssets();
    bool start(AssetReader reader,VideoAssets cache,VideoIo io,uint32_t offset,uint32_t bytes);
    void begin_component();
    bool require(unsigned set,unsigned code,unsigned use=0);
    void advance(unsigned use){consumer_.store(use,std::memory_order_release);}
    bool prepare();
    bool prefetch();
    bool finish();
    bool worker_step();
    const uint16_t* cell(unsigned set,unsigned code);
    const char* error() const{return error_;}
    unsigned decodes() const{return decodes_;}
    unsigned hits() const{return hits_;}
    unsigned atlas_reads() const{return atlas_reads_;}
    unsigned atlas_bytes() const{return atlas_bytes_;}
private:
    static constexpr unsigned groups=8704,page_bytes=4096,pages=72,slots=256,jobs=1024;
    struct Cell {uint32_t code=~0u,age=0;uint16_t pixels[1120]{};} cells_[16];
    struct Atlas {uint8_t* data=nullptr;uint16_t group=65535,mask=0,item=65535;uint32_t bytes=0,epoch=0,age=0;} atlases_[slots];
    alignas(4) uint16_t empty_[1120]{};
    alignas(4) uint32_t directory_[groups+1]{};
    uint8_t blank_[139264/8]{},needed_bits_[groups/8]{};
    uint16_t needed_[jobs]{};
    uint16_t needed_masks_[jobs]{};
    unsigned last_use_[jobs]{};
    std::atomic<int> ready_[jobs]{};
    VideoRange ranges_[256]{};
    struct Source {uint16_t group=65535,offsets[16]{},spans[16]{};uint32_t age=0;} sources_[128];
    unsigned source_clock_=0,staged_source_=128,source_shift_=0;
    uint16_t read_mask_=0;
    alignas(4) uint8_t transfer_[32768]{};
    unsigned last_group_=groups,last_needed_=0;
    unsigned needed_count_=0,resident_bytes_=0,epoch_=0,atlas_clock_=0;
    AssetReader reader_{};VideoIo io_{};
    uint32_t base_=0,bytes_=0,clock_=0;
    unsigned decodes_=0,hits_=0,atlas_reads_=0,atlas_bytes_=0;
    const char* error_="HQ NOT OPEN";
    std::atomic<unsigned> job_{0};
    unsigned next_job_=0;
    unsigned staged_size_=0,current_job_=jobs;
    unsigned io_progress_=0;
    bool forced_=false;
    std::atomic<unsigned> consumer_{0};
    std::atomic<int> demand_{-1};
    const uint16_t* fail(const char* message){error_=message;return nullptr;}
    int find(unsigned group) const;
    int allocate(unsigned group,unsigned bytes);
    void erase(unsigned slot);
    bool blank(unsigned set,unsigned code) const;
    int load(unsigned item);
    int source(unsigned group) const;
    uint16_t source_mask(const Source* source,uint16_t cells,unsigned shift,unsigned size) const;
};
}
