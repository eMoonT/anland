#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for recvmsg()/SCM_RIGHTS; DE builds already define it */
#endif
#include "display_ctx_internal.h"
#include "fdpass.h"
#include "socket_utils.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/*
 * producer_session.c — connection, handshake and fallback lifecycle:
 * connect/HELLO, screen-info, fd pickup, dmabuf receive, and the
 * enter/exit-fallback paths that own consumer-resource teardown.
 */

/*
 * Release every consumer-side resource (dmabuf fds, the five picked-up fds and the
 * shm mapping), leaving the context holding only the daemon ctrl_fd. Does NOT touch
 * the fallback flag or fire the fallback callback — callers decide that. Idempotent.
 */
void anland_producer_clear_output_queue(display_ctx *ctx)
{
    while (ctx->output_head) {
        struct output_message *message = ctx->output_head;
        ctx->output_head = message->next;
        free(message);
    }
    ctx->output_tail = NULL;
    ctx->output_bytes = 0;
}
void anland_producer_release_consumer_resources(display_ctx *ctx)
{
    anland_producer_clear_output_queue(ctx);
    for (int i = 0; i < ctx->pickup.fd_count; ++i) close(ctx->pickup.fds[i]);
    for (int i = 0; i < ctx->buffers.fd_count; ++i) close(ctx->buffers.fds[i]);
    memset(&ctx->pickup, 0, sizeof(ctx->pickup));
    memset(&ctx->buffers, 0, sizeof(ctx->buffers));
    ctx->pickup_requested = false;
    ctx->pickup_sent = 0;
    for (int i = 0; i < ctx->buf_count; i++) {
        if (ctx->dmabuf_fds[i] >= 0) {
            close(ctx->dmabuf_fds[i]);
            ctx->dmabuf_fds[i] = -1;
        }
    }
    ctx->buf_count = 0;
    free(ctx->input_bytes); ctx->input_bytes = NULL;
    ctx->input_size = ctx->input_used = 0; ctx->input_kind = 0;
    ctx->input_capacity = 0;
    for (int i = 0; i < ctx->input_fd_count; ++i) close(ctx->input_fds[i]);
    ctx->input_fd_count = 0;


    if (ctx->data_fd >= 0)          { close(ctx->data_fd);          ctx->data_fd = -1; }
    if (ctx->buf_ready_efd >= 0)    { close(ctx->buf_ready_efd);    ctx->buf_ready_efd = -1; }
    if (ctx->fence_fd >= 0)         { close(ctx->fence_fd);         ctx->fence_fd = -1; }
    if (ctx->audio_fd >= 0)         { close(ctx->audio_fd);         ctx->audio_fd = -1; }
    if (ctx->pending_render_fence >= 0) { close(ctx->pending_render_fence); ctx->pending_render_fence = -1; }
    if (ctx->shm_ptr)               { munmap((void *)ctx->shm_ptr, sizeof(uint32_t)); ctx->shm_ptr = NULL; }
    if (ctx->shm_fd >= 0)           { close(ctx->shm_fd);           ctx->shm_fd = -1; }
}
void anland_producer_enter_fallback(display_ctx *ctx)
{
    if (ctx->fallback)
        return;
    ctx->fallback = true;

    if (ctx->pre_release_cb)
        ctx->pre_release_cb(ctx->pre_release_userdata);

    anland_producer_release_consumer_resources(ctx);

    if (ctx->fallback_cb)
        ctx->fallback_cb(ctx->fallback_userdata);
}

int64_t anland_producer_monotonic_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* 1 complete, 0 pending, -1 fatal. Never wait in a compositor callback.
 * recvmsg on every chunk catches split/extra SCM_RIGHTS, including on payload.
 * No prefix or descriptor is discarded on EAGAIN. Caller owns fatal cleanup.
 * The chunk receive itself is fdpass (truncation/excess stays EPROTO-fatal);
 * one relaxation versus the old open-coded loop: a non-SCM_RIGHTS control
 * message is ignored instead of failing the handshake — only SCM_RIGHTS is
 * ever sent on this channel. Fds accumulate across chunks into the record,
 * whose own MAX_BUFS cap still closes overflow and fails the session. */
static int handshake_read(int fd, struct handshake_record *r, size_t total)
{
    for (unsigned budget = 0; budget < 16 && r->used < total; ++budget) {
        int arrived[MAX_BUFS];
        int got = 0;
        errno = 0;
        ssize_t n = fdpass_recv_flags(fd, r->bytes + r->used, total - r->used,
                                      arrived, MAX_BUFS, &got, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            if (!errno) errno = ECONNRESET; /* clean EOF */
            return -1;
        }
        for (int i = 0; i < got; ++i) {
            if (r->fd_count < MAX_BUFS) {
                r->fds[r->fd_count++] = arrived[i];
                continue;
            }
            for (int j = i; j < got; ++j) close(arrived[j]);
            errno = EPROTO;
            return -1;
        }
        r->used += (size_t)n;
    }
    return r->used >= total;
}

