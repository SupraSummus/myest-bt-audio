/*
 * The speaker: it pages a source over Basic Rate, sets the link up, and takes the source's A2DP stream;
 * see DESIGN.md, "Basic Rate on the ESP32-C6's scheduler".
 *
 * Each layer is a module of its own, and this file only joins them, the HCI between the engine and the rest:
 * the radio, radio/br_c6/; the baseband, br_ll's engine, radio/br_ll/; the link manager, radio/lmp/;
 * L2CAP, SDP and AVDTP, radio/a2dp/sink.c; SBC, radio/a2dp/sbc.c.
 * Nothing reaches a DAC yet: every two seconds eight frames in a row are decoded, and their sound told.
 *
 * Keys: page= the source's address, aa:bb:cc:dd:ee:ff, paged again whenever the link fails or ends.
 * Run it with make radio PROG=speaker RADIO_CONFIG=file; DESIGN.md, "Testing", says how with a PC.
 */

#include <stdbool.h>
#include <stdint.h>

#include "br_c6.h"
#include "br_engine.h"
#include "btc_lmp.h"
#include "drv.h"
#include "lib/libc.h"
#include "osi.h"
#include "rvuos.h"
#include "sbc.h"
#include "sink.h"
#include "wifi/conf.h"

DRV_PROGRAM("the speaker: A2DP over Basic Rate", DRV_NEED_RNG);

#define ACL_HANDLE 0x0b00u /* the engine's one link's */

static br_engine_t *engine;
static uint8_t engine_mem[20480] __attribute__((aligned(8)));
static btc_lmp_t lmp;
static bool lmp_on; /* a link is up, and the link manager runs on it */
static uint8_t peer[6];
static bool repage;
static uint32_t pages, conns;

void drv_radio_off(void)
{
    br_c6_off();
}

/* The period's turn has come: true once per period, its start moved on. */
static bool every(uint64_t *last, uint64_t period_us)
{
    uint64_t t = osi_now_us();
    if (t - *last < period_us) {
        return false;
    }
    *last = t;
    return true;
}

/* HCI_Create_Connection: the address lowest byte first, DM1 and DH1, R1, no clock offset, no role switch. */
static void page(void)
{
    const uint8_t cmd[] = { 0x01, 0x05, 0x04, 0x0d, peer[5], peer[4], peer[3], peer[2], peer[1], peer[0],
                            0x18, 0xcc, 0x01, 0x00, 0x00, 0x00, 0x00 };
    pages++;
    br_engine_hci_from_host(engine, cmd, sizeof(cmd));
}

/* ---- the link manager, radio/lmp/, on the engine's vendor commands and events ---- */

static void vendor(uint8_t sub, const uint8_t *data, uint8_t len)
{
    uint8_t cmd[11 + 40] = { 0x01, (uint8_t)BR_HCI_OP_VENDOR_BRC6, (uint8_t)(BR_HCI_OP_VENDOR_BRC6 >> 8),
                             (uint8_t)(7u + len), BR_VENDOR_MAGIC_0, BR_VENDOR_MAGIC_1, BR_VENDOR_MAGIC_2,
                             BR_VENDOR_MAGIC_3, sub, (uint8_t)ACL_HANDLE, (uint8_t)(ACL_HANDLE >> 8) };
    memcpy(cmd + 11, data, len);
    br_engine_hci_from_host(engine, cmd, (uint16_t)(11u + len));
}

static void lmp_send(void *ctx, const uint8_t *pdu, uint8_t len)
{
    (void)ctx;
    uint8_t b[1 + 17] = { len };
    memcpy(b + 1, pdu, len);
    drv_say("speaker: LMP out op %u, %u bytes\n", pdu[0] >> 1, len);
    vendor(BR_VS_SEND_LMP, b, (uint8_t)(1u + len));
}

static void lmp_start_enc(void *ctx, const uint8_t en_rand[16], const uint8_t kc_prime[16])
{
    (void)ctx;
    uint8_t b[32];
    memcpy(b, en_rand, 16);
    memcpy(b + 16, kc_prime, 16);
    vendor(BR_VS_START_ENC, b, 32);
}

static void lmp_random(void *ctx, uint8_t *out, size_t len)
{
    (void)ctx;
    drv_random(out, len);
}

