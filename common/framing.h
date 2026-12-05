#ifndef DISPLAY_FRAMING_H
#define DISPLAY_FRAMING_H

#include <stddef.h>
#include <stdint.h>

/*
 * framing — the one frame shape every Anland channel uses: an 8-byte
 * header {type, size} followed by `size` payload bytes, with any fds
 * riding on the header message. protocol.h spells the header twice
 * (ctrl_msg for the daemon channel, data_msg for the session channel);
 * they are byte-identical, and this header is the shared implementation
 * of that shape. The wire format does not change: struct frame_hdr is
 * layout-checked against both protocol structs at compile time.
 *
 * Only the straightforward blocking paths live here. Staged,
 * non-blocking readers (the producer's handshake and input state
 * machines) keep their own loops over fdpass; turning them into
 * blocking frame reads would change their contracts.
 */

struct frame_hdr {
    uint32_t type;
    uint32_t size;
};

/* Send one frame: header (with fds attached when fd_count > 0), then
 * the payload. Two writes on a stream socket are fine — every reader
 * frames by the header's size, never by message boundaries. Returns 0
 * when the whole frame was written, -1 otherwise. */
int frame_send(int fd, uint32_t type, const void *payload, uint32_t size,
               const int *fds, int fd_count);

/* Receive one frame header (plus any attached fds, via fdpass rules:
 * truncation or excess fds is EPROTO). Returns the header size on
 * success, -1 on error/EOF. */
int frame_recv_hdr(int fd, struct frame_hdr *hdr,
                   int *fds, int max_fds, int *fds_received);

/* Receive exactly `size` payload bytes (the size from a header read by
 * frame_recv_hdr). size 0 is a no-op success. Returns 0/-1. */
int frame_recv_payload(int fd, void *payload, uint32_t size);

#endif
