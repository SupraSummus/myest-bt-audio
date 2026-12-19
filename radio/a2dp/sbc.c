/*
 * SBC's decoder, A2DP 1.3.2 Appendix B, of esp32-p4-c6-le-audio's sbc_enc.c, see radio/README.md:
 * frames of 8 subbands, any blocks, channel mode and allocation, in fixed point, as the ESP32-C6 has no FPU.
 */
#include "sbc.h"

#include <stdbool.h>
#include <string.h>

/* The prototype filter of 8 subbands, C[0..40], Table 12.2; C[80 - n] follows by its symmetry, see sbc_dec_init. */
static const float kProto8Half[41] = {
     0.00000000e+00f,  1.56575398e-04f,  3.43256425e-04f,  5.54620202e-04f,
     8.23919506e-04f,  1.13992507e-03f,  1.47640169e-03f,  1.78371725e-03f,
     2.01182542e-03f,  2.10371989e-03f,  1.99454554e-03f,  1.61656283e-03f,
     9.02154502e-04f, -1.78805361e-04f, -1.64973098e-03f, -3.49717454e-03f,
     5.65949473e-03f,  8.02941163e-03f,  1.04584443e-02f,  1.27472335e-02f,
     1.46525263e-02f,  1.59045603e-02f,  1.62208471e-02f,  1.53184106e-02f,
     1.29371806e-02f,  8.85757540e-03f,  2.92408442e-03f, -4.91578024e-03f,
    -1.46404076e-02f, -2.61098752e-02f, -3.90751381e-02f, -5.31873032e-02f,
     6.79989431e-02f,  8.29847578e-02f,  9.75753918e-02f,  1.11196689e-01f,
     1.23264548e-01f,  1.33264415e-01f,  1.40753505e-01f,  1.45389847e-01f,
     1.46955068e-01f,
};

/* The loudness offsets of 8 subbands, Table 12.6, by sampling frequency. */
static const int8_t kOffset8[4][8] = {
    { -2, 0, 0, 0, 0, 0, 0, 1 },
    { -3, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
    { -4, 0, 0, 0, 0, 0, 1, 2 },
};

/* cos((k + 4) (2 sb + 1) pi / 16) in Q14: the synthesis matrix N[k][sb], 12.8. */
static const int16_t kSynCosQ14[16][8] = {
    { 11585, -11585, -11585, 11585, 11585, -11585, -11585, 11585 },
    { 9102, -16069, 3196, 13623, -13623, -3196, 16069, -9102 },
    { 6270, -15137, 15137, -6270, -6270, 15137, -15137, 6270 },
    { 3196, -9102, 13623, -16069, 16069, -13623, 9102, -3196 },
    { 0, 0, 0, 0, 0, 0, 0, 0 },
    { -3196, 9102, -13623, 16069, -16069, 13623, -9102, 3196 },
    { -6270, 15137, -15137, 6270, 6270, -15137, 15137, -6270 },
    { -9102, 16069, -3196, -13623, 13623, 3196, -16069, 9102 },
    { -11585, 11585, 11585, -11585, -11585, 11585, 11585, -11585 },
    { -13623, 3196, 16069, 9102, -9102, -16069, -3196, 13623 },
    { -15137, -6270, 6270, 15137, 15137, 6270, -6270, -15137 },
    { -16069, -13623, -9102, -3196, 3196, 9102, 13623, 16069 },
    { -16384, -16384, -16384, -16384, -16384, -16384, -16384, -16384 },
    { -16069, -13623, -9102, -3196, 3196, 9102, 13623, 16069 },
    { -15137, -6270, 6270, 15137, 15137, 6270, -6270, -15137 },
    { -13623, 3196, 16069, 9102, -9102, -16069, -3196, 13623 },
};

/* 2^30 / (2^b - 1): a quantized sample's division by its levels as a product. */
static const uint32_t kInvLevels[17] = {
    0u, 1073741824u, 357913941u, 153391689u, 71582788u, 34636833u, 17043521u, 8454660u, 4210752u,
    2101256u, 1049601u, 524544u, 262208u, 131088u, 65540u, 32769u, 16384u,
};

enum { F = 10 }; /* the fraction bits of a subband sample */

uint16_t sbc_header(const uint8_t *f, size_t n, sbc_params_t *p)
{
    if (n < 4u || f[0] != SBC_SYNCWORD) {
        return 0u;
    }
    p->freq = (sbc_freq_t)(f[1] >> 6);
    p->blocks = (uint8_t)(4u * (((f[1] >> 4) & 3u) + 1u));
    p->mode = (sbc_mode_t)((f[1] >> 2) & 3u);
    p->alloc = (sbc_alloc_t)((f[1] >> 1) & 1u);
    p->subbands = (f[1] & 1u) ? 8u : 4u;
    p->bitpool = f[2];
    /* 12.9: the scale factors, 4 bits each, and the samples: each channel's bitpool apart, or one shared. */
    uint32_t channels = p->mode == SBC_MODE_MONO ? 1u : 2u;
    uint32_t bits = (uint32_t)p->blocks * p->bitpool * (p->mode <= SBC_MODE_DUAL_CHANNEL ? channels : 1u);
    if (p->mode == SBC_MODE_JOINT_STEREO) {
        bits += p->subbands;
    }
    return (uint16_t)(4u + 4u * p->subbands * channels / 8u + (bits + 7u) / 8u);
}

/* 12.6.2: CRC-8, x^8 + x^4 + x^3 + x^2 + 1, from 0x0f, over whole bytes. */
static uint8_t crc8(const uint8_t *d, size_t n)
{
    uint8_t crc = 0x0fu;
    for (size_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) {
            crc = (uint8_t)((crc << 1) ^ ((crc & 0x80u) ? 0x1du : 0u));
        }
    }
    return crc;
}

