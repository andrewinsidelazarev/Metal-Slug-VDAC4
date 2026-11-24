// SPDX-License-Identifier: MIT
// This translation unit keeps SpeexDSP's fixed-point FIR and its state layout
// together. Each SFX voice owns its phase and history. Only the fixed-rate
// direct filter coefficients are shared for the lifetime of the mixer.
#include "resample.c"

spx_int16_t* ms_effect_filter_create(const SpeexResamplerState* st)
{
    if (st->den_rate != 147 || st->num_rate != 160 ||
        st->quality != 3 || st->filt_len != 56) return NULL;
    spx_int16_t* filter = (spx_int16_t*)malloc(147 * 56 * sizeof(*filter));
    if (!filter) return NULL;
    for (unsigned phase = 0; phase < st->den_rate; ++phase) {
        for (int tap = 0; tap < (int)st->filt_len; ++tap) {
            const float x = (tap - (int)st->filt_len / 2 + 1) - (float)phase / st->den_rate;
            filter[phase * st->filt_len + tap] =
                sinc(st->cutoff, x, st->filt_len, quality_map[st->quality].window_func);
        }
    }
    return filter;
}

void ms_effect_filter_attach(SpeexResamplerState* st, spx_int16_t* filter)
{
    if (!filter) return;
    speex_free(st->sinc_table);
    st->sinc_table = filter;
    st->sinc_table_length = st->filt_len * st->den_rate;
    st->resampler_ptr = resampler_basic_direct_single;
}

void ms_effect_filter_destroy_voice(SpeexResamplerState* st, const spx_int16_t* filter)
{
    if (!st) return;
    if (st->sinc_table == filter) st->sinc_table = NULL;
    speex_resampler_destroy(st);
}
