#include "framing.h"

#include "fdpass.h"
#include "protocol.h"
#include "socket_utils.h"

#include <stddef.h>

/* The whole point of this module: the two protocol headers are one shape. */
_Static_assert(sizeof(struct frame_hdr) == sizeof(struct ctrl_msg),
               "frame_hdr must match ctrl_msg");
_Static_assert(sizeof(struct frame_hdr) == sizeof(struct data_msg),
               "frame_hdr must match data_msg");
_Static_assert(offsetof(struct frame_hdr, type) == offsetof(struct ctrl_msg, type) &&
               offsetof(struct frame_hdr, size) == offsetof(struct ctrl_msg, size),
               "frame_hdr field layout must match ctrl_msg");

int frame_send(int fd, uint32_t type, const void *payload, uint32_t size,
               const int *fds, int fd_count)
{
    struct frame_hdr hdr = { .type = type, .size = size };
    if (fd_count > 0) {
        if (fdpass_send(fd, &hdr, sizeof(hdr), fds, fd_count, 0) < 0)
            return -1;
    } else if (send_all(fd, &hdr, sizeof(hdr)) < 0) {
        return -1;
    }
    if (size && send_all(fd, payload, size) < 0)
        return -1;
    return 0;
}

int frame_recv_hdr(int fd, struct frame_hdr *hdr,
                   int *fds, int max_fds, int *fds_received)
{
    return fdpass_recv(fd, hdr, sizeof(*hdr), fds, max_fds, fds_received);
}

int frame_recv_payload(int fd, void *payload, uint32_t size)
{
    if (!size)
        return 0;
    return recv_all(fd, payload, size);
}
