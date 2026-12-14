/* SPDX-License-Identifier: MIT
 * Regression test for finding F2 (docs/PROOFS.md, P4; reproducer tools/repro/handback_slow_gesture.c,
 * `make repro-handback-slow`). The reproducer turned into a test of the FIXED behaviour.
 *
 * F2: during an intervention, any wheel motion >= 60 mrad/s starts a gesture timer, and the timer kept
 * running while the wheel was held still. A later slow (60-120 mrad/s) gesture the other way stayed
 * inside the 120 mrad/s reversal band, so it was absorbed into the stale gesture: its deflection was
 * measured from the old anchor with the old sign and the handback never came.
 * Fix (core/mw_core.c, purposeful_step()): motion >= 60 mrad/s against a gesture that has made no
 * progress (the wheel at or behind its start) starts a new gesture that way.
 *
 * Harness: the core alone, open loop, tick += 1 ms. No driver input until 6000 ms (Q1, Q2 fail, RMF at
 * 5000 ms, FALLBACK). From 6000 ms the driver input is valid; the scripted wheel starts at 6000 ms.
 *   1  the reproducer's four cases (A-D)
 *   2  slow gestures after twitches: twitch rate x duration x hold x gesture rate x side, each compared
 *      with the same gesture from rest
 *   3  must never hand back: tremor / oscillation (amplitude x frequency), fast large oscillation,
 *      jerks, single and double twitches
 *   4  unchanged: a held step >= 60 mrad still counts (Phase 4 note), and a gesture with tremor on top
 * The wheel is scripted in double precision (test code); the core sees integer mrad and mrad/s.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "mw_core.h"

static int g_checks, g_fail;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fail++; \
    printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define PI       3.14159265358979323846
#define T_INPUT  6000u      /* valid driver input from here; RMF started at 5000 */
#define T_END    14000u

static mw_core_state_t st;
static mw_core_in_t in;

/* A wheel script: position (mrad) and rate (mrad/s) at ms u after T_INPUT. */
typedef struct script {
    int    kind;
    double a, b, c, d, e, f;
} script_t;

enum { S_REST, S_TWITCH_GESTURE, S_SINE, S_JERKS, S_TWITCHES, S_STEP, S_GESTURE_TREMOR, S_CREEP_GESTURE };

