#include "../vgmstream.h"
#include "../layout/layout.h"
#include "../coding/coding.h"
#include "decode.h"
#include "mixing.h"
#include "plugins.h"
#include "sbuf.h"
#include "codec_info.h"

#include "../util/log.h"
#include "decode_state.h"


static void* decode_state_init() {
    return calloc(1, sizeof(decode_state_t));
}

static void decode_state_reset(VGMSTREAM* vgmstream) {
    if (!vgmstream->decode_state)
        return;
    memset(vgmstream->decode_state, 0, sizeof(decode_state_t));
}

static void decode_state_free(VGMSTREAM* vgmstream) {
    free(vgmstream->decode_state);
}

// this could be part of the VGMSTREAM but for now keep separate as it simplifies 
// some loop-related stuff
void* decode_init() {
    return decode_state_init();
}


/* custom codec handling, not exactly "decode" stuff but here to simplify adding new codecs */

void decode_free(VGMSTREAM* vgmstream) {
    decode_state_free(vgmstream);

    if (!vgmstream->codec_data)
        return;
    
    const codec_info_t* codec_info = codec_get_info(vgmstream);
    if (codec_info) {
        codec_info->free(vgmstream->codec_data);
        return;
    }
}


void decode_seek(VGMSTREAM* vgmstream) {
    decode_state_reset(vgmstream);

    if (!vgmstream->codec_data)
        return;

    const codec_info_t* codec_info = codec_get_info(vgmstream);
    if (codec_info) {
        codec_info->seek(vgmstream, vgmstream->loop_current_sample);
        return;
    }
}


void decode_reset(VGMSTREAM* vgmstream) {
    decode_state_reset(vgmstream);

    if (!vgmstream->codec_data)
        return;

    const codec_info_t* codec_info = codec_get_info(vgmstream);
    if (codec_info) {
        codec_info->reset(vgmstream->codec_data);
        return;
    }
}


/* Get the number of samples of a single frame (smallest self-contained sample group, 1/N channels) */
int decode_get_samples_per_frame(VGMSTREAM* vgmstream) {
    /* Value returned here is the max (or less) that vgmstream will ask a decoder per
     * "decode_x" call. Decoders with variable samples per frame or internal discard
     * may return 0 here and handle arbitrary samples_to_do values internally
     * (or some internal sample buffer max too). */

    switch (vgmstream->coding_type) {
        case coding_PCM16LE:
        case coding_PCM16BE:
        case coding_PCM16_int:
        case coding_PCM8:
        case coding_PCM8_int:
        case coding_PCM8_U:
        case coding_PCM8_U_int:
        case coding_PCM8_SB:
        case coding_ULAW:
        case coding_ULAW_int:
        case coding_ALAW:
        case coding_PCMFLOAT:
        case coding_PCM24LE:
        case coding_PCM24BE:
        case coding_PCM32LE:
            return 1;
        
        default:
            return 0;
    }
}

/* Get the number of bytes of a single frame (smallest self-contained byte group, 1/N channels) */
int decode_get_frame_size(VGMSTREAM* vgmstream) {
    switch (vgmstream->coding_type) {
        case coding_PCM16LE:
        case coding_PCM16BE:
        case coding_PCM16_int:
            return 0x02;
        case coding_PCM8:
        case coding_PCM8_int:
        case coding_PCM8_U:
        case coding_PCM8_U_int:
        case coding_PCM8_SB:
        case coding_ULAW:
        case coding_ULAW_int:
        case coding_ALAW:
            return 0x01;
        
        /* UBI_ADPCM: varies per mode? */
        /* IMUSE: VBR */
        /* EA_MT: VBR, frames of bit counts or PCM frames */
        /* CELT FSB: varies, usually 0x80-100 */
        /* TAC: VBR around ~0x200-300 */
        default: /* (VBR or managed by decoder) */
            return 0;
    }
}

/* In NDS IMA the frame size is the block size, so the last one is short */
int decode_get_samples_per_shortframe(VGMSTREAM* vgmstream) {
    switch (vgmstream->coding_type) {
        case coding_NDS_IMA:
            return (vgmstream->interleave_last_block_size-4)*2;
        default:
            return decode_get_samples_per_frame(vgmstream);
    }
}