static int pickup_fds(display_ctx *ctx)
{
    if (ctx->data_fd >= 0) return 1;
    struct ctrl_msg request = {.type=CTRL_MSG_PICKUP_FDS, .size=0};
    if (ctx->pickup_sent < sizeof(request)) {
        ssize_t n=send(ctx->ctrl_fd, (unsigned char *)&request+ctx->pickup_sent,
            sizeof(request)-ctx->pickup_sent, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        if (n <= 0) return -1;
        ctx->pickup_sent+=(size_t)n;
        if (ctx->pickup_sent != sizeof(request)) return 0;
        ctx->pickup_requested=true;
    }
    int rc=handshake_read(ctx->ctrl_fd, &ctx->pickup, sizeof(struct ctrl_msg));
    if (rc != 1) return rc;
    struct ctrl_msg resp;
    memcpy(&resp,ctx->pickup.bytes,sizeof(resp));
    if (resp.type != CTRL_MSG_FDS_READY || resp.size != 0 || ctx->pickup.fd_count != 5) {
        errno=EPROTO; return -1;
    }
    /* { buf_ready, fence, data, shm, audio }; ownership transfers exactly once. */
    ctx->buf_ready_efd=ctx->pickup.fds[0];
    ctx->fence_fd=ctx->pickup.fds[1];
    ctx->data_fd=ctx->pickup.fds[2];
    ctx->shm_fd=ctx->pickup.fds[3];
    ctx->audio_fd=ctx->pickup.fds[4];
    ctx->pickup.fd_count=0;
    ctx->pickup_requested=false;
    ctx->shm_ptr=mmap(NULL,sizeof(uint32_t),PROT_READ,MAP_SHARED,ctx->shm_fd,0);
    if (ctx->shm_ptr == MAP_FAILED) { ctx->shm_ptr=NULL; return -1; }
    return 1;
}

static int receive_dmabufs(display_ctx *ctx)
{
    if (ctx->buf_count > 0) return 1;
    int rc=handshake_read(ctx->data_fd,&ctx->buffers,sizeof(struct data_msg));
    if (rc != 1) return rc;
    struct data_msg header;
    memcpy(&header,ctx->buffers.bytes,sizeof(header));
    if (header.type != DATA_MSG_BUFS_READY || header.size == 0 ||
        header.size % sizeof(struct buf_info) ||
        header.size > MAX_BUFS * sizeof(struct buf_info)) { errno=EPROTO; return -1; }
    rc=handshake_read(ctx->data_fd,&ctx->buffers,sizeof(header)+header.size);
    if (rc != 1) return rc;
    int count=(int)(header.size/sizeof(struct buf_info));
    if (count != ctx->buffers.fd_count) { errno=EPROTO; return -1; }
    for (int i=0; i<count; ++i) {
        ctx->dmabuf_fds[i]=ctx->buffers.fds[i];
        memcpy(&ctx->dmabuf_infos[i],ctx->buffers.bytes+sizeof(header)+i*sizeof(struct buf_info),
            sizeof(struct buf_info));
    }
    ctx->buffers.fd_count=0;
    ctx->buf_count=count;
    return 1;
}

/* Keep the daemon HELLO live while its display connector is absent. Partial
 * screen-info bytes are owned here, never discarded/reinterpreted by a WM. */
static int receive_screen_info(display_ctx *ctx, int timeout_ms)
{
    if (ctx->have_screen_info) return 1;
    struct pollfd pfd = {.fd=ctx->ctrl_fd, .events=POLLIN};
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc < 0) return errno == EINTR ? 0 : -1;
    if (rc == 0) return 0;
    while (ctx->screen_used < sizeof(ctx->screen_bytes)) {
        ssize_t n = recv(ctx->ctrl_fd, ctx->screen_bytes + ctx->screen_used,
            sizeof(ctx->screen_bytes) - ctx->screen_used, MSG_DONTWAIT);
        if (n > 0) {
            ctx->screen_used += (size_t)n; continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        return -1;
    }
    struct ctrl_msg hdr;
    struct screen_info si;
    memcpy(&hdr, ctx->screen_bytes, sizeof(hdr));
    memcpy(&si, ctx->screen_bytes + sizeof(hdr), sizeof(si));
    if (hdr.type != CTRL_MSG_SCREEN_INFO || hdr.size != sizeof(si) ||
        !si.width || !si.height) { errno=EPROTO; return -1; }
    ctx->screen_w=si.width; ctx->screen_h=si.height;
    ctx->pixel_format=si.format; ctx->refresh=si.refresh;
    ctx->have_screen_info=true;
    return 1;
}

static int connect_daemon(display_ctx **out, const char *socket_path, bool deferred)
{
    display_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx)
        return -1;

    ctx->ctrl_fd = -1;
    ctx->data_fd = -1;
    ctx->buf_ready_efd = -1;
    ctx->fence_fd = -1;
    ctx->shm_fd = -1;
    ctx->audio_fd = -1;
    ctx->pending_render_fence = -1;
    ctx->shm_ptr = NULL;
    ctx->fallback = true; // stay in fallback until try_exit_fallback() succeeds
    for (int i = 0; i < MAX_BUFS; i++)
        ctx->dmabuf_fds[i] = -1;

    ctx->ctrl_fd = connect_unix(socket_path);
    if (ctx->ctrl_fd < 0)
        goto fail;
    // Bound HELLO writes only; readiness reads use poll + MSG_DONTWAIT.
    struct timeval io_timeout = {.tv_sec=0, .tv_usec=100000};
    if (setsockopt(ctx->ctrl_fd, SOL_SOCKET, SO_RCVTIMEO, &io_timeout, sizeof(io_timeout)) < 0 ||
        setsockopt(ctx->ctrl_fd, SOL_SOCKET, SO_SNDTIMEO, &io_timeout, sizeof(io_timeout)) < 0)
        goto fail;

    struct ctrl_msg hdr = { .type = CTRL_MSG_PRODUCER_HELLO, .size = 0 };
    if (send_all(ctx->ctrl_fd, &hdr, sizeof(hdr)) < 0)
        goto fail;

    int ready;
    do {
        ready = receive_screen_info(ctx, deferred ? 0 : -1);
    } while (!deferred && ready == 0);
    if (ready < 0) goto fail;

    // Daemon handshake only: geometry may be deferred; consumer fds and
    // dmabufs are deliberately left for try_exit_fallback() so the backend brings
    // the consumer up through the single reconnect path. Stay in fallback.
    *out = ctx;
    return 0;

fail:
    if (ctx->ctrl_fd >= 0)
        close(ctx->ctrl_fd);
    free(ctx);
    return -1;
}

