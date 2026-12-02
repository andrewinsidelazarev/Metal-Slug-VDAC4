// SPDX-License-Identifier: MIT
#include "zoom_catalog.h"
#include "object_key.h"
#include <cstring>
#include <new>

namespace mslug {
namespace {

uint16_t half(const uint8_t* p) {
    return uint16_t(p[0] | unsigned(p[1]) << 8);
}

uint32_t word(const uint8_t* p) {
    return half(p) | uint32_t(half(p + 2)) << 16;
}

// Ключи сравниваются по первым 64 битам: столько их хранит ZoomColumnCatalog::Entry (k28).
int compare(const uint32_t* a, const uint32_t* b) {
    for (unsigned i = 0; i < 2; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

constexpr unsigned opacity_row_bytes = 12, opacity_footer_bytes = 24;
constexpr unsigned opacity_memory_limit = 192 * 1024;

uint32_t opacity_crc(const uint8_t* data,unsigned bytes) {
    uint32_t crc=~0u;
    for(unsigned i=0;i<bytes;++i){
        crc^=data[i];
        for(unsigned bit=0;bit<8;++bit)crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));
    }
    return ~crc;
}

int compare_opacity(const uint8_t* row,uint32_t payload,unsigned stride,unsigned rows) {
    const uint32_t location=word(row);
    if(location!=payload)return location<payload?-1:1;
    const unsigned width=half(row+4);
    if(width!=stride)return width<stride?-1:1;
    const unsigned height=half(row+6);
    return height==rows?0:height<rows?-1:1;
}

}  // namespace

ZoomColumnCatalog::~ZoomColumnCatalog() { close(); }

void ZoomColumnCatalog::close() {
    for (auto*& block : entries_) {
        if (!block) continue;
        io_.deallocate(io_.context, block);
        block = nullptr;
    }
    if(opacity_){io_.deallocate(io_.context,opacity_);opacity_=nullptr;}
    opacity_count_=opacity_bytes_=0;
    length_ = 0;
    count_ = 0;
}

bool ZoomColumnCatalog::fail(const char* error) {
    close();
    error_ = error;
    return false;
}

bool ZoomColumnCatalog::start(AssetReader reader, VideoIo io, uint32_t file, unsigned bytes) {
    if (length_) {
        error_ = "ZCOL ALREADY OPEN";
        return false;
    }
    if (!reader.read_at || !io.allocate || !io.deallocate || bytes < bank_bytes ||
        file % bank_bytes || bytes % bank_bytes || bytes > UINT32_MAX - file)
        return fail("ZCOL BOUNDS");

    uint8_t header[32];
    if (!reader.read_at(reader.context, file, header, sizeof header))
        return fail("ZCOL HEADER READ");
    const unsigned count = word(header + 8);
    const uint32_t data_at = word(header + 12);
    const bool tail_index = !std::memcmp(header, "MSZCOL02", 8);
    const uint32_t index_at = tail_index ? word(header + 24) : uint32_t(sizeof header);
    if ((!tail_index && std::memcmp(header, "MSZCOL01", 8)) || count > blocks * chunk ||
        data_at < bank_bytes || data_at % bank_bytes || data_at > bytes ||
        (tail_index ? (index_at <= data_at || index_at % bank_bytes || index_at > bytes ||
                       count > (bytes - index_at) / row_bytes) :
                      (word(header + 24) || count > (data_at - sizeof header) / row_bytes)) ||
        word(header + 16) != bytes || word(header + 20) != bank_bytes ||
        word(header + 28))
        return fail("ZCOL HEADER FORMAT");

    io_ = io;
    base_ = file;
    data_at_ = data_at;
    length_ = bytes;
    // Строки DAT (24 байта) читаются кусками по chunk во временный буфер и сжимаются в Entry (12 байт).
    auto* rows_buffer = static_cast<uint8_t*>(io_.allocate(io_.context, chunk * row_bytes));
    if (!rows_buffer) return fail("ZCOL INDEX MEMORY");
    const char* problem = nullptr;
    for (unsigned first = 0; first < count && !problem; first += chunk) {
        const unsigned remain = count - first;
        const unsigned rows = remain < chunk ? remain : chunk;
        auto* block = static_cast<Entry*>(io_.allocate(io_.context, rows * sizeof(Entry)));
        if (!block) { problem = "ZCOL INDEX MEMORY"; break; }
        entries_[first / chunk] = block;
        if (!reader.read_at(reader.context, file + index_at + first * row_bytes, rows_buffer, rows * row_bytes)) {
            problem = "ZCOL INDEX READ"; break;
        }
        for (unsigned n = 0; n < rows; ++n) {
            const auto* row = rows_buffer + n * row_bytes;
            const uint32_t offset = word(row + 16);
            const unsigned bytes = half(row + 20), flags = half(row + 22);
            const Entry value{
                {word(row), word(row + 4)},
                (offset / 512u) | uint32_t(bytes / 16u) << 20 | uint32_t(flags) << 30,
            };
            if ((first + n && compare(entry(first + n - 1).key, value.key) >= 0) ||
                !bytes || bytes > max_entry_bytes || bytes % 16 ||
                flags > transparent || offset % 512 || offset / 512u > 0xfffffu) { problem = "ZCOL INDEX FORMAT"; break; }
            if (flags == transparent) {
                if (offset) { problem = "ZCOL TRANSPARENT OFFSET"; break; }
            } else {
                ObjectAssets::Range bank{};
                if ((tail_index && offset >= index_at) || !range(value, bank)) { problem = "ZCOL BITMAP RANGE"; break; }
            }
            block[n] = value;
        }
    }
    io_.deallocate(io_.context, rows_buffer);
    if (problem) return fail(problem);
    count_ = count;
    build_key_ranges(key_ranges_,count,[this](unsigned i){return entry(i).key[0];});
    load_opacity(reader);
    error_ = "";
    return true;
}

void ZoomColumnCatalog::load_opacity(AssetReader reader) {
    // Unrecognized, damaged or unavailable optional metadata leaves the
    // standard ZCOL index and its existing opaque bounds usable.
    uint32_t last_bitmap_bank=data_at_;
    for(unsigned i=0;i<count_;++i){const auto& tile=entry(i);
        if(tile.flags()==transparent)continue;
        const uint32_t end=(tile.offset()&~(bank_bytes-1))+bank_bytes;
        if(end>last_bitmap_bank)last_bitmap_bank=end;
    }
    // The normal catalogue ends with the last occupied bank. Never read
    // a live bitmap bank while probing for trailing optional metadata.
    if(last_bitmap_bank>=length_)return;
    uint8_t footer[opacity_footer_bytes];
    const uint32_t footer_at=length_-sizeof footer;
    if(!reader.read_at(reader.context,base_+footer_at,footer,sizeof footer)||
       std::memcmp(footer,"MSOPAC01",8))return;
    const unsigned bytes=word(footer+8),rows=word(footer+16);
    if(!rows||rows>bytes/opacity_row_bytes||bytes>opacity_memory_limit||word(footer+20)||
       bytes>footer_at||footer_at-bytes<last_bitmap_bank)return;
    const uint32_t body_at=footer_at-bytes;
    auto* body=static_cast<uint8_t*>(io_.allocate(io_.context,bytes));
    if(!body)return;
    bool valid=true;
    for(unsigned at=0;valid&&at<bytes;){
        unsigned chunk=bytes-at;
        if(chunk>8192)chunk=8192;
        valid=reader.read_at(reader.context,base_+body_at+at,body+at,chunk);
        at+=chunk;
    }
    if(valid)valid=opacity_crc(body,bytes)==word(footer+12);
    const unsigned directory_bytes=rows*opacity_row_bytes;
    for(unsigned i=0;valid&&i<rows;++i){
        const auto* row=body+i*opacity_row_bytes;
        const uint32_t payload=word(row);
        const unsigned stride=half(row+4),height=half(row+6),at=word(row+8);
        valid=payload>=2048&&!(payload&255)&&payload<base_+body_at&&
              stride>=1&&stride<=16&&height>=1&&height<=1024&&
              at>=directory_bytes&&at<=bytes&&!(at&1)&&height<=((bytes-at)/2)&&
              (!i||compare_opacity(row-opacity_row_bytes,payload,stride,height)<0);
        if(valid&&stride<16){
            const unsigned limit=1u<<stride;
            for(unsigned y=0;y<height;++y)if(half(body+at+2*y)>=limit){valid=false;break;}
        }
    }
    if(!valid){io_.deallocate(io_.context,body);return;}
    opacity_=body;opacity_count_=rows;opacity_bytes_=bytes;
}

const uint8_t* ZoomColumnCatalog::opacity(uint32_t payload,unsigned stride,unsigned rows) const {
    unsigned first=0,end=opacity_count_;
    while(first<end){
        const unsigned mid=first+(end-first)/2;
        if(compare_opacity(opacity_+mid*opacity_row_bytes,payload,stride,rows)<0)first=mid+1;
        else end=mid;
    }
    if(first==opacity_count_)return nullptr;
    const auto* row=opacity_+first*opacity_row_bytes;
    return compare_opacity(row,payload,stride,rows)==0?opacity_+word(row+8):nullptr;
}

const ZoomColumnCatalog::Entry* ZoomColumnCatalog::find(const uint32_t key[4]) const {
    if(!count_)return nullptr;
    const unsigned prefix=key[0]>>24, limit=key_ranges_[prefix+1];
    unsigned first=key_ranges_[prefix], end=limit;
    while (first < end) {
        const unsigned mid = first + (end - first) / 2;
        if (compare(entry(mid).key, key) < 0) first = mid + 1;
        else end = mid;
    }
    if (first < limit && compare(entry(first).key, key) == 0) return &entry(first);
    return nullptr;
}

bool ZoomColumnCatalog::bank_file(uint32_t section_offset, uint32_t& file) const {
    if (section_offset % bank_bytes || section_offset < data_at_ || section_offset >= length_)
        return false;
    for (unsigned i = 0; i < count_; ++i) {
        const auto& value = entry(i);
        if (value.flags() == transparent || value.offset() / bank_bytes != section_offset / bank_bytes)
            continue;
        file = base_ + section_offset;
        return true;
    }
    return false;
}

bool ZoomColumnCatalog::range(const Entry& value, ObjectAssets::Range& out) const {
    const uint32_t offset = value.offset();
    const unsigned bytes = value.bytes();
    if (!length_ || value.flags() > opaque || offset < data_at_ ||
        offset >= length_ || !bytes || bytes > max_entry_bytes)
        return false;
    const unsigned within = offset % bank_bytes;
    if (bytes > bank_bytes - within) return false;
    out = {base_ + offset - within, bank_bytes, within};
    return true;
}

}  // namespace mslug
