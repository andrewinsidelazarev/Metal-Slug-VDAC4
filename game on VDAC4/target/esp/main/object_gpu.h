// SPDX-License-Identifier: MIT
#pragma once
#include "object_scene.h"
// The startup DMA check uses one 512-byte sector beyond the texture pool.
constexpr uint32_t ms_texture_end=83u*32768;
struct MsObjectMetrics {
    unsigned uploaded,copied,hits,misses,palette,words,dma,programs,tx_ms,calls,universal,hud_bytes,lookup_hits,lookup_searches;
    uint32_t wait_cycles,phases[10];
};
bool ms_object_prepare();
bool ms_object_open();
bool ms_object_step();
bool ms_object_prefetch_next(const mslug::ObjectScene&);
// Queue the missing banks of a snapshot that is shown after the current one (no list is built).
bool ms_object_lookahead(const mslug::ObjectScene&);   // false: not run now (held frame, audio), try again
// RAM_G thrash (banks reloaded soon after eviction): the renderer then queues nothing ahead.
bool ms_object_thrashing();
bool ms_object_frame(const mslug::ObjectScene&,bool retry=false);
bool ms_object_presented();
void ms_object_dma_diag(unsigned out[7]);
unsigned ms_object_held_frames();   // кадров, показанных без повторной подготовки после ожидания банков
void ms_object_lookahead_stats(unsigned& sends,unsigned& banks);
void ms_object_part_diag(unsigned& parts,unsigned& kb);
// Render wait for the command FIFO (held by the bank loader) since the last ms_object_log_packed_banks, ms.
unsigned ms_object_render_fifo_wait_ms();
// Background strips since the last call: loads, their RAM_G KiB, hint calls for strips off screen.
void ms_object_strip_stats(unsigned& loads,unsigned& kb,unsigned& hints);
bool ms_object_pending();
void ms_object_prefetch_stats(unsigned& loaded,unsigned& used,unsigned& reclaimed,unsigned& reclaimed_used);
void ms_object_log_packed_banks(bool log=true);
// USB loader per window (resets): banks, raw slices, zlib bytes, RAM_G bytes, read ms, inflate Kcycles, write ms.
void ms_object_usb_window(unsigned out[7]);
// Level prefetch plan: on (the DAT matches the plan), and per window (resets) banks it queued / times RAM_G was full.
bool ms_object_level_plan();
// RAM_G evictions of loaded banks in the window (captured prefetch, frame demand, no descriptor), loaded banks,
// their pages and the pool's pages, quick reloads, hot banks (ObjectDma::evictions; resets).
void ms_object_evictions(unsigned out[8]);
// RAM_G use by kind (ObjectDma::composition), 512-byte pages.
void ms_object_composition(unsigned out[13]);
void ms_object_level_window(unsigned& queued,unsigned& capacity);
MsObjectMetrics ms_object_metrics();
void ms_object_phases(uint32_t*);
void ms_object_close();
