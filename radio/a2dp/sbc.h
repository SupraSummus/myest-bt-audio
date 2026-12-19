/*
 * SBC, A2DP 1.3.2 Appendix B: a frame's header, and the decoder of frames of 8 subbands, see sbc.c.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define SBC_SYNCWORD 0x9Cu

typedef enum { SBC_FREQ_16000 = 0, SBC_FREQ_32000 = 1, SBC_FREQ_44100 = 2, SBC_FREQ_48000 = 3 } sbc_freq_t;
typedef enum { SBC_MODE_MONO = 0, SBC_MODE_DUAL_CHANNEL = 1, SBC_MODE_STEREO = 2, SBC_MODE_JOINT_STEREO = 3 } sbc_mode_t;
typedef enum { SBC_ALLOC_LOUDNESS = 0, SBC_ALLOC_SNR = 1 } sbc_alloc_t;

typedef struct {
    sbc_freq_t freq;
    uint8_t blocks; /* 4, 8, 12 or 16 */
    sbc_mode_t mode;
    sbc_alloc_t alloc;
    uint8_t subbands; /* 4 or 8 */
    uint8_t bitpool;
} sbc_params_t;

/* The samples a frame decodes to at most: 16 blocks of 8 subbands, two channels interleaved. */
#define SBC_MAX_PCM (16u * 8u * 2u)

typedef struct {
    int32_t v[2][160]; /* each channel's synthesis state, Q10 */
    int32_t d[80];     /* the synthesis window, -8 C[i], Q15 */
} sbc_dec_t;

/* A frame's parameters from its header in f, of n bytes, and the frame's length; 0 if f holds no header. */
uint16_t sbc_header(const uint8_t *f, size_t n, sbc_params_t *p);

void sbc_dec_init(sbc_dec_t *dec);

/*
 * The frame in f, of n bytes, of 8 subbands, decoded into p->blocks * 8 samples of each channel, interleaved,
 * a mono frame's twice; its length in bytes, or 0 if it is not whole, not of 8 subbands, or its CRC is wrong.
 */
uint16_t sbc_decode_frame(sbc_dec_t *dec, const uint8_t *f, size_t n, int16_t pcm[SBC_MAX_PCM], sbc_params_t *p);