static void wheel(const script_t *s, double u, double *hw, double *rate)
{
    *hw = 0.0;
    *rate = 0.0;
    switch (s->kind) {
    case S_TWITCH_GESTURE: {
        /* a: twitch rate, b: twitch ms, c: twitch at u, d: gesture start u, e: gesture rate (signed),
         * f: 1 = a rate-only blip that does not move the wheel (the reproducer's twitch) */
        const double tw_end = s->c + s->b;
        const double held = (s->f != 0.0) ? 0.0 : s->a * s->b / 1000.0;
        if (u >= s->c && u < tw_end) {
            *hw = (s->f != 0.0) ? 0.0 : s->a * (u - s->c) / 1000.0;
            *rate = s->a;
        } else if (u >= tw_end) {
            *hw = held;
        }
        if (s->d >= 0.0 && u >= s->d) {
            *hw += s->e * (u - s->d) / 1000.0;
            *rate = s->e;
        }
        break;
    }
    case S_SINE:            /* a: amplitude mrad, b: Hz, c: centre */
        *hw = s->c + s->a * sin(2.0 * PI * s->b * u / 1000.0);
        *rate = 2.0 * PI * s->b * s->a * cos(2.0 * PI * s->b * u / 1000.0);
        break;
    case S_JERKS: {         /* a: jerk mrad, b: period ms, c: jerk hold ms, d: tremor mrad, e: tremor Hz */
        const double ph = fmod(u, s->b);
        *hw = (ph < s->c) ? s->a : 0.0;
        *rate = (ph < 1.0) ? s->a * 1000.0 : ((ph >= s->c && ph < s->c + 1.0) ? -s->a * 1000.0 : 0.0);
        *hw += s->d * sin(2.0 * PI * s->e * u / 1000.0);
        *rate += 2.0 * PI * s->e * s->d * cos(2.0 * PI * s->e * u / 1000.0);
        break;
    }
    case S_TWITCHES: {      /* a: twitch rate (signed), b: ms, c: first at, d: second at (-1 none) */
        const double held = s->a * s->b / 1000.0;
        if (u >= s->c && u < s->c + s->b) {
            *hw = s->a * (u - s->c) / 1000.0;
            *rate = s->a;
        } else if (u >= s->c + s->b) {
            *hw = held;
        }
        if (s->d >= 0.0 && u >= s->d) {
            if (u < s->d + s->b) {
                *hw = held - s->a * (u - s->d) / 1000.0;
                *rate = -s->a;
            } else {
                *hw = 0.0;
            }
        }
        break;
    }
    case S_STEP:            /* a: step mrad, b: step rate, c: at */
        if (u >= s->c) {
            const double m = s->b * (u - s->c) / 1000.0;
            *hw = (m < s->a) ? m : s->a;
            *rate = (m < s->a) ? s->b : 0.0;
        }
        break;
    case S_GESTURE_TREMOR:  /* a: gesture rate, b: tremor mrad, c: tremor Hz, d: start, e: stop at mrad */
        if (u >= s->d) {
            const double m = s->a * (u - s->d) / 1000.0;
            *hw = (fabs(m) < s->e) ? m : copysign(s->e, m);
            *rate = (fabs(m) < s->e) ? s->a : 0.0;
        }
        *hw += s->b * sin(2.0 * PI * s->c * u / 1000.0);
        *rate += 2.0 * PI * s->c * s->b * cos(2.0 * PI * s->c * u / 1000.0);
        break;
    case S_CREEP_GESTURE: { /* +80 mrad/s rate-only blip at 500; a: creep rate, b: creep to mrad, c: creep
                             * start, d: move start, e: move rate, f: move to mrad (relative to b) */
        const double cm = s->a * (u - s->c) / 1000.0;
        *rate = (u >= 500.0 && u < 501.0) ? 80.0 : 0.0;
        if (u >= s->c) {
            *hw = (fabs(cm) < fabs(s->b)) ? cm : s->b;
            *rate = (fabs(cm) < fabs(s->b)) ? s->a : *rate;
        }
        if (u >= s->d) {
            const double m = s->e * (u - s->d) / 1000.0;
            *hw = s->b + ((fabs(m) < fabs(s->f)) ? m : s->f);
            *rate = (fabs(m) < fabs(s->f)) ? s->e : 0.0;
        }
        break;
    }
    default:
        break;
    }
}

static void plant(uint32_t tick)
{
    memset(&in, 0, sizeof in);
    in.tick = tick;
    in.ego.s_mm = (int64_t)tick * 25;
    in.ego.d_mm = 3500;
    in.ego.speed_mm_s = 25000;
    in.road.lane_width_mm = 3500;
    in.road.shoulder_width_mm = 3000;
    in.road.n_lanes = 2;
    in.road.shoulder_ok_mm = 500000;
    in.driver_age_ms = MW_AGE_NONE;
    in.rescue_age_ms = MW_AGE_NONE;
}

static void driver(int32_t hw, int32_t rate)
{
    in.driver.hdr.type = (uint16_t)MW_MSG_DRIVER_PROP;
    in.driver.hdr.version = (uint16_t)MW_WIRE_VERSION;
    in.driver.hand_wheel_mrad = hw;
    in.driver.hand_wheel_rate_mrad_s = rate;
    in.driver.mind_score_pm = 900;
    in.driver.flags = MW_DRV_F_INPUT_VALID | MW_DRV_F_SCORE_VALID | MW_DRV_F_SRC_PHONE;
    in.driver_age_ms = 0u;
    in.driver_alive = 1u;
}

/* Runs one script; returns the ms after T_INPUT of the handback, or -1. *rmf_ok: RMF at 5000 and
 * authority never DRIVER before the handback. */
