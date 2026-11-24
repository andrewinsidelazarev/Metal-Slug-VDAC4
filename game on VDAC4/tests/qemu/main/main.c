// Execute the delivered Xtensa ELFs with the real firmware ELF loader. Only
// SD, FT and PCM endpoints are simulated; CPU/tasks/stacks/relocations are real.
#include "zm_app.h"
#include "esp_elf.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ft_copro.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long long __divdi3(long long,long long),__moddi3(long long,long long);
extern unsigned long long __udivdi3(unsigned long long,unsigned long long);
extern unsigned long long __ashldi3(unsigned long long,int);
extern unsigned long long __ashrdi3(unsigned long long,int);
extern unsigned long long __lshrdi3(unsigned long long,int);
extern float __divsf3(float,float);
extern double __extendsfdf2(float),__adddf3(double,double),__floatunsidf(unsigned),__divdf3(double,double),__muldf3(double,double);
extern float __truncdfsf2(double);
extern int __ledf2(double,double),__fixdfsi(double);
extern double __floatsidf(int),__subdf3(double,double);
#define CHECK(x) do{if(!(x)){printf("TEST FAIL line %d: %s\n",__LINE__,#x);fflush(stdout);abort();}}while(0)
static const zm_app_t* app;
static QueueHandle_t requests;
static uint8_t answer[8192],state[128];
static long package,trace,ramg;
static uint32_t package_size,dl_words,dl_last,game_frames,loader_frames,swap_until,pcm_frames,ft_cfg;
static uint32_t first_output_ms,last_output_ms,longest_output_gap;
static unsigned tasks,finished;
static unsigned pcm_nonzero;
static uint64_t pcm_time;
static uint32_t pcm_buffered,pcm_fraction;
static int pcm_paused;
static unsigned io_delay_per_kib,pcm_dma_frames=3840,pcm_prefill,pcm_underrun_frames;
static unsigned async_e4,pcm_underruns,line_swap_ms;
static bool input_by_frame,attract_only;
static bool pcm_starved;
static unsigned test_baseline,test_catalog_regression,test_spi_blocked,test_spi_regression,test_stack_regression,logic_frames_goal,firmware_reserve,runtime_reserve,spi_transfers,spi_blocked;
static unsigned test_ramg_regression,ramg_dma_active,ramg_overlap;
static unsigned warm_sd_pages,warm_hint_pages,warm_dma_bytes;
enum {EVO_PAGE=16384,EVO_CACHE_PAGES=48,EVO_FILL=1};
static uint32_t evo_tags[EVO_CACHE_PAGES],evo_age[EVO_CACHE_PAGES],evo_clock;
static struct {uint32_t start,end;} hints[128];
static unsigned hint_count,hint_next;
static SemaphoreHandle_t hint_mutex;
static int last_relocation;
static uint32_t command_ring[1024],command_read,command_write;
static uint32_t copro_dl[2048],copro_registers[0x600/4];
static ftc_t* cop;
static SemaphoreHandle_t fixture_io,pcm_io;
static long simcall(long code,long a,long b,long c){
  register long a2 asm("a2")=code,a3 asm("a3")=a,a4 asm("a4")=b,a5 asm("a5")=c;
  asm volatile("simcall":"+r"(a2),"+r"(a3):"r"(a4),"r"(a5):"memory");return a2;
}
static long host_open(const char* p,int write){return simcall(5,(long)p,0x8000|(write?0x301:0),0666);}
static uint32_t host_seek(long f,uint32_t n){return simcall(19,f,n,0);}
static unsigned host_read(long f,void* p,unsigned n){return simcall(3,f,(long)p,n);}
static void host_write(long f,const void* p,unsigned n){CHECK(simcall(4,f,(long)p,n)==n);}
static uint32_t millis(void){return esp_timer_get_time()/1000;}
static void delay(uint32_t ms){vTaskDelay(pdMS_TO_TICKS(ms)?pdMS_TO_TICKS(ms):1);}
static void logline(const char* fmt,...){va_list a;va_start(a,fmt);vprintf(fmt,a);va_end(a);putchar('\n');fflush(stdout);}
static void* alloc(size_t n,uint32_t caps){
  // Model the firmware's 16-byte allocation header and non-zeroed heap.
  // PSRAM requests remain strict: this is conservative versus its fallback.
  uint32_t* header=heap_caps_malloc(n+16,(caps&ZM_MEM_INTERNAL?MALLOC_CAP_INTERNAL:MALLOC_CAP_SPIRAM)|MALLOC_CAP_8BIT);
  void* p=header?header+4:NULL;
  if(p){header[0]=0x5a4d414c;memset(p,0xa5,n);}
  if(!p)logline("TEST OOM %u caps=%u PSRAM=%u",(unsigned)n,(unsigned)caps,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  return p;
}
static void release(void* p){if(p){uint32_t* header=(uint32_t*)p-4;CHECK(header[0]==0x5a4d414c);heap_caps_free(header);}}
static void* internal_holds[64];static unsigned internal_hold_count;
static void fragment_internal_heap(void){
  // Use actual TLSF allocations, not a mocked task_start error. Leave holes no
  // larger than the 23552 bytes reported by the failed physical launch.
  unsigned largest;
  while((largest=heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT))>23552){
    CHECK(internal_hold_count<64);unsigned bytes=largest-23552;if(bytes<256)bytes=256;
    void* p=heap_caps_malloc(bytes,MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);CHECK(p);internal_holds[internal_hold_count++]=p;
  }
  unsigned available=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
  CHECK(available>24576&&largest>=16384);
  logline("TEST fragmented internal heap free=%u largest=%u limit=23552",available,largest);
}
typedef struct{zm_task_fn fn;void* arg;int cpu;unsigned stack,id;} Job;
static void task(void* p){Job j=*(Job*)p;free(p);CHECK(xPortGetCoreID()==j.cpu);logline("TEST task CPU=%d",xPortGetCoreID());j.fn(j.arg);unsigned unused=uxTaskGetStackHighWaterMark(NULL);logline("TEST task stack id=%u bytes=%u used=%u free=%u",j.id,j.stack,j.stack-unused,unused);if(j.id==2)CHECK(unused>=4096);logline("TEST task exit stack_free=%u",unused);__atomic_add_fetch(&finished,1,__ATOMIC_RELEASE);vTaskDelete(NULL);}
static int task_start(zm_task_fn fn,void* arg,uint32_t stack,uint8_t priority,int8_t cpu){
  // As the VDAC4 core: ZM_TASK_STACK_PSRAM puts the stack in PSRAM (no
  // internal RAM for it). Such a task is static; deleting it keeps its stack.
  const bool psram=(stack&ZM_TASK_STACK_PSRAM)!=0;stack&=~ZM_TASK_STACK_PSRAM;
  if(tasks==2)fragment_internal_heap();
  Job* j=malloc(sizeof(Job));CHECK(j);*j=(Job){fn,arg,cpu,stack,tasks};
  if(psram)logline("TEST task id=%u PSRAM stack=%u",tasks,(unsigned)stack);
  if((psram?xTaskCreatePinnedToCoreWithCaps(task,"mslug",stack,j,priority,NULL,cpu,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT):
            xTaskCreatePinnedToCore(task,"mslug",stack,j,priority,NULL,cpu))!=pdPASS){logline("TEST task creation failed bytes=%u free=%u largest=%u",stack,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));free(j);return ZM_NO_MEMORY;}++tasks;return ZM_OK;
}
static void* mutex_create(void){return xSemaphoreCreateMutex();}
static void lock(void* p){CHECK(xSemaphoreTake(p,portMAX_DELAY)==pdTRUE);}
static void unlock(void* p){CHECK(xSemaphoreGive(p)==pdTRUE);}
static void* signal_create(void){return xSemaphoreCreateBinary();}
static void signal_give(void* p){xSemaphoreGive(p);}
static int signal_wait(void* p,uint32_t ms){return xSemaphoreTake(p,pdMS_TO_TICKS(ms))==pdTRUE?ZM_OK:ZM_TIMEOUT;}
static int reply(uint8_t code,const void* p,uint16_t n){
  if(code==0xf0||code==0xf3||code==0xf8){CHECK(n<=sizeof state);memset(state,0,sizeof state);memcpy(state,p,n);}return ZM_OK;
}
static unsigned u16(const uint8_t* p){return p[0]|(unsigned)p[1]<<8;}
static uint32_t u32(const uint8_t* p){return u16(p)|(uint32_t)u16(p+2)<<16;}
static int event(uint8_t code,const void* p,uint16_t n,uint32_t ms){
  if(code==0xe7){
    const uint8_t* b=p;CHECK(n&&b[0]&&b[0]<=128&&n==1+b[0]*6);
    lock(hint_mutex);hint_next=hint_count=0;
    for(unsigned i=0;i<b[0];++i){
      const uint8_t* row=b+1+6*i;uint32_t start=u32(row),length=u16(row+4);
      CHECK(length&&start<=package_size&&length<=package_size-start);
      uint32_t first=(start+EVO_PAGE-1)&~(EVO_PAGE-1),end=(start+length)&~(EVO_PAGE-1);
      if(first<end){hints[hint_count].start=first;hints[hint_count++].end=end;}
    }
    unlock(hint_mutex);return ZM_OK;
  }
  if(code==0xe8){CHECK(n==8);return ZM_OK;}
  CHECK((code==0xe4&&n==8)||(code==0xe6&&(n==8||n==12)));
  uint8_t packet[16]={code==0xe6&&n==8?EVO_FILL:code};memcpy(packet+1,p,n);
  return xQueueSend(requests,packet,pdMS_TO_TICKS(ms))==pdTRUE?ZM_OK:ZM_BUSY;
}
static void w16(uint8_t* p,unsigned n){p[0]=n;p[1]=n>>8;}
static void w32(uint8_t* p,uint32_t n){w16(p,n);w16(p+2,n>>16);}
static void ft_record(uint32_t at,const uint32_t* p,unsigned n);
static bool evo_ready(uint32_t page){
  for(unsigned i=0;i<EVO_CACHE_PAGES;++i)if(evo_age[i]&&evo_tags[i]==page){evo_age[i]=++evo_clock;return true;}
  return false;
}
static void evo_warm(uint32_t page){
  if(evo_ready(page))return;
  unsigned victim=0;
  for(unsigned i=1;i<EVO_CACHE_PAGES;++i)if(evo_age[i]<evo_age[victim])victim=i;
  evo_tags[victim]=page;evo_age[victim]=++evo_clock;
}
static bool next_hint(uint32_t* page){
  bool found=false;lock(hint_mutex);
  while(hint_next<hint_count&&!found){
    *page=hints[hint_next].start/EVO_PAGE;
    hints[hint_next].start+=EVO_PAGE;
    if(hints[hint_next].start==hints[hint_next].end)++hint_next;
    found=!evo_ready(*page);
  }
  unlock(hint_mutex);return found;
}
static void serve(void){
  // Evo runs independently of BL616. Keep its DMA pending while the main
  // loop continues executing the real coprocessor. A blocking delay here
  // serialized the masters and concealed the physical RAM_G FIFO failure.
  static uint8_t dma_packet[16],read_packet[16];static uint32_t dma_due,read_due;
  static bool read_pending,hint_pending;
  static uint32_t hint_page,hint_due;
  const unsigned spi_per_kib=io_delay_per_kib?1:0;
  const unsigned warm_ms=io_delay_per_kib?(io_delay_per_kib-spi_per_kib)*16+2:0;
  if(hint_pending){
    if((int32_t)(hint_due-millis())>0)return;
    evo_warm(hint_page);++warm_hint_pages;hint_pending=false;
  }
  uint8_t packet[16];
  if(__atomic_load_n(&ramg_dma_active,__ATOMIC_ACQUIRE)){
    if((int32_t)(dma_due-millis())>0)return;
    memcpy(packet,dma_packet,sizeof packet);
  }else if(read_pending){
    if((int32_t)(read_due-millis())>0)return;
    memcpy(packet,read_packet,sizeof packet);read_pending=false;
  }else{
    if(xQueueReceive(requests,packet,0)!=pdTRUE){
      if(next_hint(&hint_page)){hint_due=millis()+warm_ms;hint_pending=true;}
      return;
    }
    if(packet[0]==0xe6){
      memcpy(dma_packet,packet,sizeof packet);
      unsigned bytes=u16(packet+11);uint32_t at=u32(packet+3);
      bool warm=bytes!=0;
      if(warm)for(uint32_t page=at/EVO_PAGE;page<=(at+bytes-1)/EVO_PAGE;++page)
        if(!evo_ready(page)){warm=false;break;}
      if(warm)warm_dma_bytes+=bytes;
      dma_due=millis()+2+((bytes+1023)/1024)*(warm?spi_per_kib:io_delay_per_kib);
      __atomic_store_n(&ramg_dma_active,1,__ATOMIC_RELEASE);return;
    }
    if(packet[0]==EVO_FILL){
      uint32_t at=u32(packet+3);CHECK(u16(packet+7)==EVO_PAGE&&!(at&(EVO_PAGE-1))&&at<=package_size&&EVO_PAGE<=package_size-at);
      if(!evo_ready(at/EVO_PAGE)){
        memcpy(read_packet,packet,sizeof packet);read_due=millis()+warm_ms;read_pending=true;return;
      }
    }
    if(packet[0]==0xe4&&async_e4&&io_delay_per_kib){
      // A single serialized file request is still outstanding. The SD wait
      // elapses independently of BL616, whose polling continues meanwhile.
      memcpy(read_packet,packet,sizeof packet);
      read_due=millis()+2+((u16(packet+7)+1023)/1024)*io_delay_per_kib;
      read_pending=true;return;
    }
  }
  uint8_t* p=packet+1;
  if(packet[0]==EVO_FILL){
    uint32_t page=u32(p+2)/EVO_PAGE;
    if(!evo_ready(page)){evo_warm(page);++warm_sd_pages;}
    w16(answer,u16(p));answer[2]=0;CHECK(app->command(0x77,answer,3)==ZM_OK);return;
  }
  if(packet[0]==0xe6){
    unsigned wanted=u16(p+10),done=0;uint32_t offset=u32(p+2),target=u32(p+6);
    CHECK(wanted&&!(wanted&511)&&!(offset&511)&&!(target&3)&&target+wanted<=0x300000&&offset+wanted<=package_size);
    host_seek(package,offset);
    while(done<wanted){unsigned count=wanted-done;if(count>sizeof answer)count=sizeof answer;
      CHECK(host_read(package,answer,count)==count);
      // In real SLOT1 FT_CFG bit 2 masks Evo CS_N: DMA still completes and E6
      // still replies success, but no bytes arrive. LINK remains available.
      if(!(ft_cfg&4)&&!test_spi_blocked)ft_record(target+done,(const uint32_t*)answer,count/4);
      done+=count;}
    if((ft_cfg&4)||test_spi_blocked)++spi_blocked;else ++spi_transfers;
    if(test_spi_regression&&spi_blocked){CHECK(ft_cfg&4);logline("TEST SPI REGRESSION REPRODUCED FT_CFG=%u E6 acknowledged but SPI blocked",ft_cfg);for(;;)delay(1000);}
    __atomic_store_n(&ramg_dma_active,0,__ATOMIC_RELEASE);
    w16(answer,u16(p));answer[2]=0;CHECK(app->command(0x77,answer,3)==ZM_OK);return;
  }
  unsigned wanted=u16(p+6),done=0;CHECK(u32(p+2)+wanted<=package_size);
  if(io_delay_per_kib&&!async_e4)delay(2+((wanted+1023)/1024)*io_delay_per_kib);
  host_seek(package,u32(p+2));
  while(done<wanted){unsigned count=wanted-done;if(count>7680)count=7680;unsigned header=wanted>1016?6:4;
    w16(answer,u16(p));if(header==6)w16(answer+2,done);w16(answer+header-2,count);
    CHECK(host_read(package,answer+header,count)==count);CHECK(app->command(header==6?0x31:0x71,answer,count+header)==ZM_OK);done+=count;
  }
}
static int ft_open(uint32_t ms){logline("TEST FT RESET requested");return ZM_OK;}
static uint32_t canvas_width=1024,canvas_height=768;
static int ft_read(uint32_t at,uint32_t* p){
  if(at<0x300000){CHECK(!(at&3)&&at<=0x300000-4);lock(fixture_io);host_seek(ramg,at);CHECK(host_read(ramg,p,4)==4);unlock(fixture_io);return ZM_OK;}
  switch(at){case 0x302000:*p=0x7c;break;case 0x302034:*p=canvas_width;break;case 0x302048:*p=canvas_height;break;case 0x302070:*p=1;break;
    case 0x3020f8:*p=command_read;break;case 0x3020fc:*p=command_write;break;
    case 0x302054:*p=(int32_t)(swap_until-millis())>0?2:0;break;default:*p=0;break;}return ZM_OK;
}
static void ft_record(uint32_t at,const uint32_t* p,unsigned n){lock(fixture_io);uint32_t h[2]={at,n};host_write(trace,h,8);host_write(trace,p,n*4);
  if(at<0x300000){host_seek(ramg,at);host_write(ramg,p,n*4);}
  if(at==0x300000)dl_words=0;
  if(at>=0x300000&&at<0x302000){CHECK(at+n*4<=0x302000);memcpy((uint8_t*)copro_dl+at-0x300000,p,n*4);dl_words+=n;dl_last=p[n-1];}
  unlock(fixture_io);
}
static void ft_swap(uint32_t mode){CHECK((mode==1||mode==2)&&dl_last==0);uint32_t now=millis();swap_until=now+(mode==1?line_swap_ms:17);
  if(mode==2&&dl_words==1989)++loader_frames;else{
    if(!game_frames)first_output_ms=now;
    else if(now-last_output_ms>longest_output_gap)longest_output_gap=now-last_output_ms;
    last_output_ms=now;
    ++game_frames;if(game_frames<=3||game_frames%60==0)logline("TEST game=%u loader=%u PCM=%u stack_free=%u",game_frames,loader_frames,pcm_frames,(unsigned)uxTaskGetStackHighWaterMark(NULL));
  }
  ft_record(0x302054,&mode,1);
}
static void ramg_access(uint32_t at,unsigned n){
  static unsigned words;
  // Give asynchronous media service a chance during long BL616 memory
  // commands too. This is controlled scheduling stress, not bus timing.
  if(at<0x300000){
    words+=n;
    if(words>=256){words%=256;serve();delay(1);}
  }
  // Conservative overlap detector, not a cycle-level FIFO model. The RTL
  // regression separately reproduces actual dropped bytes and readback.
  if(at<0x300000&&__atomic_load_n(&ramg_dma_active,__ATOMIC_ACQUIRE)){
    unsigned old=__atomic_fetch_add(&ramg_overlap,1,__ATOMIC_ACQ_REL);
    if(!old)logline("TEST RAM_G contention BL616 address=%06X bytes=%u during Evo DMA",at,n*4);
  }
}
static void copro_rd(void* ctx,uint32_t at,uint32_t* words,uint32_t n){
  ramg_access(at,n);
  CHECK(!(at&3));
  if(at<0x300000){lock(fixture_io);host_seek(ramg,at);CHECK(host_read(ramg,words,n*4)==n*4);unlock(fixture_io);}
  else if(at>=0x308000&&at+n*4<=0x309000)memcpy(words,(uint8_t*)command_ring+at-0x308000,n*4);
  else if(at>=0x300000&&at+n*4<=0x302000)memcpy(words,(uint8_t*)copro_dl+at-0x300000,n*4);
  else {CHECK(at>=0x302000&&at+n*4<=0x302600);memcpy(words,(uint8_t*)copro_registers+at-0x302000,n*4);}
}
static void copro_wr(void* ctx,uint32_t at,const uint32_t* words,uint32_t n){
  ramg_access(at,n);
  if(at<0x302000){ft_record(at,words,n);return;}
  CHECK(at>=0x302000&&at+n*4<=0x302600);memcpy((uint8_t*)copro_registers+at-0x302000,words,n*4);
  if(at==FTC_REG_CMD_READ)__atomic_store_n(&command_read,*words,__ATOMIC_RELEASE);
  if(at==FTC_REG_DLSWAP&&*words)ft_swap(*words);
}
static void copro_status(void* ctx,ftc_status_t* out){memset(out,0,sizeof *out);
  out->cmd_write=__atomic_load_n(&command_write,__ATOMIC_ACQUIRE);out->cmd_read=__atomic_load_n(&command_read,__ATOMIC_ACQUIRE);
  out->cmd_dl=copro_registers[(FTC_REG_CMD_DL-FTC_REG)/4];out->dlswap=(int32_t)(swap_until-millis())>0?1:0;
}
static uint32_t copro_ms(void* ctx){return millis();}
static void copro(void){if(cop)for(unsigned n=0;n<64;++n){ftc_poll(cop);CHECK(!cop->fault);}}
static int ft_write(uint32_t at,const uint32_t* p,uint32_t n){
  if(at==0x302034||at==0x302048){
    CHECK(n==1);if(at==0x302034)canvas_width=*p;else canvas_height=*p;
    ft_record(at,p,n);return ZM_OK;
  }
  if(at>=0x308000&&at<0x309000){CHECK(at+n*4<=0x309000);memcpy((uint8_t*)command_ring+at-0x308000,p,n*4);return ZM_OK;}
  if(at==0x3020fc){
    CHECK(n==1&&!(p[0]&3)&&p[0]<4096);__atomic_store_n(&command_write,p[0],__ATOMIC_RELEASE);return ZM_OK;
  }
  if(at==0x302054){CHECK(n==1);ft_swap(*p);return ZM_OK;}ft_record(at,p,n);return ZM_OK;
}
static int link_read(uint32_t at,uint32_t* p,uint32_t n){CHECK(at==0x5c&&n==1);*p=(ft_cfg&1?1u<<27:0)|(ft_cfg&2?1u<<13:0)|(ft_cfg&4?1u<<12:0)|(__atomic_load_n(&ramg_overlap,__ATOMIC_ACQUIRE)?1u<<25:0);return ZM_OK;}
static int link_write(uint32_t at,const uint32_t* p,uint32_t n){CHECK(at==0x5c&&n==1);ft_cfg=*p;return ZM_OK;}
static void pcm_drain(void){uint64_t now=esp_timer_get_time(),elapsed=now-pcm_time;pcm_time=now;
  CHECK(elapsed<600000000);
  if(pcm_paused)return;
  uint64_t samples=elapsed*44100+pcm_fraction;unsigned played=samples/1000000;pcm_fraction=samples%1000000;
  if(played>pcm_buffered){
    pcm_underrun_frames+=played-pcm_buffered;
    if(!pcm_starved)++pcm_underruns;
    pcm_starved=true;
  }else if(played)pcm_starved=false;
  pcm_buffered=played>=pcm_buffered?0:pcm_buffered-played;
}
static int pcm_open(const zm_pcm_format_t* f){lock(pcm_io);CHECK(f->rate==44100&&f->channels==2);pcm_time=esp_timer_get_time();pcm_buffered=pcm_fraction=0;pcm_paused=1;unlock(pcm_io);return ZM_OK;}
static int pcm_write(const float* p,uint32_t n){lock(pcm_io);pcm_drain();if(n>3840-pcm_buffered)n=3840-pcm_buffered;
  for(unsigned i=0;i<n*2;++i){CHECK(isfinite(p[i])&&fabsf(p[i])<=1);if(fabsf(p[i])>0.00001f)++pcm_nonzero;}pcm_frames+=n;pcm_buffered+=n;unlock(pcm_io);return n;}