int connect_to_deamon(display_ctx **out, const char *socket_path)
{
    return connect_daemon(out, socket_path, false);
}
int connect_to_deamon_deferred(display_ctx **out, const char *socket_path)
{
    return connect_daemon(out, socket_path, true);
}

void disconnect(display_ctx *ctx)
{
    if (!ctx)
        return;
    anland_producer_release_consumer_resources(ctx);
    if (ctx->ctrl_fd >= 0)
        close(ctx->ctrl_fd);
    free(ctx);
}

int set_pre_release_callback(display_ctx *ctx, void (*on_pre_release)(void *), void *userdata)
{
    ctx->pre_release_cb = on_pre_release;
    ctx->pre_release_userdata = userdata;
    return 0;
}

int set_fallback_callback(display_ctx *ctx, void (*on_fallback)(void *), void *userdata)
{
    ctx->fallback_cb = on_fallback;
    ctx->fallback_userdata = userdata;
    return 0;
}

bool is_fallback(display_ctx *ctx)
{
    return ctx->fallback;
}

bool is_daemon_alive(display_ctx *ctx)
{
    if (!ctx || ctx->ctrl_fd < 0)
        return false;

    /* Non-blocking liveness probe: a healthy idle daemon connection reports no
     * revents at all, a closed/restarted one reports POLLHUP (or POLLERR when the
     * peer went away mid-write). Nothing is consumed from the socket. */
    struct pollfd pfd = { .fd = ctx->ctrl_fd, .events = POLLIN };
    if (poll(&pfd, 1, 0) < 0)
        return false;

    return !(pfd.revents & (POLLHUP | POLLERR | POLLNVAL));
}

void force_fallback(display_ctx *ctx)
{
    if (!ctx) return;
    if (ctx->fallback) {
        /* An abandoned outstanding control response cannot become a new attempt. */
        bool outstanding=ctx->data_fd < 0 && (ctx->pickup_sent || ctx->pickup.used);
        anland_producer_release_consumer_resources(ctx);
        if (outstanding && ctx->ctrl_fd >= 0) { close(ctx->ctrl_fd); ctx->ctrl_fd=-1; }
        return;
    }

    ctx->fallback = true;
    if (ctx->pre_release_cb)
        ctx->pre_release_cb(ctx->pre_release_userdata);
    anland_producer_release_consumer_resources(ctx);
}

int try_exit_fallback(display_ctx *ctx)
{
    if (!ctx || ctx->ctrl_fd < 0) { errno=ENOTCONN; return -1; }
    if (!ctx->fallback) return 0;
    int rc=receive_screen_info(ctx,0);
    if (rc < 0) goto control_failure;
    if (!rc) { errno=EAGAIN; return -1; }
    rc=pickup_fds(ctx);
    if (rc < 0) goto control_failure;
    if (!rc) { errno=EAGAIN; return -1; }
    rc=receive_dmabufs(ctx);
    if (rc < 0) goto consumer_failure;
    if (!rc) { errno=EAGAIN; return -1; }
    ctx->fallback=false;
    return 0;

control_failure:
    /* The protocol has no attempt ID. Closing an ambiguous control stream is
     * mandatory: late bytes/fds must never be interpreted as the next pickup. */
    if (ctx->ctrl_fd >= 0) { close(ctx->ctrl_fd); ctx->ctrl_fd=-1; }
consumer_failure: {
    int saved=errno;
    anland_producer_release_consumer_resources(ctx);
    errno=saved;
    return -1;
}
}