static int run(const script_t *s, int *rmf_ok)
{
    mw_core_out_t out;
    int hb = -1;
    *rmf_ok = 1;
    mw_core_init(&st, 1u);
    for (uint32_t t = 0u; t <= T_END && hb < 0; t++) {
        plant(t);
        if (t >= T_INPUT) {
            double hw, rate;
            wheel(s, (double)(t - T_INPUT), &hw, &rate);
            /* position truncated like the reproducer; the rate kept inside the validator's range, so a
             * jerk reaches the core as a valid proposal with a jerk rate, not as lost input */
            rate = (rate > MW_HW_RATE_MAX_MRAD_S) ? MW_HW_RATE_MAX_MRAD_S
                 : ((rate < -MW_HW_RATE_MAX_MRAD_S) ? -MW_HW_RATE_MAX_MRAD_S : rate);
            driver((int32_t)hw, (int32_t)lround(rate));
        }
        mw_core_step(&in, &st, &out);
        if (t == 5000u) {
            *rmf_ok &= ((out.events & MW_EV_RMF_START) != 0u) ? 1 : 0;
        }
        if (out.authority == MW_AUTH_DRIVER && t > 5000u) {
            *rmf_ok &= (t >= T_INPUT && (out.events & MW_EV_HANDBACK) != 0u) ? 1 : 0;
            hb = (int)(t - T_INPUT);
        }
    }
    return hb;
}

/* ---- 1: the reproducer's cases ---- */
static void part1(void)
{
    int ok;
    /* as the reproducer: a 1 ms +80 mrad/s rate blip at u = 500 (the wheel does not move), the gesture at
     * u = 1500 (= 7500 ms), hw = R * t / 1000 truncated */
    const script_t a = { S_TWITCH_GESTURE, 0.0, 0.0, 500.0, 1500.0, -100.0, 1.0 };
    const script_t b = { S_TWITCH_GESTURE, 80.0, 1.0, 500.0, 1500.0, -100.0, 1.0 };
    const script_t c = { S_TWITCH_GESTURE, 80.0, 1.0, 500.0, 1500.0, -200.0, 1.0 };
    const script_t d = { S_TWITCH_GESTURE, 80.0, 1.0, 500.0, 1500.0, 100.0, 1.0 };
    const int ha = run(&a, &ok) - 1500;
    const int hb = run(&b, &ok) - 1500;
    const int hc = run(&c, &ok) - 1500;
    const int hd = run(&d, &ok) - 1500;
    printf("  1 reproducer cases: A %d, B %d, C %d, D %d ms after the gesture started\n", ha, hb, hc, hd);
    CHECK(ok, "the harness reaches RMF at 5000 ms");
    CHECK(ha >= 0 && hb >= 0 && hc >= 0 && hd >= 0, "A-D all hand back");
    CHECK(hb == ha, "F2: B (twitch, then the slow gesture the other way) hands back when A does (%d vs %d ms)", hb, ha);
    CHECK(ha == 600 && hc == 300 && hd == 600, "A 600, C 300, D 600 ms, as on the unfixed core");
}

/* ---- 2: slow gestures after twitches, against the same gesture from rest ---- */
static void part2(void)
{
    static const double tw_rate[] = { 60.0, 80.0, 119.0, 300.0, 1000.0 };
    static const double tw_ms[] = { 1.0, 5.0, 20.0 };
    static const double hold[] = { 300.0, 1000.0, 3000.0 };
    static const double g_rate[] = { 60.0, 61.0, 80.0, 100.0, 119.0, 120.0, 121.0, 200.0 };
    int n = 0, handed = 0, worst_excess = 0, ok_all = 1;
    for (size_t gi = 0; gi < sizeof g_rate / sizeof g_rate[0]; gi++) {
        for (int side = -1; side <= 1; side += 2) {
            const double gr = side * g_rate[gi];
            const double g0 = 500.0 + 20.0 + 3000.0;            /* the latest twitch end + the longest hold */
            const script_t rest = { S_TWITCH_GESTURE, 0.0, 0.0, 500.0, g0, gr, 0.0 };
            int ok;
            const int base = run(&rest, &ok) - (int)g0;
            CHECK(ok && base >= 0, "from rest, %+.0f mrad/s hands back (%d ms)", gr, base);
            for (size_t ti = 0; ti < sizeof tw_rate / sizeof tw_rate[0]; ti++) {
                for (size_t di = 0; di < sizeof tw_ms / sizeof tw_ms[0]; di++) {
                    for (size_t hi = 0; hi < sizeof hold / sizeof hold[0]; hi++) {
                        /* the twitch goes the OTHER way, then the wheel is held, then the gesture */
                        const double t_tw = g0 - hold[hi] - tw_ms[di];
                        const script_t s = { S_TWITCH_GESTURE, -side * tw_rate[ti], tw_ms[di], t_tw, g0, gr, 0.0 };
                        const double moved = tw_rate[ti] * tw_ms[di] / 1000.0;   /* mrad the twitch moved */
                        const int h = run(&s, &ok) - (int)g0;
                        /* the gesture first has to bring the wheel back to the twitch's start */
                        const int allow = (int)ceil((floor(moved + 0.5) + 1.0) * 1000.0 / g_rate[gi]) + 2;
                        n++;
                        handed += (h >= 0) ? 1 : 0;
                        ok_all &= ok;
                        if (h < 0 || h > base + allow) {
                            CHECK(0, "twitch %+.0f mrad/s x %.0f ms, hold %.0f ms, gesture %+.0f mrad/s: handback %d ms "
                                  "(from rest %d, allowed + %d)", -side * tw_rate[ti], tw_ms[di], hold[hi], gr, h, base, allow);
                        }
                        worst_excess = (h - base > worst_excess) ? h - base : worst_excess;
                    }
                }
            }
        }
    }
    printf("  2 slow gestures after a twitch the other way: %d/%d hand back; the worst is %d ms later than from rest\n",
           handed, n, worst_excess);
    CHECK(ok_all, "authority never returned to DRIVER without a handback");
    CHECK(handed == n, "every gesture after a twitch hands back (%d/%d)", handed, n);
}