/* 12.6.3: a subband's bitneed from its scale factor. */
static int bitneed(const sbc_params_t *p, int sf, int sb)
{
    if (p->alloc == SBC_ALLOC_SNR) {
        return sf;
    }
    if (sf == 0) {
        return -5;
    }
    int loudness = sf - kOffset8[p->freq][sb];
    return loudness > 0 ? loudness / 2 : loudness;
}

/*
 * 12.6.3: a bitpool shared out over n subbands' needs, in the order the last two passes take them,
 * which is the spec's one algorithm whether the subbands are one channel's or, interleaved, both channels'.
 */
static void allocate(const int *need, int n, int bitpool, int *bits)
{
    int max = 0;
    for (int i = 0; i < n; i++) {
        max = need[i] > max ? need[i] : max;
    }
    int bitcount = 0, slicecount = 0, bitslice = max + 1;
    do {
        bitslice--;
        bitcount += slicecount;
        slicecount = 0;
        for (int i = 0; i < n; i++) {
            if (need[i] > bitslice + 1 && need[i] < bitslice + 16) {
                slicecount++;
            } else if (need[i] == bitslice + 1) {
                slicecount += 2;
            }
        }
    } while (bitcount + slicecount < bitpool);
    if (bitcount + slicecount == bitpool) {
        bitcount += slicecount;
        bitslice--;
    }
    for (int i = 0; i < n; i++) {
        int b = need[i] - bitslice;
        bits[i] = need[i] < bitslice + 2 ? 0 : b > 16 ? 16 : b;
    }
    for (int i = 0; bitcount < bitpool && i < n; i++) {
        if (bits[i] >= 2 && bits[i] < 16) {
            bits[i]++;
            bitcount++;
        } else if (need[i] == bitslice + 1 && bitpool > bitcount + 1) {
            bits[i] = 2;
            bitcount += 2;
        }
    }
    for (int i = 0; bitcount < bitpool && i < n; i++) {
        if (bits[i] < 16) {
            bits[i]++;
            bitcount++;
        }
    }
}

/* Each subband's bits: mono and dual channel allocate each channel apart, stereo both at once. */
static void bit_allocation(const sbc_params_t *p, int channels, const uint8_t sf[2][8], int bits[2][8])
{
    int group = p->mode <= SBC_MODE_DUAL_CHANNEL ? 1 : 2; /* the channels that share a bitpool */
    for (int first = 0; first < channels; first += group) {
        int need[16], got[16], n = 0;
        for (int sb = 0; sb < 8; sb++) {
            for (int ch = first; ch < first + group; ch++) {
                need[n++] = bitneed(p, sf[ch][sb], sb);
            }
        }
        allocate(need, n, p->bitpool, got);
        n = 0;
        for (int sb = 0; sb < 8; sb++) {
            for (int ch = first; ch < first + group; ch++) {
                bits[ch][sb] = got[n++];
            }
        }
    }
}

struct bits {
    const uint8_t *buf;
    size_t pos; /* in bits */
};

static uint32_t take(struct bits *r, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++, r->pos++) {
        v = v << 1 | ((r->buf[r->pos >> 3] >> (7u - (r->pos & 7u))) & 1u);
    }
    return v;
}