static void lmp_name(void *ctx, const char *name)
{
    (void)ctx;
    drv_say("speaker: the source's name is \"%s\"\n", name);
}

static void lmp_done(void *ctx, bool ok, uint8_t err)
{
    (void)ctx;
    drv_say("speaker: the link's setup %s, reason %02x\n", ok ? "done" : "failed", err);
    if (ok) {
        a2dp_sink_link_up();
    }
}

static void lmp_slots(void *ctx, uint8_t n, uint8_t why, uint8_t err)
{
    (void)ctx;
    (void)why;
    (void)err;
    vendor(BR_VS_SET_TX_SLOTS, &n, 1);
}

static const btc_lmp_ops_t lmp_ops = {
    .send_lmp = lmp_send,
    .start_encryption = lmp_start_enc,
    .random_bytes = lmp_random,
    .on_remote_name = lmp_name,
    .on_setup_done = lmp_done,
    .on_peer_max_slots = lmp_slots,
};

/* ---- A2DP's sink, radio/a2dp/, its frames out through a queue the main loop empties into the engine ---- */

#define ACL_QUEUE 8u
static struct {
    uint16_t len;
    uint8_t h4[5 + 672];
} acl_q[ACL_QUEUE];
static uint32_t acl_head, acl_tail;

static bool a2dp_send(void *ctx, const uint8_t *frame, uint16_t len)
{
    (void)ctx;
    if (acl_tail - acl_head >= ACL_QUEUE || len > 672u) {
        return false;
    }
    uint8_t *h = acl_q[acl_tail % ACL_QUEUE].h4;
    h[0] = 0x02;
    h[1] = (uint8_t)ACL_HANDLE;
    h[2] = (uint8_t)(ACL_HANDLE >> 8);
    h[3] = (uint8_t)len;
    h[4] = (uint8_t)(len >> 8);
    memcpy(h + 5, frame, len);
    acl_q[acl_tail % ACL_QUEUE].len = (uint16_t)(5u + len);
    acl_tail++;
    return true;
}

static void a2dp_log(void *ctx, const char *line)
{
    (void)ctx;
    drv_say("a2dp: %s\n", line);
}

/* Eight frames in a row, kept whenever fewer are, for check_audio. */
#define CHECK_FRAMES 8u
static uint8_t check_buf[CHECK_FRAMES][128];
static uint16_t check_len[CHECK_FRAMES];
static uint32_t check_n;

static void a2dp_media(void *ctx, const uint8_t *frame, uint16_t len)
{
    (void)ctx;
    if (check_n < CHECK_FRAMES && len <= sizeof(check_buf[0])) {
        memcpy(check_buf[check_n], frame, len);
        check_len[check_n++] = len;
    }
}

static const struct a2dp_sink_ops a2dp_ops = { .send = a2dp_send, .log = a2dp_log, .media = a2dp_media };

