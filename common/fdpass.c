#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for recvmsg()/SCM_RIGHTS */
#endif
#include "fdpass.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int fdpass_send(int sock, const void *data, size_t len,
                const int *fds, int fd_count, int flags)
{
    if (fd_count < 0 || fd_count > FDPASS_MAX_FDS || (fd_count && !fds) ||
        (len && !data) || (fd_count && !len)) {
        /* Ancillary data needs at least one payload byte to ride on. */
        errno = EINVAL;
        return -1;
    }

    const char *p = data;
    size_t sent = 0;
    int attach = fd_count > 0;
    while (sent < len || attach) {
        struct iovec iov = { .iov_base = (void *)(p + sent),
                             .iov_len = len - sent };
        char control[CMSG_SPACE(sizeof(int) * FDPASS_MAX_FDS)];
        struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1 };
        if (attach) {
            memset(control, 0, sizeof(control));
            msg.msg_control = control;
            msg.msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)fd_count);
            struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)fd_count);
            memcpy(CMSG_DATA(c), fds, sizeof(int) * (size_t)fd_count);
        }
        ssize_t n = sendmsg(sock, &msg, flags | MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1; /* includes EAGAIN under MSG_DONTWAIT */
        }
        attach = 0; /* ancillary data rides the first chunk only */
        if (n == 0) {
            errno = EIO; /* no progress possible; do not spin */
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

int fdpass_recv(int sock, void *data, size_t len,
                int *fds, int max_fds, int *fds_received)
{
    return fdpass_recv_flags(sock, data, len, fds, max_fds, fds_received, 0);
}

int fdpass_recv_flags(int sock, void *data, size_t len,
                      int *fds, int max_fds, int *fds_received, int flags)
{
    if (max_fds < 0 || max_fds > FDPASS_MAX_FDS || (max_fds && !fds)) {
        errno = EINVAL;
        return -1;
    }
    /* fds_received is a pure out-report and may be NULL for callers that
     * only read a header (e.g. frame_recv_hdr in try_exit_fallback). */
    int dummy;
    if (!fds_received)
        fds_received = &dummy;
    *fds_received = 0;

    struct iovec iov = { .iov_base = data, .iov_len = len };
    char control[CMSG_SPACE(sizeof(int) * FDPASS_MAX_FDS)];
    memset(control, 0, sizeof(control));
    struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1,
                          .msg_control = control,
                          .msg_controllen = sizeof(control) };

    ssize_t n = recvmsg(sock, &msg, MSG_CMSG_CLOEXEC | flags);
    if (n <= 0)
        return -1;

    int count = 0;
    int overflow = (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) != 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&msg); c;
         c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
            continue;
        size_t bytes = c->cmsg_len - CMSG_LEN(0);
        if (bytes % sizeof(int)) {
            overflow = 1;
            continue;
        }
        int *arrived = (int *)CMSG_DATA(c);
        for (size_t i = 0; i < bytes / sizeof(int); i++) {
            if (count < max_fds)
                fds[count++] = arrived[i];
            else {
                close(arrived[i]);
                overflow = 1;
            }
        }
    }

    if (overflow) {
        /* The stream can no longer be trusted: drop the fds we kept so
         * the caller cannot act on a partial set, and report a protocol
         * error instead of a silent truncation. */
        for (int i = 0; i < count; i++)
            close(fds[i]);
        *fds_received = 0;
        errno = EPROTO;
        return -1;
    }

    *fds_received = count;
    return (int)n;
}