static uint32_t pcm_queued_ms(void){lock(pcm_io);pcm_drain();unsigned n=pcm_buffered*1000/44100;unlock(pcm_io);return n;}
static void pcm_flush(void){lock(pcm_io);pcm_buffered=pcm_fraction=0;pcm_time=esp_timer_get_time();unlock(pcm_io);}
static void empty(void){}
static void pause_pcm(int p){lock(pcm_io);pcm_drain();if(!p&&pcm_paused){pcm_prefill=pcm_buffered;if(pcm_dma_frames==3840)CHECK(pcm_prefill>=2048);}pcm_paused=p;unlock(pcm_io);}
static uint32_t pcm_low_latency(int on){pcm_dma_frames=on?1440:3840;return pcm_dma_frames;}
static int media(uint8_t a,uint8_t b){CHECK(a==0x31&&b==0x31);return ZM_OK;}
static esp_elf_t* load_elf(const char* name){
  char path[160];snprintf(path,sizeof path,"%s/%s",test_baseline?"build/regression/code3-555f290e":"build/esp",name);
  if(test_catalog_regression&&!strcmp(name,"mslug.app.elf"))snprintf(path,sizeof path,"build/catalog-fix-20261116/baseline/build/esp/%s",name);
  if(test_spi_regression&&!strcmp(name,"mslug.app.elf"))snprintf(path,sizeof path,"build/gpu-dma-fix-20261116/baseline/build/esp/%s",name);
  if(test_ramg_regression&&!strcmp(name,"mslug.app.elf"))snprintf(path,sizeof path,"build/spi-overflow-20261117/baseline/%s",name);
  if(test_stack_regression&&!strcmp(name,"mslug.app.elf"))snprintf(path,sizeof path,"build/logic-stack-fix-20261116/baseline/build/esp/%s",name);
  long f=host_open(path,0);CHECK(f>=0);unsigned size=simcall(19,f,0,2);host_seek(f,0);
  uint8_t* data=alloc(size,ZM_MEM_PSRAM);CHECK(data&&host_read(f,data,size)==size);simcall(6,f,0,0);
  esp_elf_t* elf=calloc(1,sizeof *elf);CHECK(elf&&esp_elf_init(elf)==0);int result=esp_elf_relocate(elf,data);release(data);
  last_relocation=result;
  logline("TEST relocate %s result=%d PSRAM=%u largest=%u",name,result,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  if(result||!elf->entry){esp_elf_deinit(elf);free(elf);return NULL;}
  logline("TEST sections data=%08X rodata=%08X bss=%08X",(unsigned)elf->sec[ELF_SEC_DATA].addr,(unsigned)elf->sec[ELF_SEC_RODATA].addr,(unsigned)elf->sec[ELF_SEC_BSS].addr);
  return elf;
}
static int module_open(const char* name,void* a,void* b,void** out,int* result){
  esp_elf_t* elf=load_elf(name);if(!elf){*out=NULL;return ZM_ERROR;}char* args[]={(char*)name,a,b,NULL};*result=elf->entry(3,args);*out=elf;return ZM_OK;
}
static void module_close(void* p){esp_elf_deinit(p);free(p);}
static void run_test(void* unused){
  uint32_t config_test[6];long config_file=host_open("build/qemu/boot-test.cfg",0);
  CHECK(config_file>=0&&host_read(config_file,config_test,sizeof config_test)==sizeof config_test);simcall(6,config_file,0,0);
  firmware_reserve=config_test[0];test_baseline=config_test[1];runtime_reserve=config_test[2];test_catalog_regression=config_test[3]&1;test_spi_blocked=(config_test[3]>>1)&1;test_spi_regression=(config_test[3]>>2)&1;test_stack_regression=(config_test[3]>>3)&1;logic_frames_goal=config_test[4];CHECK(firmware_reserve==1536*1024&&logic_frames_goal>=3000);
  io_delay_per_kib=config_test[5];
  test_ramg_regression=(config_test[3]>>4)&1;
  async_e4=(config_test[3]>>5)&1;
  input_by_frame=(config_test[3]>>6)&1;
  attract_only=(config_test[3]>>7)&1;
  line_swap_ms=config_test[3]>>8;
  if(!line_swap_ms)line_swap_ms=17;
  logline("TEST independent E4 wait=%u",async_e4);
  logline("TEST SLOT1 LINE swap delay ms=%u",line_swap_ms);
  logline("TEST input by logic frame=%u",input_by_frame);
  logline("TEST attract-only=%u",attract_only);
  void* firmware_memory=heap_caps_malloc(firmware_reserve,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);CHECK(firmware_memory);
  logline("TEST firmware reserve=%u PSRAM=%u largest=%u baseline=%u",firmware_reserve,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),test_baseline);
  char package_path[512]={0};long path_file=host_open("build/qemu/package-path.txt",0);
  CHECK(path_file>=0);unsigned path_length=host_read(path_file,package_path,sizeof package_path-1);CHECK(path_length&&path_length<sizeof package_path-1);simcall(6,path_file,0,0);
  package=host_open(package_path,0);CHECK(package>=0);package_size=simcall(19,package,0,2);
  trace=host_open("build/qemu/frames.ft",1);CHECK(trace>=0);
  ramg=simcall(5,(long)"build/qemu/ramg.bin",0x8302,0666);CHECK(ramg>=0);
  fixture_io=xSemaphoreCreateMutex();pcm_io=xSemaphoreCreateMutex();hint_mutex=xSemaphoreCreateMutex();CHECK(fixture_io&&pcm_io&&hint_mutex);
  requests=xQueueCreate(4,16);CHECK(requests);
  static const struct esp_elfsym extra[]={ESP_ELFSYM_EXPORT(memcmp),ESP_ELFSYM_EXPORT(strncmp),ESP_ELFSYM_EXPORT(snprintf),
    ESP_ELFSYM_EXPORT(memcpy),ESP_ELFSYM_EXPORT(memset),ESP_ELFSYM_EXPORT(strlen),ESP_ELFSYM_EXPORT(realloc),ESP_ELFSYM_EXPORT(__divdi3),
    ESP_ELFSYM_EXPORT(__udivdi3),ESP_ELFSYM_EXPORT(__ashldi3),ESP_ELFSYM_EXPORT(__ashrdi3),ESP_ELFSYM_EXPORT(__lshrdi3),
    ESP_ELFSYM_EXPORT(__divsf3),ESP_ELFSYM_EXPORT(__extendsfdf2),ESP_ELFSYM_EXPORT(__adddf3),ESP_ELFSYM_EXPORT(__floatunsidf),
    ESP_ELFSYM_EXPORT(__divdf3),ESP_ELFSYM_EXPORT(__muldf3),ESP_ELFSYM_EXPORT(__truncdfsf2),ESP_ELFSYM_EXPORT(__ledf2),
    ESP_ELFSYM_EXPORT(powf),ESP_ELFSYM_EXPORT(log10f),ESP_ELFSYM_EXPORT(ceilf),
    ESP_ELFSYM_EXPORT(sin),ESP_ELFSYM_EXPORT(floor),ESP_ELFSYM_EXPORT(memchr),ESP_ELFSYM_EXPORT(__moddi3),
    ESP_ELFSYM_EXPORT(__fixdfsi),ESP_ELFSYM_EXPORT(__floatsidf),ESP_ELFSYM_EXPORT(__subdf3),ESP_ELFSYM_END};
  CHECK(!esp_elf_register_symbol(extra));
  static zm_core_t core={.size=sizeof core,.abi_major=1,.abi_minor=13,.alloc=alloc,.free=release,.log=logline,.millis=millis,.delay=delay,
    .task_start=task_start,.mutex_create=mutex_create,.mutex_lock=lock,.mutex_unlock=unlock,.signal_create=signal_create,.signal_give=signal_give,.signal_wait=signal_wait,
    .reply=reply,.event=event,.pcm_open=pcm_open,.pcm_write=pcm_write,.pcm_pause=pause_pcm,.pcm_flush=pcm_flush,.pcm_close=empty,.pcm_queued_ms=pcm_queued_ms,
    .ft_open=ft_open,.ft_close=empty,.ft_write=ft_write,.ft_read=ft_read,.link_read=link_read,.link_write=link_write,.link_media=media,
    .module_open=module_open,.module_close=module_close};
  core.pcm_low_latency=pcm_low_latency;
  esp_elf_t* elf=load_elf("mslug.app.elf");CHECK(elf);char* args[]={"MSLUG.ELF",(char*)&core,(char*)&app,NULL};CHECK(elf->entry(3,args)==1&&app);CHECK(app->start(&core)==ZM_OK);
  for(uint8_t i=0;i<4;++i){uint32_t began=millis();do{
      CHECK(app->command(0x78,&i,1)==ZM_OK);
      if(state[0]==255&&test_baseline){
        CHECK(last_relocation==-12&&i>=2);CHECK(app->command(0x73,NULL,0)==ZM_OK&&state[0]==255);
        logline("TEST regression module=%u fault=%s",i,state+6);app->stop();
        while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
        module_close(elf);logline("TEST REGRESSION REPRODUCED CODE%u ENOMEM",i);for(;;)delay(1000);
      }
      CHECK(state[0]!=255);if(state[0]==1)break;CHECK(millis()-began<30000);delay(1);
    }while(1);}
  CHECK(!test_baseline);
  // Keep extra PSRAM pressure while running: the old 1-MiB model let the
  // mandatory GPU index start while the real device ran out near its end.
  firmware_memory=heap_caps_realloc(firmware_memory,runtime_reserve,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);CHECK(firmware_memory);
  // BL616 is external to ESP. Use part of the already reserved fixture memory
  // and execute its actual source on the transport's stack, never an app task.
  CHECK(sizeof(ftc_t)<=runtime_reserve);cop=firmware_memory;ftc_bus_t bus={0};bus.rd=copro_rd;bus.wr=copro_wr;bus.status=copro_status;bus.ms=copro_ms;ftc_init(cop,&bus);
  logline("TEST runtime firmware reserve=%u PSRAM=%u largest=%u",runtime_reserve,(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  uint8_t config[14];w32(config,package_size);memcpy(config+4,"MSLUG.DAT",10);CHECK(app->command(0x70,config,14)==ZM_OK&&state[0]==1);
  uint32_t began=millis(),last=0,playing=0;
  // Игровой прогон: после титров «огонь» (он же старт) раз в 0,6 с, через 8 с
  // ещё и «вправо» — профиль снимается на кадрах уровня, а не заставки.
  while(millis()-began<480000){copro();serve();uint32_t now=millis();if(input_by_frame||now-last>=20){last=now;
      static uint32_t first_playing_frame;
      static uint32_t last_key_sent;
      static uint8_t last_key=0xff;
      if(!input_by_frame){
        uint8_t key=0;
        if(!attract_only&&playing)key=((now-playing)%600<300?16:0)|(now-playing>8000?1:0);
        CHECK(app->command(0x75,&key,1)==ZM_OK);
      }
      CHECK(app->command(0x73,NULL,0)==ZM_OK);if(state[0]==255)logline("TEST module fault: %s",state+6);
      if(state[0]==255&&test_ramg_regression){
        CHECK(!strcmp((char*)state+6,"RAM_G SPI QUEUE OVERFLOW")&&ramg_overlap);app->stop();
        while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
        module_close(elf);logline("TEST RAM_G REGRESSION REPRODUCED overlaps=%u",ramg_overlap);for(;;)delay(1000);
      }
      if(state[0]==255&&test_catalog_regression){
        CHECK(!strcmp((char*)state+6,"GPU CATALOG FORMAT"));app->stop();
        while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
        module_close(elf);logline("TEST CATALOG REGRESSION REPRODUCED");for(;;)delay(1000);
      }
      if(state[0]==255&&test_spi_blocked){
        CHECK(!strcmp((char*)state+6,"GPU DMA READBACK MISMATCH")&&spi_blocked==1&&!game_frames);app->stop();
        while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
        module_close(elf);logline("TEST SPI BLOCK DETECTED before first game frame");for(;;)delay(1000);
      }
      if(state[0]==255&&test_stack_regression){
        CHECK(!strcmp((char*)state+6,"LOGIC TASK -2 STACK 24576")&&tasks==2&&!game_frames);app->stop();
        while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
        module_close(elf);logline("TEST STACK REGRESSION REPRODUCED with real fragmented internal heap");for(;;)delay(1000);
      }
      CHECK(state[0]!=255&&state[0]!=3);
      const uint32_t frame=u32(state+2);
      if(state[0]==2&&!playing){playing=now;first_playing_frame=frame;logline("TEST title running logic=%u",frame);}
      if(input_by_frame){
        const unsigned since=playing?frame-first_playing_frame:0;
        const uint8_t key=(playing&&since%36<18?16:0)|(playing&&since>=474?1:0);
        if(key!=last_key||now-last_key_sent>=100){
          CHECK(app->command(0x75,&key,1)==ZM_OK);last_key=key;last_key_sent=now;
        }
      }
      if(playing&&game_frames>=20&&u32(state+2)>=logic_frames_goal&&pcm_nonzero)break;
      if(now-began>1000&&now%1000<(input_by_frame?1u:20u))logline("TEST progress phase=%u logic=%u games=%u",state[0],u32(state+2),game_frames);
    }delay(1);
  }
  CHECK(playing&&game_frames>=20&&pcm_frames>0&&pcm_nonzero&&tasks==4&&!spi_blocked&&spi_transfers&&!ramg_overlap);
  uint32_t end=millis();
  if(end-last_output_ms>longest_output_gap)longest_output_gap=end-last_output_ms;
  logline("TEST GAMEPLAY frames=%u elapsedMs=%u maxGapMs=%u bootMs=%u",game_frames,end-first_output_ms,longest_output_gap,first_output_ms-began);
  logline("TEST logic frames=%u",u32(state+2));logline("TEST Evo SPI transfers=%u blocked=%u",spi_transfers,spi_blocked);logline("TEST RAM_G simultaneous BL616 memory accesses=%u",ramg_overlap);logline("TEST audible PCM=%u",pcm_nonzero);uint8_t exit[]={0,7};CHECK(app->command(0x75,exit,2)==ZM_OK);app->stop();
  while(__atomic_load_n(&finished,__ATOMIC_ACQUIRE)<tasks)delay(1);
  CHECK(pcm_dma_frames==3840&&pcm_prefill>=2048);
  logline("TEST PCM DMA=%u prefill=%u simulatedUnderrunFrames=%u ioDelayPerKiB=%u",pcm_dma_frames,pcm_prefill,pcm_underrun_frames,io_delay_per_kib);
  logline("TEST PCM underrunEpisodes=%u",pcm_underruns);
  logline("TEST EVO CACHE demandPages=%u aheadPages=%u dmaFromCacheBytes=%u",warm_sd_pages,warm_hint_pages,warm_dma_bytes);
  module_close(elf);logline("TEST PASS games=%u PCM=%u tasks=%u",game_frames,pcm_frames,tasks);
  for(;;)delay(1000);
}
void app_main(void){CHECK(xTaskCreatePinnedToCore(run_test,"transport",16384,NULL,1,NULL,1)==pdPASS);}
