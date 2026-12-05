#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../framing.h"
#include "../protocol.h"

int main(void)
{
    int sv[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);

    /* Payload frame without fds. */
    const char payload[] = "hello frame";
    assert(frame_send(sv[0], 42, payload, sizeof(payload), NULL, 0) == 0);
    struct frame_hdr hdr;
    int fds[4];
    int got = -1;
    assert(frame_recv_hdr(sv[1], &hdr, fds, 4, &got) == (int)sizeof(hdr));
    assert(hdr.type == 42 && hdr.size == sizeof(payload) && got == 0);
    char buf[64];
    assert(frame_recv_payload(sv[1], buf, hdr.size) == 0);
    assert(memcmp(buf, payload, sizeof(payload)) == 0);

    /* Zero-payload frame carrying fds on the header. */
    int pipefd[2];
    assert(pipe(pipefd) == 0);
    int send_fds[2] = { pipefd[0], pipefd[1] };
    assert(frame_send(sv[0], 7, NULL, 0, send_fds, 2) == 0);
    got = -1;
    assert(frame_recv_hdr(sv[1], &hdr, fds, 4, &got) == (int)sizeof(hdr));
    assert(hdr.type == 7 && hdr.size == 0 && got == 2);
    char c = 'x';
    assert(write(fds[1], &c, 1) == 1);
    char r = 0;
    assert(read(fds[0], &r, 1) == 1 && r == 'x');
    close(fds[0]);
    close(fds[1]);
    close(pipefd[0]);
    close(pipefd[1]);

    /* Payload and fds together (the BUFS_READY shape). */
    uint32_t numbers[3] = { 1, 2, 3 };
    assert(pipe(pipefd) == 0);
    assert(frame_send(sv[0], 9, numbers, sizeof(numbers), pipefd, 1) == 0);
    got = -1;
    assert(frame_recv_hdr(sv[1], &hdr, fds, 4, &got) == (int)sizeof(hdr));
    assert(hdr.type == 9 && hdr.size == sizeof(numbers) && got == 1);
    uint32_t back[3];
    assert(frame_recv_payload(sv[1], back, hdr.size) == 0);
    assert(memcmp(back, numbers, sizeof(numbers)) == 0);
    close(fds[0]);
    close(pipefd[0]);
    close(pipefd[1]);

    /* The wire shape is exactly the protocol header shape. */
    assert(sizeof(struct frame_hdr) == sizeof(struct ctrl_msg));
    assert(sizeof(struct frame_hdr) == sizeof(struct data_msg));

    close(sv[0]);
    close(sv[1]);
    return 0;
}
