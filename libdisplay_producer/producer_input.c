#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for recvmsg()/SCM_RIGHTS; DE builds already define it */
#endif
#include "display_ctx_internal.h"
#include "fdpass.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * producer_input.c — the input framing state machine: partial reads are
 * context-owned until a whole frame lands, framing errors end the
 * session, and the 5-second absolute deadline is never extended.
 */

/* A zero timeout really is non-blocking. Partial bytes/fds remain context-owned
 * until the complete frame is available. A framing error ends the session rather
 * than ever parsing leftover payload as an event. Callers serialize the context. */
static int input_step(display_ctx *ctx, void *out, size_t size, int kind, int timeout_ms)
{
    if (ctx->fallback) return 0;
    if (ctx->input_kind == 0) {
        if (!size || size > 1024u * 1024u) { anland_producer_enter_fallback(ctx); return -1; }
        /* Resident frame buffer: grown to the largest frame seen and kept
         * for the next one, so the input hot path stops paying a malloc/free
         * pair per event. Freed only when the session is torn down. */
        if (ctx->input_capacity < size) {
            unsigned char *grown = realloc(ctx->input_bytes, size);
            if (!grown) { anland_producer_enter_fallback(ctx); return -1; }
            ctx->input_bytes = grown; ctx->input_capacity = size;
        }
        ctx->input_size = size; ctx->input_used = 0; ctx->input_kind = kind;
        ctx->input_deadline = kind == 1 ? 0 : anland_producer_monotonic_ms()+5000;
        // An idle connection is not incomplete; an announced payload is.
    }
    if (ctx->input_size != size || ctx->input_kind != kind ||
        (ctx->input_deadline && anland_producer_monotonic_ms() >= ctx->input_deadline)) { anland_producer_enter_fallback(ctx); return -1; }
    struct pollfd pfd = { .fd=ctx->data_fd, .events=POLLIN };
    // Never extend the frame's absolute deadline, even for timeout=-1.
    int remaining = ctx->input_deadline ? (int)(ctx->input_deadline - anland_producer_monotonic_ms()) : 5000;
    int wait = timeout_ms < 0 || timeout_ms > remaining ? remaining : timeout_ms;
    int ready = poll(&pfd, 1, wait);
    if (ready < 0) {
        if (errno == EINTR) return 0;
        anland_producer_enter_fallback(ctx); return -1;
    }
    if (!ready) return 0;
    for (int budget = 0; budget < 16 && ctx->input_used < size; ++budget) {
        ssize_t n;
        if (kind == 3) {
            /* fdpass enforces the same rules the open-coded loop did:
             * truncation is fatal, and fds beyond the remaining capacity
             * fail the session instead of being silently dropped. */
            int got = 0;
            errno = 0;
            n = fdpass_recv_flags(ctx->data_fd,
                                  ctx->input_bytes + ctx->input_used,
                                  size - ctx->input_used,
                                  ctx->input_fds + ctx->input_fd_count,
                                  64 - ctx->input_fd_count, &got,
                                  MSG_DONTWAIT);
            if (n > 0) ctx->input_fd_count += got;
            else if (n < 0 && errno == EPROTO) { anland_producer_enter_fallback(ctx); return -1; }
        } else {
            n = recv(ctx->data_fd, ctx->input_bytes + ctx->input_used,
                     size - ctx->input_used, MSG_DONTWAIT);
        }
        if (n > 0) {
            if (!ctx->input_deadline) ctx->input_deadline=anland_producer_monotonic_ms()+5000;
            ctx->input_used += (size_t)n;
        }
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        else { anland_producer_enter_fallback(ctx); return -1; }
    }
    if (ctx->input_used != size) return 0;
    memcpy(out, ctx->input_bytes, size);
    ctx->input_size=ctx->input_used=0; ctx->input_kind=0;
    return 1;
}

static int input_read(display_ctx *ctx, void *out, size_t size, int kind, int timeout_ms)
{
    if (ctx->fallback) return 0;
    int64_t deadline=anland_producer_monotonic_ms()+(timeout_ms < 0 ? 5000 : timeout_ms);
    do {
        int remaining=timeout_ms == 0 ? 0 : (int)(deadline-anland_producer_monotonic_ms());
        if (remaining < 0) remaining=0;
        int rc=input_step(ctx,out,size,kind,remaining);
        if (rc != 0 || timeout_ms == 0) return rc;
        if (anland_producer_monotonic_ms() >= deadline) {
            if (ctx->input_used) { anland_producer_enter_fallback(ctx); return -1; }
            return 0;
        }
    } while (true);
}

bool input_header_pending(const display_ctx *ctx)
{
    return ctx && !ctx->fallback && ctx->input_kind == 1 && ctx->input_used > 0;
}

int poll_input_event(display_ctx *ctx, struct InputEvent *event, int timeout_ms)
{
    uint8_t bytes[sizeof(struct data_msg) + sizeof(struct InputEvent)];
    int rc = input_read(ctx, bytes, sizeof(bytes), 1, timeout_ms);
    if (rc <= 0) return rc;
    struct data_msg hdr; memcpy(&hdr, bytes, sizeof(hdr));
    if (hdr.type != DATA_MSG_INPUT_EVENT || hdr.size != sizeof(*event)) {
        anland_producer_enter_fallback(ctx); return -1;
    }
    memcpy(event, bytes + sizeof(hdr), sizeof(*event));
    /* SCREEN_INFO can precede Android's first refresh callback. Keep the
     * consumer's later, validated display rate visible through get_screen_info
     * without swallowing/reordering its input notification or payloads. */
    if (event->type == INPUT_TYPE_DISPLAY_REFRESH &&
        event->display.refresh_mhz > 0 && event->display.refresh_mhz <= INT32_MAX)
        ctx->refresh = event->display.refresh_mhz;
    return 1;
}
int poll_input_event_extend_fds(display_ctx *ctx, int *fds, int max_fds,
                                int *fd_count, int timeout_ms)
{
    *fd_count=0;
    struct data_msg hdr;
    int rc=input_read(ctx, &hdr, sizeof(hdr), 3, timeout_ms);
    if (rc <= 0) return rc;
    if (hdr.type != DATA_MSG_INPUT_EXTEND_FDS || hdr.size != 0 || max_fds < 0 || ctx->input_fd_count > max_fds) {
        anland_producer_enter_fallback(ctx); return -1;
    }
    *fd_count=ctx->input_fd_count;
    memcpy(fds,ctx->input_fds,(size_t)*fd_count * sizeof(int));
    ctx->input_fd_count=0; return 1;
}

int poll_input_event_extend_data(display_ctx *ctx, void *payload, size_t size, int timeout_ms)
{
    if (ctx->fallback)
        return 0;
    /* Empty text/clipboard events have no bytes to consume. Preserve the legacy
     * completed-read contract without allocating or detaching the session. */
    if (size == 0)
        return 1;
    return input_read(ctx, payload, size, 2, timeout_ms);
}
