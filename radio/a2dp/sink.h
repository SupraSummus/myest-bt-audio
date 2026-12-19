/*
 * The speaker's side of A2DP over one ACL link: L2CAP's signalling, an SDP server with an A2DP sink's record,
 * and AVDTP with one sink endpoint for SBC, as acceptor, or as initiator where the source does not begin.
 * It takes whole L2CAP frames from the link and gives whole frames back; the media's SBC frames go up.
 * Bluetooth Core v5.4, Vol 3, Part A (L2CAP) and Part B (SDP); AVDTP 1.3; A2DP 1.4.
 */
#ifndef A2DP_SINK_H
#define A2DP_SINK_H

#include <stdbool.h>
#include <stdint.h>

struct a2dp_sink_ops {
    void *ctx;
    /* A whole L2CAP frame, its basic header first, to send over the link; false if it cannot go now. */
    bool (*send)(void *ctx, const uint8_t *frame, uint16_t len);
    void (*log)(void *ctx, const char *line);
    /* The SBC frames of one media packet, after its RTP header and SBC's payload header; count frames. */
    void (*media)(void *ctx, const uint8_t *sbc, uint16_t len, uint8_t count);
};

struct a2dp_sink_stats {
    uint32_t frames_in, frames_out, sdp_requests, avdtp_cmds, media_packets, sbc_frames, sbc_bad;
};

void a2dp_sink_init(const struct a2dp_sink_ops *ops);
/* The link is encrypted and set up: a source that has not begun AVDTP within a while is approached. */
void a2dp_sink_link_up(void);
void a2dp_sink_link_down(void);
void a2dp_sink_on_frame(const uint8_t *frame, uint16_t len);
/* About ten times a second. */
void a2dp_sink_tick(void);
bool a2dp_sink_streaming(void);
/* The SBC configuration the source set: AVDTP's four codec bytes, or zeros before it. */
void a2dp_sink_config(uint8_t out[4]);
void a2dp_sink_stats(struct a2dp_sink_stats *out);

#endif