int decode_get_shortframe_size(VGMSTREAM* vgmstream) {
    switch (vgmstream->coding_type) {
        case coding_NDS_IMA:
            return vgmstream->interleave_last_block_size;
        default:
            return decode_get_frame_size(vgmstream);
    }
}

/* ugly kludge due to vgmstream's finicky internals, to be improved some day:
 * - some codecs have frame sizes AND may also have interleave
 * - meaning, ch0 could read 0x100 (frame_size) N times until 0x1000 (interleave)
 *   then skip 0x1000 per other channels and keep reading 0x100
 *   (basically: ch0=0x0000..0x1000, ch1=0x1000..0x2000, ch0=0x2000..0x3000, etc)
 * - interleave layout assumes by default codecs DON'T update offsets and only interleave does
 *   - interleave calculates how many frames/samples will read before moving offsets,
 *     then once 1 channel is done skips original channel data + other channel's data
 *   - decoders need to calculate current frame offset on every frame since
 *     offsets only move when interleave moves offsets (ugly)
 * - other codecs move offsets internally instead (also ugly)
 *   - but interleave doesn't know this and will skip too much data
 * 
 * To handle the last case, return a flag here that interleave layout can use to
 * separate between both cases when the interleave data is done 
 * - codec doesn't advance offsets: will skip interleave for all channels including current
 *   - ex. 2ch, 0x100, 0x1000: after reading 0x100*10 frames offset is still 0x0000 > skips 0x1000*2 (ch0+ch1)
 * - codec does advance offsets: will skip interleave for all channels except current
 *   - ex. 2ch, 0x100, 0x1000: after reading 0x100*10 frames offset is at 0x1000 >  skips 0x1000*1 (ch1)
 * 
 * Ideally frame reading + skipping would be moved to some kind of consumer functions
 * separate from frame decoding which would simplify all this but meanwhile...
 * 
 * Instead of this flag, codecs could be converted to avoid moving offsets (like most codecs) but it's
 * getting hard to understand the root issue so have some wall of text as a reminder.
 */
bool decode_uses_internal_offset_updates(VGMSTREAM* vgmstream) {
    return vgmstream->coding_type == coding_MS_IMA || vgmstream->coding_type == coding_MS_IMA_mono;
}


// decode frames for decoders which decode frame by frame and have their own sample buffer
static void decode_frames(sbuf_t* sdst, VGMSTREAM* vgmstream, int samples_to_do) {
    const int max_empty = 1000;
    int num_empty = 0;
    decode_state_t* ds = vgmstream->decode_state;
    sbuf_t* ssrc = &ds->sbuf;

    const codec_info_t* codec_info = codec_get_info(vgmstream);
    ds->samples_left = samples_to_do; //sdst->samples; // TODO this can be slow for interleaved decoders

    // old-style decoding
    if (codec_info && codec_info->decode_buf) {
        bool ok = codec_info->decode_buf(vgmstream, sdst);
        if (!ok) goto decode_fail;

        sdst->filled += ds->samples_left;
        return;
    }

    // fill the external buf by decoding N times; may read partially that buf
    while (sdst->filled < sdst->samples) {

        // decode new frame if prev one was consumed
        if (ssrc->filled == 0) {
            bool ok = false;

            if (codec_info) {
                ok = codec_info->decode_frame(vgmstream);
            }
            else {
                goto decode_fail;
            }

            if (!ok)
                goto decode_fail;
        }

        // decoder may not fill the buffer in a few calls in some codecs, but more it's probably a bug
        if (ssrc->filled == 0) {
            num_empty++;
            if (num_empty > max_empty) {
                VGM_LOG("VGMSTREAM: deadlock?\n");
                goto decode_fail;
            }
        }
        else {
            num_empty = 0; //reset for discard loops
        }
    
        if (ds->discard) {
            // decoder may signal that samples need to be discarded (ex. encoder delay or during loops)
            int samples_discard = ds->discard;
            if (samples_discard > ssrc->filled)
                samples_discard = ssrc->filled;

            sbuf_consume(ssrc, samples_discard);
            ds->discard -= samples_discard;
            // there may be more discard in next loop
        }
        else {
            // copy + consume
            int samples_copy = sbuf_get_copy_max(sdst, ssrc);

            sbuf_copy_segments(sdst, ssrc, samples_copy);
            sbuf_consume(ssrc, samples_copy);

            ds->samples_left -= samples_copy;
        }
    }

    return;
decode_fail:
    //TODO clean ssrc?
    //* on error just put some 0 samples
    VGM_LOG("VGMSTREAM: decode fail, missing %i samples\n", sdst->samples - sdst->filled);
    sbuf_silence_rest(sdst);
}


