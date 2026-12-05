/*
 * session_smoke_test — producer session round-trip against a fake daemon
 * and a fake consumer living in the same process.
 *
 * The fake daemon thread accepts the producer's HELLO on a private unix
 * socket, answers with SCREEN_INFO, then hands over the five session fds
 * (buf_ready eventfd, fence, data, shm, audio) on PICKUP_FDS. The main
 * thread plays the consumer on the other ends of those channels: it
 * publishes two fake dmabufs (memfds), pushes one input event, raises
 * buffer-ready, and reads back the fence byte and one output event.
 *
 * This exercises the real connect_to_deamon()/try_exit_fallback() state
 * machine end to end without a compositor or an Android device, so a
 * framing or fd-handling regression fails in CI instead of on a phone.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "display_producer.h"
#include "protocol.h"
#include "socket_utils.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define TEST_WIDTH 1920u
#define TEST_HEIGHT 1080u
#define TEST_BUFS 2

static char g_sock_dir[256];
static char g_sock_path[320];
static int g_pickup_fds[5]; /* fds the fake daemon hands to the producer */
static int g_daemon_conn = -1; /* accepted control connection, kept open */

static int send_with_fds(int sock, const void *data, size_t len,
                         const int *fds, int fd_count)
{
    struct iovec iov = { .iov_base = (void *)data, .iov_len = len };
    char control[CMSG_SPACE(sizeof(int) * 8)];
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
    if (fd_count > 0) {
        memset(control, 0, sizeof(control));
        msg.msg_control = control;
        msg.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)fd_count);
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)fd_count);
        memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)fd_count);
    }
    ssize_t n = sendmsg(sock, &msg, MSG_NOSIGNAL);
    return n == (ssize_t)len ? 0 : -1;
}

