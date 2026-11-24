// SPDX-License-Identifier: MIT
#include "async_assets.h"
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
using namespace mslug;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
struct Fixture {
    std::mutex metadata, gate;
    std::condition_variable cv;
    bool hold = false, entered = false, fail = false;
    std::vector<uint32_t> reads;
    std::vector<unsigned> lengths;
    uint8_t storage[8 * AsyncAssets::block_bytes] = {};
    static void lock(void* p) { static_cast<Fixture*>(p)->metadata.lock(); }
    static void unlock(void* p) { static_cast<Fixture*>(p)->metadata.unlock(); }
    static bool read(void* p, uint32_t offset, uint8_t* out, unsigned bytes) {
        auto& f = *static_cast<Fixture*>(p);
        // A renderer operation must remain possible while the reader is blocked.
        CHECK(f.metadata.try_lock()); f.metadata.unlock();
        std::unique_lock<std::mutex> guard(f.gate);
        f.reads.push_back(offset); f.entered = true; f.cv.notify_all();
        f.lengths.push_back(bytes);
        f.cv.wait(guard, [&] { return !f.hold; });
        for(unsigned i=0;i<bytes;++i)out[i]=uint8_t((offset+i)/AsyncAssets::block_bytes+1);
        return !f.fail;
    }
    AsyncAssets cache(unsigned blocks = 3, uint32_t size = 8 * AsyncAssets::block_bytes,unsigned ahead=1) {
        return AsyncAssets(storage, blocks, size, {this, lock, unlock}, {this, read},ahead);
    }
};
int main(int argc,char** argv) {
    {
        Fixture f;auto cache=f.cache(1);CHECK(cache.hint(5)==AssetStatus::pending&&f.reads.empty());
        auto frame=cache.begin_frame();CHECK(cache.release_frame(frame));CHECK(cache.worker_step());
        frame=cache.begin_frame();CHECK(cache.request(frame,5,255)==AssetStatus::ready&&cache.view(frame,5)[0]==6);
        CHECK(cache.hint(6)==AssetStatus::busy);CHECK(cache.release_frame(frame));
        // Once unpinned, a ready block may be reused for speculative data.
        CHECK(cache.hint(6,254)==AssetStatus::pending);
        frame=cache.begin_frame();CHECK(cache.release_frame(frame)&&cache.worker_step());
        frame=cache.begin_frame();CHECK(cache.request(frame,6)==AssetStatus::ready&&cache.view(frame,6)[0]==7);
        CHECK(cache.hint(UINT32_MAX)==AssetStatus::invalid);
    }
    if(argc==2&&!std::strcmp(argv[1],"--expect-old-overread")){
        Fixture f;auto cache=f.cache(1,64*2048,16);auto frame=cache.begin_frame();
        CHECK(cache.request(frame,31,255)==AssetStatus::pending);CHECK(cache.worker_step());
        CHECK(f.reads[0]==16*2048&&f.lengths[0]==32768&&cache.view(frame,31)[0]==32);
        std::puts("REPRODUCED: 32768 bytes read for one 2048-byte destination; 30720 bytes discarded");return 0;
    }
    {
        Fixture f; auto cache = f.cache();
        auto old = cache.begin_frame(), current = cache.begin_frame(), next = cache.begin_frame();
        CHECK(!cache.begin_frame().serial);
        CHECK(cache.request(old, 0) == AssetStatus::pending);
        CHECK(cache.request(current, 0) == AssetStatus::pending); // coalesce
        CHECK(f.reads.empty()); CHECK(!cache.view(old, 0));
        CHECK(cache.worker_step()); CHECK(f.reads.size() == 1);
        CHECK(cache.status(old) == AssetStatus::ready);
        const uint8_t* stable = cache.view(old, 0); CHECK(stable && stable[0] == 1);
        CHECK(cache.request(current, 1) == AssetStatus::pending);
        CHECK(cache.request(next, 2, 5) == AssetStatus::pending);
        CHECK(cache.worker_step()); CHECK(f.reads.back() == 4096); // audio/high priority first
        CHECK(cache.worker_step()); CHECK(!cache.worker_step());
        CHECK(cache.request(next, 3) == AssetStatus::busy); CHECK(stable[0] == 1);
        CHECK(cache.release_frame(old)); CHECK(!cache.release_frame(old));
        CHECK(cache.request(next, 3) == AssetStatus::busy); // current still pins 0 and 1
        CHECK(cache.release_frame(current));
        CHECK(cache.request(next, 3) == AssetStatus::pending);
        CHECK(!cache.view(old, 0)); // stale ticket cannot observe reused storage
        CHECK(cache.worker_step()); CHECK(cache.status(next) == AssetStatus::ready);
        CHECK(cache.request(next, UINT32_MAX) == AssetStatus::invalid);
    }
    {
        Fixture f; auto cache = f.cache(1); auto frame = cache.begin_frame();
        CHECK(cache.request(frame, 0) == AssetStatus::pending);
        { std::lock_guard<std::mutex> lock(f.gate); f.hold = true; }
        std::thread worker([&] { CHECK(cache.worker_step()); });
        { std::unique_lock<std::mutex> lock(f.gate); f.cv.wait(lock, [&] { return f.entered; }); }
        CHECK(cache.status(frame) == AssetStatus::pending); CHECK(!cache.view(frame, 0));
        CHECK(cache.release_frame(frame)); auto replacement = cache.begin_frame();
        CHECK(cache.request(replacement, 1) == AssetStatus::busy); // no overwrite during DMA
        { std::lock_guard<std::mutex> lock(f.gate); f.hold = false; f.cv.notify_all(); }
        worker.join(); CHECK(cache.request(replacement, 1) == AssetStatus::pending);
        CHECK(cache.worker_step()); CHECK(cache.view(replacement, 1)[0] == 2);
    }
    {
        Fixture f; auto cache = f.cache(1, 2051); auto frame = cache.begin_frame();
        CHECK(cache.request(frame, 1) == AssetStatus::pending); CHECK(cache.worker_step());
        const uint8_t* bytes = cache.view(frame, 1); CHECK(bytes[2] == 2 && bytes[3] == 0);
        CHECK(cache.release_frame(frame)); frame = cache.begin_frame(); f.fail = true;
        CHECK(cache.request(frame, 0) == AssetStatus::pending); CHECK(cache.worker_step());
        CHECK(cache.status(frame) == AssetStatus::failed); CHECK(!cache.view(frame, 0));
    }
    {
        Fixture f;auto cache=f.cache(8,8*2048,4);auto current=cache.begin_frame();
        CHECK(cache.request(current,5,255)==AssetStatus::pending);CHECK(cache.worker_step());
        CHECK(f.reads.size()==1&&f.reads[0]==5*2048&&f.lengths[0]==3*2048);
        for(unsigned key=5;key<8;++key){CHECK(cache.request(current,key)==AssetStatus::ready);CHECK(cache.view(current,key)[2047]==key+1);}
        const uint8_t* stable=cache.view(current,5);auto future=cache.begin_frame();
        CHECK(cache.request(future,0,255)==AssetStatus::pending); // звук: упреждающее чтение 0..3
        {std::lock_guard<std::mutex> lock(f.gate);f.hold=true;f.entered=false;}
        std::thread worker([&]{CHECK(cache.worker_step());});
        {std::unique_lock<std::mutex> lock(f.gate);f.cv.wait(lock,[&]{return f.entered;});}
        CHECK(cache.release_frame(future));CHECK(cache.status(current)==AssetStatus::ready&&stable[0]==6);
        future=cache.begin_frame();CHECK(cache.request(future,2)==AssetStatus::pending);
        {std::lock_guard<std::mutex> lock(f.gate);f.hold=false;f.cv.notify_all();}worker.join();
        CHECK(cache.status(future)==AssetStatus::ready&&cache.view(future,2)[0]==3&&stable[0]==6);
        CHECK(f.reads.size()==2);
    }
    {
        Fixture f;auto cache=f.cache(8,7*2048+3,8);auto frame=cache.begin_frame();
        CHECK(cache.request(frame,7,255)==AssetStatus::pending);CHECK(cache.worker_step());
        CHECK(f.reads[0]==7*2048&&f.lengths[0]==3);const uint8_t* p=cache.view(frame,7);CHECK(p[2]==8&&p[3]==0&&p[2047]==0);
    }
    {
        // Графика читает только заказанные подряд блоки, без упреждения.
        Fixture f;auto cache=f.cache(8,8*2048,4);auto frame=cache.begin_frame();
        CHECK(cache.request(frame,1)==AssetStatus::pending);CHECK(cache.request(frame,2)==AssetStatus::pending);
        CHECK(cache.worker_step());CHECK(f.reads.size()==1&&f.reads[0]==2048&&f.lengths[0]==2*2048);
        CHECK(cache.request(frame,3)==AssetStatus::pending);
    }
    {
        // With only one cache block available, a 32-KiB read would discard
        // 30 KiB. Request only the block that has a reserved destination.
        Fixture f;auto cache=f.cache(1,64*2048,16);auto frame=cache.begin_frame();
        CHECK(cache.request(frame,31,255)==AssetStatus::pending);CHECK(cache.worker_step());
        CHECK(f.reads[0]==31*2048&&f.lengths[0]==2048&&cache.view(frame,31)[0]==32);
        std::puts("One retained 2-KiB block: read exactly 2 KiB (old path read 32 KiB)");
    }
    {
        // A ready neighbour ends a burst; immutable pinned bytes are not read
        // a second time just to fill the original aligned window.
        Fixture f;auto cache=f.cache(8,8*2048,4);auto frame=cache.begin_frame();
        CHECK(cache.request(frame,4)==AssetStatus::pending);CHECK(cache.worker_step());
        auto* stable=cache.view(frame,4);CHECK(stable&&stable[0]==5);
        CHECK(cache.request(frame,3,255)==AssetStatus::pending);CHECK(cache.worker_step());
        CHECK(f.reads[1]==3*2048&&f.lengths[1]==2048&&stable==cache.view(frame,4)&&stable[0]==5);
    }
    std::puts("async assets: bounded forward read-ahead, no reread of ready data, no discarded overread, priority, pins, cancellation, EOF and I/O failures passed");
}