/* ---- 3: never hands back ---- */
static int never(const script_t *s, const char *what, int *count)
{
    int ok;
    const int h = run(s, &ok);
    (*count)++;
    if (h >= 0 || !ok) {
        CHECK(0, "%s handed back at %d ms", what, h);
        return 0;
    }
    return 1;
}

static void part3(void)
{
    static const double amp_small[] = { 2.0, 5.0, 10.0, 20.0, 29.0 };
    static const double hz_any[] = { 0.25, 0.5, 1.0, 2.0, 4.0, 6.0, 9.0, 12.0 };
    static const double amp_large[] = { 40.0, 80.0, 150.0 };
    static const double hz_fast[] = { 2.0, 3.0, 6.0, 9.0, 12.0 };
    static const double tw_rate[] = { 60.0, 80.0, 119.0, 120.0, 500.0, 3000.0, 6000.0 };
    static const double tw_ms[] = { 1.0, 5.0, 9.0 };
    char what[128];
    int n = 0, good = 0;
    for (size_t ai = 0; ai < sizeof amp_small / sizeof amp_small[0]; ai++) {
        for (size_t fi = 0; fi < sizeof hz_any / sizeof hz_any[0]; fi++) {
            const script_t s = { S_SINE, amp_small[ai], hz_any[fi], 0.0, 0.0, 0.0, 0.0 };
            snprintf(what, sizeof what, "tremor +-%.0f mrad at %.2f Hz", amp_small[ai], hz_any[fi]);
            good += never(&s, what, &n);
        }
    }
    for (size_t ai = 0; ai < sizeof amp_large / sizeof amp_large[0]; ai++) {
        for (size_t fi = 0; fi < sizeof hz_fast / sizeof hz_fast[0]; fi++) {
            const script_t s = { S_SINE, amp_large[ai], hz_fast[fi], 0.0, 0.0, 0.0, 0.0 };
            snprintf(what, sizeof what, "oscillation +-%.0f mrad at %.0f Hz", amp_large[ai], hz_fast[fi]);
            good += never(&s, what, &n);
        }
    }
    {
        const script_t j1 = { S_JERKS, 150.0, 700.0, 30.0, 0.0, 0.0, 0.0 };
        const script_t j2 = { S_JERKS, 150.0, 700.0, 30.0, 80.0, 9.0, 0.0 };
        const script_t j3 = { S_JERKS, -400.0, 450.0, 200.0, 5.0, 2.0, 0.0 };
        good += never(&j1, "150 mrad jerks every 700 ms", &n);
        good += never(&j2, "150 mrad jerks + 9 Hz +-80 mrad tremor", &n);
        good += never(&j3, "400 mrad jerks held 200 ms + 2 Hz +-5 mrad tremor", &n);
    }
    for (size_t ti = 0; ti < sizeof tw_rate / sizeof tw_rate[0]; ti++) {
        for (size_t di = 0; di < sizeof tw_ms / sizeof tw_ms[0]; di++) {
            for (int side = -1; side <= 1; side += 2) {
                const script_t one = { S_TWITCHES, side * tw_rate[ti], tw_ms[di], 500.0, -1.0, 0.0, 0.0 };
                const script_t two = { S_TWITCHES, side * tw_rate[ti], tw_ms[di], 500.0, 1500.0, 0.0, 0.0 };
                snprintf(what, sizeof what, "single twitch %+.0f mrad/s x %.0f ms", side * tw_rate[ti], tw_ms[di]);
                good += never(&one, what, &n);
                snprintf(what, sizeof what, "twitch %+.0f mrad/s x %.0f ms and back 1 s later", side * tw_rate[ti], tw_ms[di]);
                good += never(&two, what, &n);
            }
        }
    }
    printf("  3 never hand back (8 s each, in RMF): %d/%d (tremor/oscillation < 60 mrad peak to peak at 0.25-12 Hz, "
           "+-40..150 mrad at 2-12 Hz, jerks, single and double twitches)\n", good, n);
    CHECK(good == n, "tremor, oscillation, jerks and twitches never hand back (%d/%d)", good, n);
}

