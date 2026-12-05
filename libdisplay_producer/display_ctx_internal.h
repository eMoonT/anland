#ifndef DISPLAY_PRODUCER_INTERNAL_H
#define DISPLAY_PRODUCER_INTERNAL_H

/*
 * display_ctx_internal.h — shared state for the producer library's four
 * translation units (producer_session/input/output/present). Not part of
 * the public API: display_producer.h stays frozen, this header is how the
 * split files share the context struct and the cross-unit helpers that
 * used to be file-static (session teardown and the monotonic clock).
 */

#include "display_producer.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One bounded stream record; ancillary ownership survives short reads. */
struct handshake_record {
    unsigned char bytes[sizeof(struct data_msg) + MAX_BUFS * sizeof(struct buf_info)];
    size_t used;
    int fds[MAX_BUFS], fd_count;
};

#define OUTPUT_QUEUE_MAX (2U * 1024U * 1024U)
#define OUTPUT_PAYLOAD_MAX (1024U * 1024U)

/* One writer/order per data channel. A queued frame remains accounted until its
 * last byte is sent; on session teardown no suffix can survive into a new one. */
struct output_message {
    struct output_message *next;
    size_t size, offset;
    unsigned char bytes[];
};

struct display_ctx {
    int      ctrl_fd;
    int      data_fd;
    int      buf_ready_efd;
    int      fence_fd;        /* write end of the dedicated render-done fence channel */
    int      shm_fd;
    int      audio_fd;        /* local end of the bidirectional audio socketpair (hello slot 4) */
    int      pending_render_fence; /* render-done fence for the in-flight frame */
    volatile uint32_t *shm_ptr;
    uint32_t screen_w, screen_h;
    uint32_t pixel_format;
    uint32_t refresh;
    bool     fallback;
    bool     have_screen_info, pickup_requested;
    unsigned char screen_bytes[sizeof(struct ctrl_msg) + sizeof(struct screen_info)];
    size_t screen_used;
    size_t pickup_sent;
    struct handshake_record pickup, buffers;

    int      dmabuf_fds[MAX_BUFS];
    struct buf_info dmabuf_infos[MAX_BUFS];
    int      buf_count;
    // Input framing state survives partial socket reads; owned by this context.
    unsigned char *input_bytes;
    size_t input_size, input_used;
    size_t input_capacity; /* allocated size of input_bytes; grows, never shrinks */
    int input_kind;
    int input_fds[64], input_fd_count;
    int64_t input_deadline;
    struct output_message *output_head, *output_tail;
    size_t output_bytes;


    void (*pre_release_cb)(void *);
    void  *pre_release_userdata;
    void (*fallback_cb)(void *);
    void  *fallback_userdata;
};

int64_t anland_producer_monotonic_ms(void);
void anland_producer_clear_output_queue(display_ctx *ctx);
void anland_producer_release_consumer_resources(display_ctx *ctx);
void anland_producer_enter_fallback(display_ctx *ctx);

#endif
