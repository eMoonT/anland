#undef NDEBUG
#include <assert.h>
#include <string.h>

#include "../anland_pacing.h"

int main(void)
{
    anland_pacing p;
    anland_pacing_reset(&p);

    /* EMA: a long smooth history must not pin the mean. Feed 10000
     * samples of 1us, then 300 of 100us: the cumulative mean would sit
     * near 4us, the EMA must have tracked the new regime. */
    for (int i = 0; i < 10000; i++)
        anland_pacing_note_flip(&p, 1000, 2000); /* 1000 ns */
    assert(p.submit_to_flip_mean_ns == 1000);
    for (int i = 0; i < 300; i++)
        anland_pacing_note_flip(&p, 1000, 101000); /* 100000 ns */
    assert(p.submit_to_flip_mean_ns > 50000);

    /* Window worst: a spike is visible immediately, stays while it is
     * inside the two-segment window, and ages out after ~600 clean
     * samples while the all-time worst keeps it forever. */
    anland_pacing_reset(&p);
    anland_pacing_note_flip(&p, 1000, 6000); /* 5000 ns spike */
    char buf[512];
    assert(anland_pacing_format(&p, buf, sizeof(buf)) > 0);
    assert(strstr(buf, "submit_to_flip_worst_window_us=5") != NULL);
    for (int i = 0; i < 700; i++)
        anland_pacing_note_flip(&p, 1000, 1100);
    assert(anland_pacing_format(&p, buf, sizeof(buf)) > 0);
    assert(strstr(buf, "submit_to_flip_worst_window_us=0") != NULL);
    assert(p.submit_to_flip_worst_ns == 5000);

    /* Format keeps every legacy field and appends the window fields. */
    assert(strstr(buf, "pacing submitted=") != NULL);
    assert(strstr(buf, "submit_to_flip_mean_us=") != NULL);
    assert(strstr(buf, "flip_to_ack_worst_window_us=") != NULL);

    return 0;
}