/* ---- 4: unchanged behaviour ---- */
static void part4(void)
{
    int ok;
    const script_t step = { S_STEP, 100.0, 1000.0, 500.0, 0.0, 0.0, 0.0 };
    const script_t g_plain = { S_GESTURE_TREMOR, 100.0, 0.0, 9.0, 500.0, 300.0, 0.0 };
    const script_t g_trem = { S_GESTURE_TREMOR, 100.0, 3.0, 9.0, 500.0, 300.0, 0.0 };
    const int hs = run(&step, &ok) - 500;
    const int hp = run(&g_plain, &ok) - 500;
    const int ht = run(&g_trem, &ok) - 500;
    printf("  4 a 100 mrad step at 1000 mrad/s, held: handback %d ms after it began; a 100 mrad/s gesture %d ms, "
           "with 9 Hz +-3 mrad tremor on top %d ms\n", hs, hp, ht);
    CHECK(hs == (int)MW_HANDBACK_HOLD_MS - 1, "a held step >= 60 mrad still counts: handback on the gesture's 300th "
          "tick, index 299 (P4b; Phase 4 note; got %d)", hs);
    CHECK(hp == 600, "a 100 mrad/s gesture from rest: 600 ms (got %d)", hp);
    CHECK(ht >= 0 && ht <= hp + 150, "the same gesture with tremor on top still hands back, at most one tremor "
          "period + 40 ms later (%d vs %d ms)", ht, hp);

    /* Residuals the fix leaves as they were (pinned so the docs and the code agree):
     * R2: after a twitch, the wheel creeps back BELOW 60 mrad/s (no restart, P4f needs >= 60) to -100 mrad,
     *     behind the twitch's anchor; a +100 mrad/s move continues the old gesture and must first undo the
     *     creep: 1600 ms instead of 600 ms, and it needs >= 160 mrad of travel.
     * R3: the gesture timer counts held ticks (Phase 4 note): after a twitch and a 1 s hold, a +1000 mrad/s
     *     move in the twitch's direction hands back as soon as it is 60 mrad out (60 ms). H4 still holds: the
     *     input had been valid and jerk-free for >= 300 ms. */
    {
        const script_t r2 = { S_CREEP_GESTURE, -30.0, -100.0, 1000.0, 5000.0, 100.0, 300.0 };
        const script_t r3 = { S_CREEP_GESTURE, 0.0, 0.0, 1000.0, 1500.0, 1000.0, 100.0 };
        const int h2 = run(&r2, &ok) - 5000;
        const int h3 = run(&r3, &ok) - 1500;
        printf("  4 residuals, unchanged by the fix: R2 creep back below 60 mrad/s, then +100 mrad/s: %d ms; "
               "R3 stale same-direction timer, then +1000 mrad/s: %d ms\n", h2, h3);
        CHECK(h2 == 1600, "R2 (residual): the move first undoes the 100 mrad creep (%d ms, from rest 600)", h2);
        CHECK(h3 == 60 && ok, "R3 (residual): a stale same-direction timer, handback at 60 mrad out (%d ms)", h3);
    }
}

int main(void)
{
    part1();
    part2();
    part3();
    part4();
    printf("f2 handback tests: %d checks, %d failed\n", g_checks, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
