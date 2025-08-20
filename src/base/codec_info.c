#include "codec_info.h"

//TODO: move to root folder?
extern const codec_info_t hca_decoder;
extern const codec_info_t pcm32_decoder;
extern const codec_info_t pcm24_decoder;
extern const codec_info_t pcmfloat_decoder;

const codec_info_t* codec_get_info(VGMSTREAM* v) {
    switch(v->coding_type) {
        case coding_CRI_HCA:
            return &hca_decoder;
        case coding_PCM32LE:
            return &pcm32_decoder;
        case coding_PCM24LE:
        case coding_PCM24BE:
            return &pcm24_decoder;
        case coding_PCMFLOAT:
            return &pcmfloat_decoder;
        default:
            return NULL;
    }
}
