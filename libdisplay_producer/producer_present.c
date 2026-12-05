#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for recvmsg()/SCM_RIGHTS; DE builds already define it */
#endif
#include "display_ctx_internal.h"
#include "fdpass.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/*
 * producer_present.c — presentation and accessors: the render fence and
 * trigger_refresh, buffer-ready polling, and the get_* views over the
 * session's dmabufs and shared index page.
 */

int get_screen_info(display_ctx *ctx, uint32_t *width, uint32_t *height, uint32_t *format, uint32_t *refresh)
{
    *width  = ctx->screen_w;
    *height = ctx->screen_h;
    *format = ctx->pixel_format;
    *refresh = ctx->refresh;
    return 0;
}

/* Stash the render-done fence for the in-flight frame (created in doEndFrame).
 * trigger_refresh sends it to the consumer. Closes any previous unconsumed stash. */
void set_render_fence(display_ctx *ctx, int fence_fd)
{
    if (ctx->pending_render_fence >= 0)
        close(ctx->pending_render_fence);
    ctx->pending_render_fence = fence_fd;
}

int trigger_refresh(display_ctx *ctx)
{
    if (ctx->fallback) {
        if (ctx->pending_render_fence >= 0) {
            close(ctx->pending_render_fence);
            ctx->pending_render_fence = -1;
        }
        return 0;
    }

    /* Send exactly one render-done message per frame on the dedicated fence channel
     * (producer->consumer). The message itself is the "frame rendered" signal -- no
     * separate eventfd, no cross-channel ordering. The render fence rides as
     * SCM_RIGHTS ancillary data when we have one; otherwise a bare byte is sent so
     * the consumer's per-frame recv always has exactly one message (it then queues
     * with -1). The consumer hands the fence to queueBuffer -> SurfaceFlinger waits
     * GPU-side. NON-BLOCKING: this runs on kwin's main thread, which must never block
     * on our socket. In lockstep the consumer always drains, so the one-message
     * buffer never fills; a momentary miss self-heals via the consumer's 5s
     * poll->fallback rather than freezing the compositor. data_fd's reverse direction
     * is intentionally left unused (reserved for future extension). */
    char b = 0;
    const int fence = ctx->pending_render_fence;
    const int sent = fdpass_send(ctx->fence_fd, &b, 1,
                                 fence >= 0 ? &fence : NULL,
                                 fence >= 0 ? 1 : 0,
                                 MSG_DONTWAIT) == 0 ? 1 : -1;
    if (sent != 1) {
        anland_producer_enter_fallback(ctx);
        return -1;
    }
    if (ctx->pending_render_fence >= 0) {
        close(ctx->pending_render_fence);
        ctx->pending_render_fence = -1;
    }
    return 0;
}

int poll_buffer_ready(display_ctx *ctx, int timeout_ms)
{
    if (!ctx) { errno = EINVAL; return -1; }
    if (ctx->fallback) return 0;
    /* One poll serves both ACK/initial-target readiness and peer health.
     * eventfd alone cannot report a consumer closing before its first target.
     * Only poll socket hangups: never steal input or ancillary bytes. */
    struct pollfd channels[] = {
        {.fd = ctx->buf_ready_efd, .events = POLLIN},
        {.fd = ctx->ctrl_fd, .events = POLLRDHUP},
        {.fd = ctx->data_fd, .events = POLLRDHUP},
    };
    int rc = poll(channels, sizeof(channels) / sizeof(channels[0]), timeout_ms);
    if (rc < 0 && errno == EINTR) return 0;
    int error = rc < 0 ? errno : ECONNRESET;
    bool lost = rc < 0;
    for (size_t i = 0; i < sizeof(channels) / sizeof(channels[0]); ++i) {
        lost |= channels[i].fd < 0 ||
            (channels[i].revents & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL)) != 0;
    }
    if (!lost) return (channels[0].revents & POLLIN) != 0;
    anland_producer_enter_fallback(ctx);
    errno = error;
    return -1;
}

int get_data_fd(display_ctx *ctx)
{
    return ctx->data_fd;
}

/* Current local end of the audio socketpair, or -1 in fallback. The value changes
 * across reconnects (each pickup installs a fresh socket), so the audio engine must
 * be re-pointed via anland_audio_set_fd() rather than caching it. */
int get_audio_fd(display_ctx *ctx)
{
    return ctx->fallback ? -1 : ctx->audio_fd;
}

int get_buffer_ready_fd(display_ctx *ctx)
{
    return ctx->buf_ready_efd;
}

int get_buf_count(display_ctx *ctx)
{
    return ctx->buf_count;
}

int get_selected_idx(display_ctx *ctx)
{
    int raw = get_selected_idx_raw(ctx);
    return (raw >= 0 && raw < ctx->buf_count) ? raw : 0;
}

/* Unclamped view of the consumer's shared index page. The producer must not
 * trust this value: it is written by the consumer and read without a lock, so a
 * backend that switches framebuffers on it checks it against get_buf_count()
 * first and treats anything else as consumer loss. */
int get_selected_idx_raw(display_ctx *ctx)
{
    if (!ctx || !ctx->shm_ptr)
        return -1;
    return (int)(*ctx->shm_ptr);
}

int get_dmabuf_fd(display_ctx *ctx)
{
    return get_dmabuf_fd_at(ctx, get_selected_idx(ctx));
}

int get_dmabuf_fd_at(display_ctx *ctx, int idx)
{
    if (idx < 0 || idx >= ctx->buf_count)
        return -1;
    return ctx->dmabuf_fds[idx];
}

int get_dmabuf_info(display_ctx *ctx, struct buf_info *info)
{
    return get_dmabuf_info_at(ctx, get_selected_idx(ctx), info);
}

int get_dmabuf_info_at(display_ctx *ctx, int idx, struct buf_info *info)
{
    if (idx < 0 || idx >= ctx->buf_count)
        return -1;
    *info = ctx->dmabuf_infos[idx];
    return 0;
}