static void *fake_daemon(void *unused)
{
    (void)unused;
    int listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(listener >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, g_sock_path, sizeof(addr.sun_path) - 1);
    assert(bind(listener, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    assert(listen(listener, 1) == 0);

    g_daemon_conn = accept(listener, NULL, NULL);
    assert(g_daemon_conn >= 0);
    close(listener);

    /* Producer HELLO, then our SCREEN_INFO reply. */
    struct ctrl_msg hello;
    assert(recv_all(g_daemon_conn, &hello, sizeof(hello)) == 0);
    assert(hello.type == CTRL_MSG_PRODUCER_HELLO);

    struct {
        struct ctrl_msg hdr;
        struct screen_info info;
    } screen = {
        .hdr = { .type = CTRL_MSG_SCREEN_INFO, .size = sizeof(struct screen_info) },
        .info = { .width = TEST_WIDTH, .height = TEST_HEIGHT,
                  .format = 1, .refresh = 120000 },
    };
    assert(send_all(g_daemon_conn, &screen, sizeof(screen)) == 0);

    /* PICKUP_FDS request, then FDS_READY with the five session fds. */
    struct ctrl_msg pickup;
    assert(recv_all(g_daemon_conn, &pickup, sizeof(pickup)) == 0);
    assert(pickup.type == CTRL_MSG_PICKUP_FDS);

    struct ctrl_msg ready = { .type = CTRL_MSG_FDS_READY, .size = 0 };
    assert(send_with_fds(g_daemon_conn, &ready, sizeof(ready),
                         g_pickup_fds, 5) == 0);
    return NULL;
}

int main(void)
{
    /* Session channels the "consumer" (this process) creates up front. */
    int data_pair[2], fence_pair[2], audio_pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, data_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fence_pair) == 0);
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, audio_pair) == 0);
    int buf_ready = eventfd(0, EFD_CLOEXEC);
    int shm = memfd_create("anland-smoke-index", MFD_CLOEXEC);
    assert(buf_ready >= 0 && shm >= 0);
    assert(ftruncate(shm, sizeof(uint32_t)) == 0);
    uint32_t *shm_page = mmap(NULL, sizeof(uint32_t), PROT_READ | PROT_WRITE,
                              MAP_SHARED, shm, 0);
    assert(shm_page != MAP_FAILED);
    *shm_page = 0;

    int dmabufs[TEST_BUFS];
    for (int i = 0; i < TEST_BUFS; i++) {
        dmabufs[i] = memfd_create("anland-smoke-dmabuf", MFD_CLOEXEC);
        assert(dmabufs[i] >= 0);
    }

    /* { buf_ready, fence, data, shm, audio } — the pickup order. */
    g_pickup_fds[0] = buf_ready;
    g_pickup_fds[1] = fence_pair[0];
    g_pickup_fds[2] = data_pair[0];
    g_pickup_fds[3] = shm;
    g_pickup_fds[4] = audio_pair[0];

    char tmpl[] = "/tmp/anland-smoke-XXXXXX";
    assert(mkdtemp(tmpl) != NULL);
    snprintf(g_sock_dir, sizeof(g_sock_dir), "%s", tmpl);
    snprintf(g_sock_path, sizeof(g_sock_path), "%s/daemon.sock", tmpl);

    pthread_t daemon_thread;
    assert(pthread_create(&daemon_thread, NULL, fake_daemon, NULL) == 0);
    /* The listener is created inside the thread; connect_to_deamon would
     * fail if it wins the race, so wait for the socket file to appear. */
    for (int i = 0; i < 200 && access(g_sock_path, F_OK) != 0; i++)
        usleep(5000);

    display_ctx *ctx = NULL;
    assert(connect_to_deamon(&ctx, g_sock_path) == 0);
    assert(ctx && is_fallback(ctx));

    uint32_t w = 0, h = 0, format = 0, refresh = 0;
    assert(get_screen_info(ctx, &w, &h, &format, &refresh) == 0);
    assert(w == TEST_WIDTH && h == TEST_HEIGHT && refresh == 120000);

    /* Consumer side: publish the dmabuf set on the data channel. */
    struct {
        struct data_msg hdr;
        struct buf_info infos[TEST_BUFS];
    } bufs;
    bufs.hdr.type = DATA_MSG_BUFS_READY;
    bufs.hdr.size = sizeof(bufs.infos);
    for (int i = 0; i < TEST_BUFS; i++) {
        bufs.infos[i] = (struct buf_info){
            .stride = TEST_WIDTH * 4, .width = TEST_WIDTH,
            .height = TEST_HEIGHT, .format = 1, .modifier = 0, .offset = 0,
        };
    }
    assert(send_with_fds(data_pair[1], &bufs, sizeof(bufs),
                         dmabufs, TEST_BUFS) == 0);

    /* The handshake is staged: -1/EAGAIN means "still pending", so drive
     * it the way a real backend's reconnect loop does, with a deadline. */
    int exited = 0;
    for (int i = 0; i < 500 && !exited; i++) {
        if (try_exit_fallback(ctx) == 0)
            exited = 1;
        else if (errno == EAGAIN)
            usleep(10000);
        else
            break;
    }
    assert(exited);
    assert(!is_fallback(ctx));
    assert(get_buf_count(ctx) == TEST_BUFS);

    /* The shared index page steers buffer selection, with clamping. */
    *shm_page = 1;
    assert(get_selected_idx(ctx) == 1);
    struct buf_info info;
    assert(get_dmabuf_info(ctx, &info) == 0);
    assert(info.width == TEST_WIDTH && info.height == TEST_HEIGHT);
    *shm_page = 7;
    assert(get_selected_idx_raw(ctx) == 7);
    assert(get_selected_idx(ctx) == 0);
    *shm_page = 0;

    /* Consumer -> producer: one key input event. */
    struct {
        struct data_msg hdr;
        struct InputEvent event;
    } input;
    input.hdr.type = DATA_MSG_INPUT_EVENT;
    input.hdr.size = sizeof(struct InputEvent);
    memset(&input.event, 0, sizeof(input.event));
    input.event.type = INPUT_TYPE_KEY;
    input.event.key.action = INPUT_ACTION_DOWN;
    input.event.key.keycode = 42;
    assert(send_all(data_pair[1], &input, sizeof(input)) == 0);

    struct InputEvent event;
    assert(poll_input_event(ctx, &event, 2000) == 1);
    assert(event.type == INPUT_TYPE_KEY);
    assert(event.key.keycode == 42);

    /* Buffer-ready: the eventfd wakes the producer's poll. */
    uint64_t one = 1;
    assert(write(buf_ready, &one, sizeof(one)) == (ssize_t)sizeof(one));
    assert(poll_buffer_ready(ctx, 2000) == 1);

    /* Producer -> consumer: one render-done byte on the fence channel. */
    assert(trigger_refresh(ctx) == 0);
    char byte = 0xFF;
    assert(recv(fence_pair[1], &byte, 1, 0) == 1);
    assert(byte == 0);

    /* Producer -> consumer: one fixed-size output event on the data channel. */
    struct OutputEvent out;
    memset(&out, 0, sizeof(out));
    out.type = OUTPUT_TYPE_SET_CONSUMER_VAR;
    out.set_consumer_var.var = CONSUMER_VAR_CAPTURE_MOUSE;
    out.set_consumer_var.value = 1;
    assert(push_output_event(ctx, &out) == 0);

    struct {
        struct data_msg hdr;
        struct OutputEvent event;
    } received;
    assert(recv_all(data_pair[1], &received, sizeof(received)) == 0);
    assert(received.hdr.type == DATA_MSG_OUTPUT_EVENT);
    assert(received.event.type == OUTPUT_TYPE_SET_CONSUMER_VAR);
    assert(received.event.set_consumer_var.var == CONSUMER_VAR_CAPTURE_MOUSE);
    assert(received.event.set_consumer_var.value == 1);

    disconnect(ctx);
    pthread_join(daemon_thread, NULL);

    close(g_daemon_conn);
    close(data_pair[1]);
    close(fence_pair[1]);
    close(audio_pair[1]);
    unlink(g_sock_path);
    rmdir(g_sock_dir);
    printf("session smoke: ok\n");
    return 0;
}