/* Goertzel's power at the tone whose 2 cos(2 pi f / rate) is c, of the left channel of n stereo samples. */
static float goertzel(const int16_t *pcm, uint32_t n, float c)
{
    float s1 = 0, s2 = 0;
    for (uint32_t i = 0; i < n; i++) {
        float s0 = (float)pcm[2u * i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

/*
 * The kept frames decoded, and told: the decoder's time, and of the left channel past the first two frames,
 * while the filter fills, its RMS, its frequency by its zero crossings, and its power at 440 Hz, the test tone's,
 * against 1 kHz's, at 48 kHz; the C6 has no cos, so 2 cos(2 pi f / 48000) is written out for each.
 */
static void check_audio(void)
{
    static sbc_dec_t dec;
    static int16_t pcm[CHECK_FRAMES * SBC_MAX_PCM];
    sbc_dec_init(&dec);
    uint32_t n = 0;
    uint64_t t0 = osi_now_us();
    for (uint32_t i = 0; i < check_n; i++) {
        sbc_params_t p;
        if (sbc_decode_frame(&dec, check_buf[i], check_len[i], pcm + 2u * n, &p) != 0u) {
            n += p.blocks * 8u;
        }
    }
    uint32_t us = (uint32_t)(osi_now_us() - t0);
    check_n = 0;
    if (n <= 256u) {
        drv_say("speaker: decoded %u samples only\n", (unsigned)n);
        return;
    }
    const int16_t *x = pcm + 512;
    uint32_t m = n - 256u;
    uint64_t sq = 0;
    uint32_t crossings = 0;
    for (uint32_t i = 0; i < m; i++) {
        sq += (uint64_t)((int32_t)x[2u * i] * x[2u * i]);
        crossings += i > 0 && (x[2u * i] >= 0) != (x[2u * i - 2u] >= 0);
    }
    uint32_t rms = 0;
    while ((uint64_t)(rms + 1u) * (rms + 1u) <= sq / m) {
        rms++;
    }
    float p440 = goertzel(x, m, 1.9966836f), p1k = goertzel(x, m, 1.9828897f);
    drv_say("speaker: decoded %u frames, %u samples in %u us; left RMS %u, %u Hz by its zero crossings; "
            "440 Hz over 1 kHz: %d\n",
            (unsigned)CHECK_FRAMES, (unsigned)n, (unsigned)us, (unsigned)rms, (unsigned)(crossings * 24000u / m),
            p1k > 0.0f ? (int)(p440 / p1k) : -1);
}

/* ---- the engine's HCI to the host ---- */

static void on_event(const uint8_t *h4, uint16_t len)
{
    switch (h4[1]) {
    case 0x03: /* connection complete */
        if (len >= 12 && h4[3] == 0) {
            conns++;
            uint8_t own[6];
            br_engine_get_bdaddr(engine, own);
            /* The receiver takes 3-slot packets, as BR_RX_LEN_TARGET says. */
            btc_lmp_init(&lmp, &lmp_ops, own, "rvuos speaker", "0000", 3);
            btc_lmp_start(&lmp, h4 + 6, BTC_LMP_GOAL_CONNECT);
            lmp_on = true;
        } else {
            repage = true;
        }
        drv_say("speaker: connection %s\n", len >= 4 && h4[3] == 0 ? "made" : "failed");
        return;
    case 0x05: /* disconnection complete */
        a2dp_sink_link_down();
        lmp_on = false;
        repage = true;
        drv_say("speaker: disconnected, reason %02x\n", len > 6 ? h4[6] : 0);
        return;
    case 0x0e: /* command complete: a vendor command refused is told */
        if (len > 6 && (h4[4] | h4[5] << 8) == BR_HCI_OP_VENDOR_BRC6 && h4[6] != 0) {
            drv_say("speaker: vendor command refused: %02x\n", h4[6]);
        }
        return;
    case 0x13: /* number of completed packets */
        return;
    case 0xff:
        if (len >= 13 && h4[7] == BR_VSEVT_LMP_RX) {
            drv_say("speaker: LMP in op %u, %u bytes\n", h4[11] >> 1, h4[10]);
            if (lmp_on) {
                btc_lmp_on_pdu(&lmp, h4 + 11, h4[10]);
            }
            return;
        }
        if (len >= 12 && h4[7] == BR_VSEVT_ENC_STATE) {
            drv_say("speaker: encryption %s, status %02x\n", h4[11] ? "on" : "off", h4[10]);
            if (lmp_on) {
                btc_lmp_on_encryption_state(&lmp, h4[10], h4[11] != 0);
            }
            return;
        }
        break;
    default:
        break;
    }
    drv_say("speaker: HCI event %02x, %u bytes\n", h4[1], len);
}

static void op_hci(void *ctx, const uint8_t *h4, uint16_t len)
{
    (void)ctx;
    if (len >= 5 && h4[0] == 0x02) {
        a2dp_sink_on_frame(h4 + 5, (uint16_t)(len - 5u));
    } else if (len >= 3 && h4[0] == 0x04) {
        on_event(h4, len);
    }
}

static void op_random(void *ctx, uint8_t *buf, uint16_t len)
{
    (void)ctx;
    drv_random(buf, len);
}

static void op_log(void *ctx, int level, const char *msg)
{
    (void)ctx;
    drv_say("speaker: engine %d: %s\n", level, msg);
}

static void op_trace(void *ctx, const br_trace_t *tr)
{
    (void)ctx;
    (void)tr;
}

static void tell_stats(void)
{
    br_diag_stats_t ds;
    struct br_c6_stats rs;
    br_engine_get_stats(engine, &ds);
    br_c6_stats(&rs);
    drv_say("speaker: pages %u connections %u, state %u; radio tx %u rx %u sync %u late %u busy %u; "
            "hec %u/%u crc %u/%u\n",
            (unsigned)pages, (unsigned)conns, (unsigned)br_engine_get_state(engine), (unsigned)rs.tx,
            (unsigned)rs.rx, (unsigned)rs.sync, (unsigned)rs.late, (unsigned)rs.busy, (unsigned)ds.rx_hec_ok,
            (unsigned)ds.rx_hec_err, (unsigned)ds.rx_crc_ok, (unsigned)ds.rx_crc_err);
    br_page_progress_t pp;
    br_engine_get_page_progress(engine, &pp);
    if (!lmp_on && pp.id_answers) {
        drv_say("speaker: page: id answers %u, fhs queued %u, fhs taken %u, polls %u\n", pp.id_answers, pp.fhs_tx,
                pp.fhs_acks, pp.polls_tx);
    }
    if (lmp_on) {
        struct a2dp_sink_stats as;
        a2dp_sink_stats(&as);
        drv_say("speaker: a2dp: frames in %u out %u, sdp %u, avdtp %u, media %u, sbc %u bad %u%s\n",
                (unsigned)as.frames_in, (unsigned)as.frames_out, (unsigned)as.sdp_requests, (unsigned)as.avdtp_cmds,
                (unsigned)as.media_packets, (unsigned)as.sbc_frames, (unsigned)as.sbc_bad,
                a2dp_sink_streaming() ? ", streaming" : "");
    }
}

void drv_run(struct drv *d, struct self *own)
{
    (void)own;
    drv_must("a source to page, page=", config_mac(d->conf, d->conf_len, "page", peer) ? ESP_OK : ESP_FAIL);
    br_c6_up();
    br_platform_ops_t ops = { .hci_to_host = op_hci, .random = op_random, .log = op_log, .trace = op_trace };
    br_c6_platform(&ops);
    drv_must("room for the engine", br_engine_storage_size() <= sizeof(engine_mem) ? ESP_OK : ESP_FAIL);
    engine = br_engine_init(engine_mem, sizeof(engine_mem), &ops, d->mac);
    drv_must("the engine's init", engine ? ESP_OK : ESP_FAIL);
    br_c6_attach(engine);
    a2dp_sink_init(&a2dp_ops);
    child_report(&d->c, DRV_LISTENING);
    uint8_t a[6];
    br_engine_get_bdaddr(engine, a);
    drv_say("speaker: our address %02x:%02x:%02x:%02x:%02x:%02x, paging %02x:%02x:%02x:%02x:%02x:%02x\n", a[5], a[4],
            a[3], a[2], a[1], a[0], peer[0], peer[1], peer[2], peer[3], peer[4], peer[5]);

    const uint8_t reset[] = { 0x01, 0x03, 0x0c, 0x00 };
    br_engine_hci_from_host(engine, reset, sizeof(reset));
    page();

    uint64_t t = osi_now_us(), told = t, lmp_tick = t, a2dp_tick = t, check_at = t;
    for (;;) {
        child_answer(&d->c);
        if (d->leave) {
            break;
        }
        br_c6_service();
        if (repage && br_engine_get_state(engine) == BR_STATE_IDLE) {
            repage = false;
            page();
        }
        for (; acl_head != acl_tail; acl_head++) {
            br_engine_hci_from_host(engine, acl_q[acl_head % ACL_QUEUE].h4, acl_q[acl_head % ACL_QUEUE].len);
        }
        if (check_n == CHECK_FRAMES && every(&check_at, 2000000u)) {
            check_audio();
        }
        if (every(&a2dp_tick, 100000u)) {
            a2dp_sink_tick();
        }
        if (lmp_on && every(&lmp_tick, 500000u)) {
            btc_lmp_on_tick(&lmp);
        }
        if (every(&told, 1000000u)) {
            tell_stats();
        }
    }
    br_c6_off();
    child_stop(&d->c, DRV_LEFT);
}