void sbc_dec_init(sbc_dec_t *dec)
{
    memset(dec, 0, sizeof(*dec));
    for (int n = 0; n < 80; n++) {
        /* C[n] for n over 40 is C[80 - n], its sign flipped where n and 80 - n lie in sixteens of other parity. */
        float c = n <= 40 ? kProto8Half[n] : ((((80 - n) / 16) ^ (n / 16)) & 1 ? -1.0f : 1.0f) * kProto8Half[80 - n];
        float d = -8.0f * c * 32768.0f; /* D = -8 C, Table 12.3, in Q15 */
        dec->d[n] = (int32_t)(d >= 0.0f ? d + 0.5f : d - 0.5f);
    }
}

/* 12.8: one block's 8 subband samples of a channel through the synthesis filter into 8 samples of PCM. */
static void synthesize(sbc_dec_t *dec, int ch, const int32_t s[8], int16_t *out, int stride)
{
    int32_t *v = dec->v[ch];
    memmove(&v[16], &v[0], 144u * sizeof(int32_t));
    for (int k = 0; k < 16; k++) {
        int64_t acc = 0;
        for (int sb = 0; sb < 8; sb++) {
            acc += (int64_t)kSynCosQ14[k][sb] * s[sb];
        }
        v[k] = (int32_t)(acc >> 14);
    }
    for (int j = 0; j < 8; j++) {
        int64_t acc = 0;
        for (int m = 0; m < 5; m++) { /* u[16m + j] = v[32m + j], u[16m + 8 + j] = v[32m + 24 + j] */
            acc += (int64_t)dec->d[16 * m + j] * v[32 * m + j];
            acc += (int64_t)dec->d[16 * m + 8 + j] * v[32 * m + 24 + j];
        }
        int32_t o = (int32_t)((acc + ((int64_t)1 << (14 + F))) >> (15 + F));
        out[j * stride] = (int16_t)(o > 32767 ? 32767 : o < -32768 ? -32768 : o);
    }
}

uint16_t sbc_decode_frame(sbc_dec_t *dec, const uint8_t *f, size_t n, int16_t pcm[SBC_MAX_PCM], sbc_params_t *p)
{
    uint16_t len = sbc_header(f, n, p);
    if (len == 0u || len > n || p->subbands != 8u) {
        return 0u;
    }
    int channels = p->mode == SBC_MODE_MONO ? 1 : 2;
    bool joint = p->mode == SBC_MODE_JOINT_STEREO;

    /* The CRC covers the header's second and third bytes, the join flags and the scale factors, 12.6.2. */
    uint8_t covered[2 + 1 + 8];
    size_t nc = 0, at = 4;
    covered[nc++] = f[1];
    covered[nc++] = f[2];
    uint8_t join = joint ? f[at++] : 0u;
    if (joint) {
        covered[nc++] = join;
    }
    uint8_t sf[2][8];
    for (int ch = 0; ch < channels; ch++) {
        for (int sb = 0; sb < 8; sb += 2) {
            covered[nc++] = f[at];
            sf[ch][sb] = f[at] >> 4;
            sf[ch][sb + 1] = f[at++] & 0x0fu;
        }
    }
    if (crc8(covered, nc) != f[3]) {
        return 0u;
    }
    int bits[2][8];
    bit_allocation(p, channels, sf, bits);

    /* A sample is 2^(sf+1) ((2q + 1) / (2^bits - 1) - 1), 12.6.4, in Q10; joint subbands are sum and difference. */
    struct bits r = { f, at * 8u };
    for (int blk = 0; blk < p->blocks; blk++) {
        int32_t s[2][8];
        for (int ch = 0; ch < channels; ch++) {
            for (int sb = 0; sb < 8; sb++) {
                int b = bits[ch][sb];
                s[ch][sb] = 0;
                if (b > 0) {
                    uint32_t sfs = sf[ch][sb] + 1u;
                    int64_t num = (int64_t)((uint64_t)(take(&r, b) * 2u + 1u) << sfs);
                    s[ch][sb] = (int32_t)((num * (int64_t)kInvLevels[b]) >> (30 - F)) - (int32_t)(1 << (sfs + F));
                }
            }
        }
        for (int sb = 0; joint && sb < 7; sb++) {
            if (join & (1u << (7 - sb))) {
                int32_t m = s[0][sb], d = s[1][sb];
                s[0][sb] = m + d;
                s[1][sb] = m - d;
            }
        }
        int16_t *out = pcm + blk * 16;
        for (int ch = 0; ch < channels; ch++) {
            synthesize(dec, ch, s[ch], out + ch, 2);
        }
        if (channels == 1) {
            for (int j = 0; j < 8; j++) {
                out[2 * j + 1] = out[2 * j];
            }
        }
    }
    return len;
}
