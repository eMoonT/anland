/*
 * fdpass_test — unit tests for common/fdpass.c, the project's single
 * SCM_RIGHTS implementation. Covers the cases the old socket_utils
 * version got wrong: the fd-count limit, truncation/overflow handling,
 * and argument validation, plus the plain round-trips every caller
 * relies on.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "fdpass.h"
#include "socket_utils.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>

static void pair(int sv[2])
{
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
}

static void fill_fds(int *fds, int count)
{
    for (int i = 0; i < count; i++) {
        fds[i] = eventfd(0, EFD_CLOEXEC);
        assert(fds[i] >= 0);
    }
}

static void close_fds(int *fds, int count)
{
    for (int i = 0; i < count; i++)
        close(fds[i]);
}

static void test_roundtrip_at_limit(void)
{
    int sv[2];
    pair(sv);
    int out[FDPASS_MAX_FDS], in[FDPASS_MAX_FDS];
    fill_fds(out, FDPASS_MAX_FDS);

    const char payload[] = "anland";
    assert(fdpass_send(sv[0], payload, sizeof(payload),
                       out, FDPASS_MAX_FDS, 0) == 0);

    char buf[16];
    int got = -1;
    assert(fdpass_recv(sv[1], buf, sizeof(payload),
                       in, FDPASS_MAX_FDS, &got) == (int)sizeof(payload));
    assert(got == FDPASS_MAX_FDS);
    assert(memcmp(buf, payload, sizeof(payload)) == 0);
    for (int i = 0; i < got; i++)
        assert(fcntl(in[i], F_GETFD) >= 0);

    close_fds(in, got);
    close_fds(out, FDPASS_MAX_FDS);
    close(sv[0]);
    close(sv[1]);
}

static void test_null_fds_received(void)
{
    /* Regression: a header-only reader may pass fds_received == NULL
     * (frame_recv_hdr in the consumer's try_exit_fallback does). Phase 3
     * routed that call through fdpass, whose EINVAL on NULL made
     * try_exit_fallback fail forever and stuck the consumer in fallback
     * mode (black screen). NULL must be accepted as "not interested". */
    int sv[2];
    pair(sv);
    const char payload[] = "hdr";
    assert(fdpass_send(sv[0], payload, sizeof(payload), NULL, 0, 0) == 0);

    char buf[16];
    assert(fdpass_recv(sv[1], buf, sizeof(payload), NULL, 0, NULL) ==
           (int)sizeof(payload));
    assert(memcmp(buf, payload, sizeof(payload)) == 0);
    close(sv[0]);
    close(sv[1]);
}

static void test_zero_fds(void)
{
    int sv[2];
    pair(sv);
    const char payload[] = "plain";
    assert(fdpass_send(sv[0], payload, sizeof(payload), NULL, 0, 0) == 0);

    char buf[16];
    int got = -1;
    assert(fdpass_recv(sv[1], buf, sizeof(payload), NULL, 0, &got) ==
           (int)sizeof(payload));
    assert(got == 0);
    close(sv[0]);
    close(sv[1]);
}

static void test_send_over_limit_rejected(void)
{
    int sv[2];
    pair(sv);
    int fds[FDPASS_MAX_FDS + 1];
    fill_fds(fds, FDPASS_MAX_FDS + 1);

    errno = 0;
    assert(fdpass_send(sv[0], "x", 1, fds, FDPASS_MAX_FDS + 1, 0) == -1);
    assert(errno == EINVAL);

    close_fds(fds, FDPASS_MAX_FDS + 1);
    close(sv[0]);
    close(sv[1]);
}

static void test_recv_over_limit_is_protocol_error(void)
{
    int sv[2];
    pair(sv);
    int out[8];
    fill_fds(out, 8);
    assert(fdpass_send(sv[0], "x", 1, out, 8, 0) == 0);

    /* Receiver accepts only 4: the excess must surface as EPROTO with
     * nothing kept, never as a silent truncation. */
    int in[4];
    int got = -1;
    errno = 0;
    assert(fdpass_recv(sv[1], (char[1]){0}, 1, in, 4, &got) == -1);
    assert(errno == EPROTO);
    assert(got == 0);

    close_fds(out, 8);
    close(sv[0]);
    close(sv[1]);
}

static void test_sequential_messages_do_not_mix(void)
{
    int sv[2];
    pair(sv);
    int first[2], second[3];
    fill_fds(first, 2);
    fill_fds(second, 3);
    assert(fdpass_send(sv[0], "a", 1, first, 2, 0) == 0);
    assert(fdpass_send(sv[0], "b", 1, second, 3, 0) == 0);

    int in[FDPASS_MAX_FDS];
    int got = 0;
    char b = 0;
    assert(fdpass_recv(sv[1], &b, 1, in, FDPASS_MAX_FDS, &got) == 1);
    assert(b == 'a' && got == 2);
    close_fds(in, got);
    assert(fdpass_recv(sv[1], &b, 1, in, FDPASS_MAX_FDS, &got) == 1);
    assert(b == 'b' && got == 3);
    close_fds(in, got);

    close_fds(first, 2);
    close_fds(second, 3);
    close(sv[0]);
    close(sv[1]);
}

static void test_socket_utils_wrappers_still_work(void)
{
    int sv[2];
    pair(sv);
    int out[5], in[5];
    fill_fds(out, 5);
    struct { uint32_t type, size; } hdr = { 9, 0 };
    assert(send_fds(sv[0], &hdr, sizeof(hdr), out, 5) == 0);

    int got = 0;
    assert(recv_fds(sv[1], &hdr, sizeof(hdr), in, 5, &got) ==
           (int)sizeof(hdr));
    assert(got == 5 && hdr.type == 9);

    close_fds(in, got);
    close_fds(out, 5);
    close(sv[0]);
    close(sv[1]);
}

static void test_recv_flags_dontwait(void)
{
    int sv[2];
    pair(sv);
    char b;
    int got = -1;
    errno = 0;
    assert(fdpass_recv_flags(sv[1], &b, 1, NULL, 0, &got,
                             MSG_DONTWAIT) == -1);
    assert(errno == EAGAIN);
    assert(got == 0);
    close(sv[0]);
    close(sv[1]);
}

int main(void)
{
    test_roundtrip_at_limit();
    test_zero_fds();
    test_null_fds_received();
    test_send_over_limit_rejected();
    test_recv_over_limit_is_protocol_error();
    test_sequential_messages_do_not_mix();
    test_socket_utils_wrappers_still_work();
    test_recv_flags_dontwait();
    return 0;
}