/* Decode samples into the buffer. Assume that we have written samples_filled into the
 * buffer already, and we have samples_to_do consecutive samples ahead of us (won't call
 * more than one frame if configured above to do so).
 * Called by layouts since they handle samples written/to_do */
void decode_vgmstream(sbuf_t* sdst, VGMSTREAM* vgmstream, int samples_to_do) {
    int ch;

    //TODO: this cast isn't correct for float sbuf-decoders but shouldn't be used/matter (for buffer+ch below)
    int16_t* buffer = sdst->buf;
    buffer += sdst->filled * vgmstream->channels; // passed externally to decoders to simplify I guess
    //samples_to_do -= samples_filled; /* pre-adjusted */

    switch (vgmstream->coding_type) {
        case coding_PCM16LE:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm16le(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM16BE:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm16be(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM16_int:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm16_int(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do,
                        vgmstream->codec_endian);
            }
            break;
        case coding_PCM8:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm8(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM8_int:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm8_int(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM8_U:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm8_unsigned(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM8_U_int:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm8_unsigned_int(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM8_SB:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm8_sb(&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do);
            }
            break;
        case coding_PCM4:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm4(vgmstream,&vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do, ch);
            }
            break;
        case coding_PCM4_U:
            for (ch = 0; ch < vgmstream->channels; ch++) {
                decode_pcm4_unsigned(vgmstream, &vgmstream->ch[ch], buffer+ch,
                        vgmstream->channels, vgmstream->samples_into_block, samples_to_do, ch);
            }
            break;

        default: {
            sbuf_t stmp = *sdst;
            stmp.samples = stmp.filled + samples_to_do; //TODO improve 

            decode_frames(&stmp, vgmstream, samples_to_do);
            break;
        }
    }
}

/* Calculate number of consecutive samples we can decode. Takes into account hitting
 * a loop start or end, or going past a single frame. */
int decode_get_samples_to_do(int samples_this_block, int samples_per_frame, VGMSTREAM* vgmstream) {
    int samples_to_do;
    int samples_left_this_block;

    samples_left_this_block = samples_this_block - vgmstream->samples_into_block;
    samples_to_do = samples_left_this_block; /* by default decodes all samples left */

    /* fun loopy crap, why did I think this would be any simpler? */
    if (vgmstream->loop_flag) {
        int samples_after_decode = vgmstream->current_sample + samples_left_this_block;

        /* are we going to hit the loop end during this block? */
        if (samples_after_decode > vgmstream->loop_end_sample) {
            /* only do samples up to loop end */
            samples_to_do = vgmstream->loop_end_sample - vgmstream->current_sample;
        }

        /* are we going to hit the loop start during this block? (first time only) */
        if (samples_after_decode > vgmstream->loop_start_sample && !vgmstream->hit_loop) {
            /* only do samples up to loop start */
            samples_to_do = vgmstream->loop_start_sample - vgmstream->current_sample;
        }
    }

    /* if it's a framed encoding don't do more than one frame */
    if (samples_per_frame > 1 && (vgmstream->samples_into_block % samples_per_frame) + samples_to_do > samples_per_frame)
        samples_to_do = samples_per_frame - (vgmstream->samples_into_block % samples_per_frame);

    return samples_to_do;
}


/* Detect loop start and save values, or detect loop end and restore (loop back). Returns true if loop was done. */
bool decode_do_loop(VGMSTREAM* vgmstream) {
    //if (!vgmstream->loop_flag) return false;

    /* is this the loop end? = new loop, continue from loop_start_sample */
    if (vgmstream->current_sample == vgmstream->loop_end_sample) {

        /* disable looping if target count reached and continue normally
         * (only needed with the "play stream end after looping N times" option enabled) */
        vgmstream->loop_count++;
        if (vgmstream->loop_target && vgmstream->loop_target == vgmstream->loop_count) {
            vgmstream->loop_flag = false; /* could be improved but works ok, will be restored on resets */
            return false;
        }

        /* against everything I hold sacred, preserve adpcm history before looping for certain types */
        if (vgmstream->meta_type == meta_DSP_STD ||
            vgmstream->meta_type == meta_DSP_RS03 ||
            vgmstream->meta_type == meta_DSP_CSTR ||
            vgmstream->coding_type == coding_PSX ||
            vgmstream->coding_type == coding_PSX_badflags) {
            for (int ch = 0; ch < vgmstream->channels; ch++) {
                vgmstream->loop_ch[ch].adpcm_history1_16 = vgmstream->ch[ch].adpcm_history1_16;
                vgmstream->loop_ch[ch].adpcm_history2_16 = vgmstream->ch[ch].adpcm_history2_16;
                vgmstream->loop_ch[ch].adpcm_history1_32 = vgmstream->ch[ch].adpcm_history1_32;
                vgmstream->loop_ch[ch].adpcm_history2_32 = vgmstream->ch[ch].adpcm_history2_32;
            }
        }

        //TODO: improve
        /* codecs with codec_data that decode_seek need special handling, usually:
         * - during decode, codec uses vgmstream->ch[].offset to handle current offset
         * - on hit_loop, current offset is auto-copied to vgmstream->loop_ch[].offset
         * - decode_seek codecs may overwrite vgmstream->loop_ch[].offset with a custom value (such as start_offset)
         * - vgmstream->loop_ch[] is copied below to vgmstream->ch[] (with the newly assigned custom value)
         * - then codec will use vgmstream->ch[].offset during decode
         * regular codecs will use copied vgmstream->loop_ch[].offset without issue */
        decode_seek(vgmstream);

        /* restore! */
        memcpy(vgmstream->ch, vgmstream->loop_ch, sizeof(VGMSTREAMCHANNEL) * vgmstream->channels);
        vgmstream->current_sample = vgmstream->loop_current_sample;
        vgmstream->samples_into_block = vgmstream->loop_samples_into_block;
        vgmstream->current_block_size = vgmstream->loop_block_size;
        vgmstream->current_block_samples = vgmstream->loop_block_samples;
        vgmstream->current_block_offset = vgmstream->loop_block_offset;
        vgmstream->next_block_offset = vgmstream->loop_next_block_offset;
        vgmstream->full_block_size = vgmstream->loop_full_block_size;

        /* loop layouts (after restore, in case layout needs state manipulations) */
        switch(vgmstream->layout_type) {
            case layout_segmented:
                loop_layout_segmented(vgmstream, vgmstream->loop_current_sample);
                break;
            case layout_layered:
                loop_layout_layered(vgmstream, vgmstream->loop_current_sample);
                break;
            default:
                break;
        }

        /* play state is applied over loops and stream decoding, so it's not restored on loops */
        //vgmstream->pstate = vgmstream->lstate;

        return true; /* has looped */
    }


    /* is this the loop start? save if we haven't saved yet (right when first loop starts) */
    if (!vgmstream->hit_loop && vgmstream->current_sample == vgmstream->loop_start_sample) {
        /* save! */
        memcpy(vgmstream->loop_ch, vgmstream->ch, sizeof(VGMSTREAMCHANNEL) * vgmstream->channels);
        vgmstream->loop_current_sample = vgmstream->current_sample;
        vgmstream->loop_samples_into_block = vgmstream->samples_into_block;
        vgmstream->loop_block_size = vgmstream->current_block_size;
        vgmstream->loop_block_samples = vgmstream->current_block_samples;
        vgmstream->loop_block_offset = vgmstream->current_block_offset;
        vgmstream->loop_next_block_offset = vgmstream->next_block_offset;
        vgmstream->loop_full_block_size = vgmstream->full_block_size;

        /* play state is applied over loops and stream decoding, so it's not saved on loops */
        //vgmstream->lstate = vgmstream->pstate;

        vgmstream->hit_loop = true; /* info that loop is now ready to use */
    }

    return false; /* has not looped */
}
