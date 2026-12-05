#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "anland_pacing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void pace_maybe_export(anland_pacing *p);

uint64_t anland_pacing_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void anland_pacing_reset(anland_pacing *p)
{
    if (p)
        memset(p, 0, sizeof(*p));
}

/* Exponential moving average (alpha = 1/64): recent behaviour dominates.
 * The old cumulative mean divided by the total sample count, so after a
 * long smooth history it barely moved when conditions changed — exactly
 * when the number matters. `count` now only seeds the first sample. */
static void pace_mean(uint64_t *mean, uint64_t sample, uint64_t count)
{
    if (!count)
        return;
    if (count == 1) {
        *mean = sample;
        return;
    }
    const int64_t diff = (int64_t)sample - (int64_t)*mean;
    *mean = (uint64_t)((int64_t)*mean + diff / 64);
}

/* Two-segment sliding window: the worst of the current segment and the
 * previous one approximates the worst of the last ~300 frames without a
 * ring buffer. */
#define PACE_WINDOW_SEGMENT 300

static void pace_window(uint64_t *prev, uint64_t *cur, uint64_t *seg_count,
                        uint64_t sample)
{
    if (sample > *cur)
        *cur = sample;
    if (++*seg_count >= PACE_WINDOW_SEGMENT) {
        *prev = *cur;
        *cur = 0;
        *seg_count = 0;
    }
}

static uint64_t pace_window_worst(uint64_t prev, uint64_t cur)
{
    return prev > cur ? prev : cur;
}

void anland_pacing_note_interval(anland_pacing *p, uint64_t refresh_mhz)
{
    if (!p || !refresh_mhz || refresh_mhz > 1000000000ull)
        return;
    p->refresh_interval_ns = 1000000000000ull / refresh_mhz;
}

void anland_pacing_note_submitted(anland_pacing *p)
{
    if (p)
        p->frames_submitted++;
}

void anland_pacing_note_flip(anland_pacing *p, uint64_t submitted_at_ns,
                             uint64_t flipped_at_ns)
{
    if (!p)
        return;
    p->frames_flipped++;
    if (!submitted_at_ns || flipped_at_ns < submitted_at_ns)
        return;
    const uint64_t duration = flipped_at_ns - submitted_at_ns;
    p->submit_to_flip_last_ns = duration;
    if (duration > p->submit_to_flip_worst_ns)
        p->submit_to_flip_worst_ns = duration;
    p->submit_to_flip_samples++;
    pace_mean(&p->submit_to_flip_mean_ns, duration, p->submit_to_flip_samples);
    pace_window(&p->submit_to_flip_worst_prev_ns, &p->submit_to_flip_worst_cur_ns,
                &p->submit_to_flip_seg_count, duration);
    pace_maybe_export(p);
}

void anland_pacing_note_ack(anland_pacing *p, uint64_t submitted_at_ns,
                            uint64_t flipped_at_ns, uint64_t acked_at_ns)
{
    if (!p)
        return;
    p->frames_acked++;
    if (flipped_at_ns && acked_at_ns >= flipped_at_ns) {
        const uint64_t duration = acked_at_ns - flipped_at_ns;
        p->flip_to_ack_last_ns = duration;
        if (duration > p->flip_to_ack_worst_ns)
            p->flip_to_ack_worst_ns = duration;
        p->flip_to_ack_samples++;
        pace_mean(&p->flip_to_ack_mean_ns, duration, p->flip_to_ack_samples);
        pace_window(&p->flip_to_ack_worst_prev_ns, &p->flip_to_ack_worst_cur_ns,
                    &p->flip_to_ack_seg_count, duration);
        if (p->refresh_interval_ns && duration > p->refresh_interval_ns)
            p->frames_over_interval++;
    }
    if (submitted_at_ns && acked_at_ns >= submitted_at_ns) {
        const uint64_t lifetime = acked_at_ns - submitted_at_ns;
        if (lifetime > p->frame_lifetime_worst_ns)
            p->frame_lifetime_worst_ns = lifetime;
    }
}

void anland_pacing_note_dropped(anland_pacing *p)
{
    if (p)
        p->frames_dropped++;
}

int anland_pacing_format(const anland_pacing *p, char *buf, size_t size)
{
    if (!p || !buf || !size)
        return -1;
    const int n = snprintf(buf, size,
        "pacing submitted=%llu flipped=%llu acked=%llu dropped=%llu "
        "over_interval=%llu submit_to_flip_mean_us=%llu submit_to_flip_worst_us=%llu "
        "submit_to_flip_samples=%llu flip_to_ack_mean_us=%llu flip_to_ack_worst_us=%llu "
        "flip_to_ack_samples=%llu lifetime_worst_us=%llu interval_us=%llu "
        "submit_to_flip_worst_window_us=%llu flip_to_ack_worst_window_us=%llu",
        (unsigned long long)p->frames_submitted,
        (unsigned long long)p->frames_flipped,
        (unsigned long long)p->frames_acked,
        (unsigned long long)p->frames_dropped,
        (unsigned long long)p->frames_over_interval,
        (unsigned long long)(p->submit_to_flip_mean_ns / 1000ull),
        (unsigned long long)(p->submit_to_flip_worst_ns / 1000ull),
        (unsigned long long)p->submit_to_flip_samples,
        (unsigned long long)(p->flip_to_ack_mean_ns / 1000ull),
        (unsigned long long)(p->flip_to_ack_worst_ns / 1000ull),
        (unsigned long long)p->flip_to_ack_samples,
        (unsigned long long)(p->frame_lifetime_worst_ns / 1000ull),
        (unsigned long long)(p->refresh_interval_ns / 1000ull),
        (unsigned long long)(pace_window_worst(p->submit_to_flip_worst_prev_ns,
                                              p->submit_to_flip_worst_cur_ns) / 1000ull),
        (unsigned long long)(pace_window_worst(p->flip_to_ack_worst_prev_ns,
                                              p->flip_to_ack_worst_cur_ns) / 1000ull));
    return n < 0 || (size_t)n >= size ? -1 : n;
}

/* Optional export, off by default: with ANLAND_PACING_EXPORT=<path>, one
 * formatted pacing line is appended every PACE_WINDOW_SEGMENT flipped
 * frames. The path is read once per process; a failed open disables
 * export. This is a debugging aid for on-device runs, not telemetry. */
static void pace_maybe_export(anland_pacing *p)
{
    static FILE *out;
    static int state; /* 0 = unchecked, 1 = on, -1 = off */
    if (state == 0) {
        const char *path = getenv("ANLAND_PACING_EXPORT");
        if (path && *path)
            out = fopen(path, "a");
        state = out ? 1 : -1;
    }
    if (state < 0 || p->frames_flipped % PACE_WINDOW_SEGMENT != 0)
        return;
    char buf[512];
    if (anland_pacing_format(p, buf, sizeof(buf)) > 0) {
        fprintf(out, "%s\n", buf);
        fflush(out);
    }
}
