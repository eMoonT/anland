#ifndef DISPLAY_FDPASS_H
#define DISPLAY_FDPASS_H

#include <stddef.h>

/*
 * fdpass — the single SCM_RIGHTS send/receive implementation for the
 * whole project (daemon, consumer, producer, JNI helpers).
 *
 * It exists because fd passing is the protocol's lifeline and the naive
 * version fails silently: a control buffer sized from a runtime count
 * (VLA), no MSG_CTRUNC check (the kernel closes overflow fds and the
 * caller never learns), and single-shot sends that report partial
 * writes as success. The semantics here are the ones the producer's
 * handshake reader already proved out:
 *
 *   - at most FDPASS_MAX_FDS fds per message, fixed-size control buffer;
 *   - truncation (MSG_CTRUNC/MSG_TRUNC) or more fds than the caller
 *     accepts is a protocol error: every fd that did arrive is closed,
 *     errno is EPROTO and the call returns -1, so the caller tears the
 *     session down instead of continuing with a desynchronised stream;
 *   - sends write the full payload: ancillary data rides the first
 *     chunk, short writes continue with plain send(); with MSG_DONTWAIT
 *     an EAGAIN mid-message returns -1 (fds may already be delivered —
 *     the frame is broken either way and the caller must drop the
 *     session, which is what every current caller does).
 */

#define FDPASS_MAX_FDS 64

/* Send len bytes of data with fd_count fds attached (0..FDPASS_MAX_FDS,
 * fds may be NULL when fd_count is 0). flags are passed to sendmsg/send
 * (e.g. MSG_DONTWAIT); MSG_NOSIGNAL is always added. Returns 0 when the
 * whole payload was written, -1 otherwise (errno set). */
int fdpass_send(int sock, const void *data, size_t len,
                const int *fds, int fd_count, int flags);

/* Receive one message of up to len bytes plus its ancillary fds.
 * Stores at most max_fds fds (0..FDPASS_MAX_FDS) into fds[] and their
 * count into *fds_received. Returns the number of payload bytes read,
 * or -1 on error / EOF / truncation (errno set; EPROTO on truncation
 * or excess fds). */
int fdpass_recv(int sock, void *data, size_t len,
                int *fds, int max_fds, int *fds_received);

/* fdpass_recv with additional recvmsg flags (e.g. MSG_DONTWAIT for the
 * staged, non-blocking readers). MSG_CMSG_CLOEXEC is always added. */
int fdpass_recv_flags(int sock, void *data, size_t len,
                      int *fds, int max_fds, int *fds_received, int flags);

#endif
