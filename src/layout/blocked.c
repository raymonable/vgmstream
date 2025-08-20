#include "layout.h"
#include "../vgmstream.h"
#include "../base/decode.h"
#include "../base/sbuf.h"
#include "../coding/coding.h"


/* Decodes samples for blocked streams.
 * Data is divided into headered blocks with a bunch of data. The layout calls external helper functions
 * when a block is decoded, and those must parse the new block and move offsets accordingly. */
void render_vgmstream_blocked(sbuf_t* sdst, VGMSTREAM* vgmstream) {

    int frame_size = decode_get_frame_size(vgmstream);
    int samples_per_frame = decode_get_samples_per_frame(vgmstream);
    int samples_this_block = 0;

    if (vgmstream->current_block_samples) {
        samples_this_block = vgmstream->current_block_samples;
    }
    else if (frame_size == 0) {
        //TO-DO: this case doesn't seem possible, codecs that return frame_size 0 (should) set current_block_samples
        samples_this_block = vgmstream->current_block_size * 2 * samples_per_frame;
    }
    else {
        samples_this_block = vgmstream->current_block_size / frame_size * samples_per_frame;
    }

    while (sdst->filled < sdst->samples) {
        int samples_to_do; 

        if (vgmstream->loop_flag && decode_do_loop(vgmstream)) {
            /* handle looping, readjust back to loop start values */
            if (vgmstream->current_block_samples) {
                samples_this_block = vgmstream->current_block_samples;
            } else if (frame_size == 0) { /* assume 4 bit */
                samples_this_block = vgmstream->current_block_size * 2 * samples_per_frame;
            } else {
                samples_this_block = vgmstream->current_block_size / frame_size * samples_per_frame;
            }
            continue;
        }

        if (samples_this_block < 0) {
            /* probably block bug or EOF, next calcs would give wrong values/segfaults/infinite loop */
            VGM_LOG("BLOCKED: wrong block samples\n");
            goto decode_fail;
        }

        if (vgmstream->current_block_offset < 0 || vgmstream->current_block_offset == 0xFFFFFFFF) {
            /* probably block bug or EOF, block functions won't be able to read anything useful/infinite loop */
            VGM_LOG("BLOCKED: wrong block offset found\n");
            goto decode_fail;
        }

        samples_to_do = decode_get_samples_to_do(samples_this_block, samples_per_frame, vgmstream);
        if (samples_to_do > sdst->samples - sdst->filled)
            samples_to_do = sdst->samples - sdst->filled;

        if (samples_to_do > 0) {
            /* samples_this_block = 0 is allowed (empty block, do nothing then move to next block) */
            decode_vgmstream(sdst, vgmstream, samples_to_do);
        }

        sdst->filled += samples_to_do;
        vgmstream->current_sample += samples_to_do;
        vgmstream->samples_into_block += samples_to_do;


        /* move to next block when all samples are consumed */
        if (vgmstream->samples_into_block == samples_this_block
                /*&& vgmstream->current_sample < vgmstream->num_samples*/) { /* don't go past last block */ //todo
            block_update(vgmstream->next_block_offset, vgmstream);

            /* update since these may change each block */
            frame_size = decode_get_frame_size(vgmstream);
            samples_per_frame = decode_get_samples_per_frame(vgmstream);
            if (vgmstream->current_block_samples) {
                samples_this_block = vgmstream->current_block_samples;
            }
            else if (frame_size == 0) {
                //TO-DO: this case doesn't seem possible, codecs that return frame_size 0 (should) set current_block_samples
                samples_this_block = vgmstream->current_block_size * 2 * samples_per_frame;
            }
            else {
                samples_this_block = vgmstream->current_block_size / frame_size * samples_per_frame;
            }

            vgmstream->samples_into_block = 0;
        }
    }

    return;
decode_fail:
    sbuf_silence_rest(sdst);
}

/* helper functions to parse new block */
void block_update(off_t block_offset, VGMSTREAM* vgmstream) {
    switch (vgmstream->layout_type) {
        default: /* not a blocked layout */
            break;
    }
}
