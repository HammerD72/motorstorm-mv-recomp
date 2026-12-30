/* GCM_FLIP_LIMIT_RESERVE=<1 to 3>: finished frames wait for their turn.
 *
 * GCM_FLIP_LIMIT_FPS=N alone holds a frame that comes early, and nothing helps
 * a frame that comes late: the title starts its next frame only when the screen
 * gets this one, so one slow frame is one frame that stays too long. On a Steam
 * Deck a race needs 28 ms a frame on average and more than 33 ms for each
 * seventh, and each of them was visible at 30 frames a second.
 *
 * With the reserve the title may be ahead. When the refresh rate of the screen
 * is 1 to 4 times N, each frame is shown for that many refreshes, and up to so
 * many finished frames wait in the queue of the swap chain. The limit then holds
 * the title only while that queue is full. A slow frame uses up the reserve, and
 * the screen shows an even picture as long as the mean is below 1 / N s. The
 * price is the time that a frame waits: at most the reserve times 1 / N s more
 * between the pad and the screen.
 *
 * This file holds the parts without DXGI: which rates have a reserve, the
 * count of the turns that came without a new frame, and the signs of a screen
 * that runs at another rate than it reports. */
#ifndef RSX_FRAME_RESERVE_H
#define RSX_FRAME_RESERVE_H
#include <stdint.h>

#define RSX_RESERVE_MOST 3u       /* finished frames that may wait */
#define RSX_RESERVE_INTERVALS 4u  /* the longest sync interval of a DXGI present */

/* The value of the switch: 0 when it is not set or 0, 1 to 3, or -1. */
static inline int rsx_reserve_parse(const char* value)
{
    if (!value || !value[0] || (value[0] == '0' && !value[1])) return 0;
    if (value[1] || value[0] < '1' || value[0] > '0' + (int)RSX_RESERVE_MOST) return -1;
    return value[0] - '0';
}

/* The refreshes that show one frame at `fps` frames a second on a screen with
 * `refresh` Hz, or 0 when no whole number from 1 to 4 comes within 2 %.
 * Windows tells whole Hz: 59.94 Hz is 59 or 60. */
static inline unsigned rsx_reserve_interval(unsigned refresh, unsigned fps)
{
    const unsigned n = fps ? (refresh + fps / 2u) / fps : 0u;
    if (n < 1u || n > RSX_RESERVE_INTERVALS) return 0;
    const unsigned shown = n * fps, off = refresh > shown ? refresh - shown : shown - refresh;
    return off * 50u <= shown ? n : 0u;
}

/* The turns of the screen, from the times at which the frames went into the
 * queue: a frame is shown one period after the frame before it, or when it
 * comes, if that is later. Such a turn had no new frame. */
typedef struct {
    uint64_t turn_ns;     /* the turn of the last frame */
    uint64_t period_ns;
    uint64_t frames, late;
    unsigned doubts;      /* frames in a row that speak against the rate of the screen */
} rsx_reserve_turns;

#define RSX_RESERVE_LATE_NS 1000000ull       /* a refresh takes longer than this to miss */
#define RSX_RESERVE_PAUSE_NS 1000000000ull   /* a load or a menu, not a late frame */

/* Returns 1 for a late frame. */
static inline int rsx_reserve_frame(rsx_reserve_turns* t, uint64_t now_ns, uint64_t period_ns)
{
    const uint64_t turn = t->turn_ns + period_ns;
    const int first = !t->frames || t->period_ns != period_ns || now_ns > turn + RSX_RESERVE_PAUSE_NS;
    const int late = !first && now_ns > turn + RSX_RESERVE_LATE_NS;
    t->turn_ns = first || now_ns > turn ? now_ns : turn;
    t->period_ns = period_ns;
    t->frames++;
    t->late += (uint64_t)late;
    return late;
}

/* A compositor can report one refresh rate and show the frames at another. The
 * reserve would then run the title too fast or too slow, because the swap chain
 * sets the pace. Two signs, for the frame that rsx_reserve_frame has just counted:
 *   1: faster. Its turn is further away than the reserve and two more periods.
 *      The queue cannot hold so many frames, so the screen has taken some early.
 *  -1: slower. It `waited` for a place in the queue, and still its turn had passed.
 * One such frame can be chance. Returns 0 until RSX_RESERVE_DOUBTS come in a row. */
#define RSX_RESERVE_DOUBTS 30u
static inline int rsx_reserve_wrong_rate(rsx_reserve_turns* t, uint64_t now_ns, unsigned reserve, int waited, int late)
{
    const int faster = t->turn_ns > now_ns + (reserve + 2u) * t->period_ns;
    const int slower = waited && late;
    t->doubts = faster || slower ? t->doubts + 1u : 0u;
    return t->doubts < RSX_RESERVE_DOUBTS ? 0 : faster ? 1 : -1;
}
#endif
