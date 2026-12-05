#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for recvmsg()/SCM_RIGHTS; DE builds already define it */
#endif
#include "display_ctx_internal.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * producer_output.c — output paths: the bounded synchronous send used by
 * the push APIs and the asynchronous queue behind the queue/flush APIs,
 * kept in one order domain per data channel.
 */

size_t pending_output_bytes(const display_ctx *ctx)
{
    return ctx && !ctx->fallback ? ctx->output_bytes : 0;
}

/* A work budget keeps even a constantly draining consumer from monopolising a
 * compositor callback. Pending does not mean failure and never drops a session. */
int flush_queued_output(display_ctx *ctx)
{
    if (!ctx || ctx->fallback) { errno = ENOTCONN; return -1; }
    for (unsigned budget = 0; budget < 16 && ctx->output_head; ++budget) {
        struct output_message *message = ctx->output_head;
        ssize_t n = send(ctx->data_fd, message->bytes + message->offset,
                         message->size - message->offset,
                         MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n > 0) {
            message->offset += (size_t)n;
            if (message->offset != message->size) continue;
            ctx->output_bytes -= message->size;
            ctx->output_head = message->next;
            if (!ctx->output_head) ctx->output_tail = NULL;
            free(message);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 1;
        anland_producer_enter_fallback(ctx);
        return -1;
    }
    return ctx->output_head ? 1 : 0;
}

int queue_output_event_with_length(display_ctx *ctx,
                                  const struct OutputEvent *event,
                                  const void *payload, size_t size)
{
    if (!ctx || ctx->fallback) { errno = ENOTCONN; return -1; }
    if (!event || size > OUTPUT_PAYLOAD_MAX || (size && !payload) ||
        (event->type == OUTPUT_TYPE_CLIPBOARD && event->clipboard.size != size) ||
        (event->type != OUTPUT_TYPE_CLIPBOARD && size != 0)) {
        errno = EINVAL;
        return -1;
    }
    const size_t total = sizeof(struct data_msg) + sizeof(*event) + size;
    if (total > OUTPUT_QUEUE_MAX - ctx->output_bytes) {
        errno = ENOBUFS; /* Reject atomically: the existing queue remains valid. */
        return -1;
    }
    struct output_message *message = malloc(sizeof(*message) + total);
    if (!message) return -1;
    message->next = NULL;
    message->size = total;
    message->offset = 0;
    struct data_msg header = {.type = DATA_MSG_OUTPUT_EVENT, .size = sizeof(*event)};
    memcpy(message->bytes, &header, sizeof(header));
    memcpy(message->bytes + sizeof(header), event, sizeof(*event));
    if (size) memcpy(message->bytes + sizeof(header) + sizeof(*event), payload, size);
    if (ctx->output_tail) ctx->output_tail->next = message;
    else ctx->output_head = message;
    ctx->output_tail = message;
    ctx->output_bytes += total;
    return 0;
}

int queue_clipboard(display_ctx *ctx, const void *text, size_t size)
{
    if (size > OUTPUT_PAYLOAD_MAX || (size && !text)) { errno = EINVAL; return -1; }
    struct OutputEvent event;
    memset(&event, 0, sizeof(event));
    event.type = OUTPUT_TYPE_CLIPBOARD;
    event.clipboard.size = (uint32_t)size;
    return queue_output_event_with_length(ctx, &event, text, size);
}

// A bounded synchronous send preserves the existing API's completed-write
// contract. On partial failure, detach: continuing would corrupt stream framing.
static int output_send(display_ctx *ctx, const void *bytes, size_t size)
{
    size_t offset=0;
    int64_t deadline=anland_producer_monotonic_ms()+10;
    /* Existing complete-write APIs must not overtake an async message's prefix.
     * Preserve their old deadline/error contract; async users drive flush alone. */
    while (ctx->output_head) {
        int rc = flush_queued_output(ctx);
        if (rc < 0) return -1;
        if (rc == 0) break;
        int remaining = (int)(deadline - anland_producer_monotonic_ms());
        struct pollfd pfd = {.fd = ctx->data_fd, .events = POLLOUT};
        if (remaining <= 0 || poll(&pfd, 1, remaining) <= 0 ||
            !(pfd.revents & POLLOUT)) {
            anland_producer_enter_fallback(ctx);
            return -1;
        }
    }
    while (offset < size) {
        if (anland_producer_monotonic_ms() >= deadline) { anland_producer_enter_fallback(ctx); return -1; }
        ssize_t n=send(ctx->data_fd,(const char *)bytes+offset,size-offset,MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) { offset+=(size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int remaining=(int)(deadline-anland_producer_monotonic_ms());
            struct pollfd pfd={.fd=ctx->data_fd,.events=POLLOUT};
            if (remaining > 0 && poll(&pfd,1,remaining)>0 && (pfd.revents & POLLOUT)) continue;
        }
        anland_producer_enter_fallback(ctx); return -1;
    }
    return 0;
}

int push_resources_request(display_ctx *ctx, uint32_t service_type, const uint32_t *args)
{
    struct OutputEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = OUTPUT_TYPE_RESOURCES_REQUEST;
    ev.resources_request.type = service_type;
    if (args) {
        ev.resources_request.args[0] = args[0];
        ev.resources_request.args[1] = args[1];
        ev.resources_request.args[2] = args[2];
    }
    return push_output_event(ctx, &ev);
}

int push_output_event(display_ctx *ctx, const struct OutputEvent *event)
{
    if (ctx->fallback)
        return 0;

    struct data_msg hdr = { .type = DATA_MSG_OUTPUT_EVENT, .size = sizeof(struct OutputEvent) };
    uint8_t msg[sizeof(struct data_msg) + sizeof(struct OutputEvent)];
    memcpy(msg, &hdr, sizeof(hdr));
    memcpy(msg + sizeof(hdr), event, sizeof(*event));

    if (output_send(ctx, msg, sizeof(msg)) < 0) {
        anland_producer_enter_fallback(ctx);
        return -1;
    }
    return 0;
}
int push_output_event_with_length(display_ctx *ctx, const struct OutputEvent *event, void* payload, size_t size)
{
    if (ctx->fallback)
        return 0;

    struct data_msg hdr = { .type = DATA_MSG_OUTPUT_EVENT, .size = sizeof(struct OutputEvent) };
    const size_t msg_size = sizeof(struct data_msg) + sizeof(struct OutputEvent) + size;
    uint8_t *msg = (uint8_t *)malloc(msg_size);
    if (!msg)
        return -1;
    memcpy(msg, &hdr, sizeof(hdr));
    memcpy(msg + sizeof(hdr), event, sizeof(*event));
    if (size > 0)
        memcpy(msg + sizeof(hdr) + sizeof(struct OutputEvent), payload, size);

    if (output_send(ctx, msg, msg_size) < 0) {
        free(msg);
        anland_producer_enter_fallback(ctx);
        return -1;
    }
    free(msg);
    return 0;
}
