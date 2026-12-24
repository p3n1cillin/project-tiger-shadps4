// SPDX-FileCopyrightText: Copyright 2026 d1reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later
// The engine clock across live frame-rate changes (56578, #1744). The game's elapsed time is ticks
// x the current tick length, so a rate change rescales the past: time of day moves and running
// timers jump. Segments keep what each stretch of ticks really lasted. The same file is in
// project-tiger-source (native/src/d1clock.h) and in the shadPS4 fork (src/core/d1_clock.h), with
// the same site list: keep the two equal.
//
// The game's clock struct: +0x08 tick length (f32 s), +0x0C tick count (s32).
#pragma once
#include <stdint.h>

#define D1_CLOCK_SEGS 64
#define D1_CLOCK_KEEP 16             // the newest changes are never joined
#define D1_CLOCK_MUL 0x5916E0u       // f32 ticks x tick length
#define D1_CLOCK_MUL_THUNK 0x241190u // jmp 0x5916E0, what another part of the game calls
#define D1_CLOCK_ROUND 0x591C20u     // s32 ticks -> whole seconds
#define D1_CLOCK_ROUND_SITE 0x585ECDu

// Every call (or tail jump) to D1_CLOCK_MUL or its thunk whose ticks end now: now - a stored tick,
// the tick count itself, or a counter the game adds to as ticks pass. Left out: durations from
// data, time remaining to a stored tick, differences of two stored ticks and phases (ticks modulo a
// period).
static const uint32_t k_d1clock_since[] = {
    0x14986C, 0x14A1E2, 0x156F16, 0x156F92, 0x159514, 0x1595D4, 0x159694, 0x159754, 0x15B9EE,
    0x15BEDD, 0x15BFAD, 0x15C07D, 0x15DB9F, 0x15E72B, 0x15E820, 0x19AD26, 0x1A06AB, 0x1A37A5,
    0x1A3FA0, 0x1B1F08, 0x1B40B6, 0x3B39E8, 0x3BD664, 0x3BE025, 0x3D0BBC, 0x3D0BEA, 0x3D1F4C,
    0x3EC493, 0x3EC5E5, 0x3EC8CC, 0x3FFD39, 0x40B883, 0x42692D, 0x42698F, 0x4269F1, 0x447CD7,
    0x454A99, 0x45F05A, 0x45FFC3, 0x4CAD4B, 0x4CB040, 0x4CB42F, 0x4F82DC, 0x50DAEC, 0x50DBCA,
    0x5BE1B3, 0x5BE1D7, 0x5BE490, 0x5BE4B8, 0x5FADB3, 0x6013B5, 0x609B89, 0x612635, 0x6142D7,
    0x61FEE3, 0x6289F4, 0x628A66, 0x628B0E, 0x628F32, 0x628FA4, 0x6317D2, 0x631A0E, 0x6499DD,
    0x663929, 0x66D0E8, 0x66D628, 0x6B9E7D, 0x710E18, 0x72B521, 0x73E1FA, 0x741700, 0x741EEA,
    0x7CE961, 0x9165C6, 0xBA8899, 0xBBC5E9, 0xBBC64B,
};
// The same, where the game reads the tick length and multiplies in line. The detour goes on the
// instruction before the multiply: xmm0 holds the ticks there.
static const struct {
    uint32_t va, len;
    uint8_t code[8];
} k_d1clock_inline[] = {
    {0x434C88, 8, {0xC5, 0xFA, 0x10, 0x8D, 0x00, 0xFF, 0xFF, 0xFF}}, // vmovss xmm1, [rbp-0x100]
    {0x46CDD4, 5, {0xC5, 0xFA, 0x10, 0x4D, 0xCC}},                   // vmovss xmm1, [rbp-0x34]
};

typedef struct {
    int32_t tick;
    double sec, period; // from tick on: sec + (t - tick) x period
} D1ClockSeg;

typedef struct {
    uint32_t seq; // odd while a writer is inside; the caller serializes writers
    uint32_t n;   // 0: no rate change since the clock started, so every value is the game's own
    D1ClockSeg seg[D1_CLOCK_SEGS];
} D1Clock;

// ---- writers. The game's own clock fields change inside the same begin/end. ----
static inline void d1clock_write_begin(D1Clock* c) {
    __atomic_store_n(&c->seq, c->seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}
static inline void d1clock_write_end(D1Clock* c) {
    __atomic_store_n(&c->seq, c->seq + 1, __ATOMIC_RELEASE);
}

// The game reset the clock or set its tick (a new world, the network's time): its values again.
static inline void d1clock_restart(D1Clock* c) {
    c->n = 0;
}

// Full (a guard can move the rate four times a second for hours): the two neighbours whose join
// bends time least become one, at their average rate. The join's ends keep their time, so the time
// of day stays exact; a timer started inside a joined stretch is off by the bend (about a second
// after three hours of a guard moving between 46 and 53, see clock_test; more between very
// different rates).
static inline void d1clock_merge(D1Clock* c) {
    uint32_t best = 0;
    double least = -1;
    for (uint32_t i = 0; i + D1_CLOCK_KEEP < c->n; i++) {
        const D1ClockSeg* s = &c->seg[i];
        double span = (double)s[2].tick - s[0].tick;
        double bend =
            s[0].sec + ((double)s[1].tick - s[0].tick) * (s[2].sec - s[0].sec) / span - s[1].sec;
        if (bend < 0)
            bend = -bend;
        if (least < 0 || bend < least)
            least = bend, best = i;
    }
    D1ClockSeg* s = &c->seg[best];
    s->period = (s[2].sec - s[0].sec) / ((double)s[2].tick - s[0].tick);
    for (uint32_t i = best + 2; i < c->n; i++)
        c->seg[i - 1] = c->seg[i];
    c->n--;
}

// The rate changes at tick from old_rate to new_rate ticks a second.
static inline void d1clock_change(D1Clock* c, int32_t tick, uint32_t old_rate, uint32_t new_rate) {
    if (!old_rate || !new_rate)
        return;
    if (c->n && tick < c->seg[c->n - 1].tick)
        c->n = 0; // the clock went back on its own
    if (!c->n) {
        if (old_rate == new_rate)
            return;
        int32_t from = tick < 0 ? tick : 0;
        c->seg[0].tick = from;
        c->seg[0].period = 1.0 / old_rate;
        c->seg[0].sec = from * c->seg[0].period;
        c->n = 1;
    }
    D1ClockSeg* last = &c->seg[c->n - 1];
    double period = 1.0 / new_rate;
    if (tick == last->tick) {
        last->period = period;
        return;
    }
    if (period == last->period)
        return;
    double sec = last->sec + ((double)tick - last->tick) * last->period;
    if (c->n == D1_CLOCK_SEGS)
        d1clock_merge(c);
    c->seg[c->n].tick = tick;
    c->seg[c->n].sec = sec;
    c->seg[c->n].period = period;
    c->n++;
}

// ---- readers: lock-free, called hundreds of times a frame from any thread ----
static inline uint32_t d1clock_read_begin(const D1Clock* c) {
    uint32_t s;
    while ((s = __atomic_load_n(&c->seq, __ATOMIC_ACQUIRE)) & 1) {
    }
    return s;
}
static inline int d1clock_read_retry(const D1Clock* c, uint32_t s) {
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return __atomic_load_n(&c->seq, __ATOMIC_RELAXED) != s;
}
static inline float d1clock_period(const volatile void* clk) {
    return *(const volatile float*)((const volatile char*)clk + 0x08);
}
static inline int32_t d1clock_tick(const volatile void* clk) {
    return *(const volatile int32_t*)((const volatile char*)clk + 0x0C);
}
static inline double d1clock_at(const D1Clock* c, uint32_t n, double t) {
    uint32_t i = n - 1;
    while (i && t < c->seg[i].tick)
        i--;
    return c->seg[i].sec + (t - c->seg[i].tick) * c->seg[i].period;
}

// The clock's time in seconds (the game's: tick count x tick length).
static inline float d1clock_now(const D1Clock* c, const volatile void* clk) {
    float r;
    uint32_t s;
    do {
        s = d1clock_read_begin(c);
        uint32_t n = c->n <= D1_CLOCK_SEGS ? c->n : 0;
        int32_t t = d1clock_tick(clk);
        r = n ? (float)d1clock_at(c, n, t) : (float)t * d1clock_period(clk);
    } while (d1clock_read_retry(c, s));
    return r;
}

// Seconds that the last `ticks` ticks lasted. Within the current rate this is the game's own
// product, bit for bit; a negative count is time still to come, at the current rate.
static inline float d1clock_elapsed(const D1Clock* c, const volatile void* clk, float ticks) {
    float r;
    uint32_t s;
    do {
        s = d1clock_read_begin(c);
        uint32_t n = c->n <= D1_CLOCK_SEGS ? c->n : 0;
        r = ticks * d1clock_period(clk);
        if (n && ticks > 0) {
            double to = d1clock_tick(clk), from = to - ticks;
            if (from < c->seg[n - 1].tick)
                r = (float)(d1clock_at(c, n, to) - d1clock_at(c, n, from));
        }
    } while (d1clock_read_retry(c, s));
    return r;
}

// The same time as a count of ticks at the current rate, for code that multiplies or rounds by
// itself.
static inline float d1clock_ticks(const D1Clock* c, const volatile void* clk, float ticks) {
    float sec = d1clock_elapsed(c, clk, ticks), period = d1clock_period(clk);
    return sec == ticks * period || !(period > 0) ? ticks : sec / period;
}

// Seconds between two ticks, when the span crosses a rate change (0: the game's own arithmetic
// holds).
static inline int d1clock_span(const D1Clock* c, int32_t from, int32_t to, double* sec) {
    int crosses;
    uint32_t s;
    do {
        s = d1clock_read_begin(c);
        uint32_t n = c->n <= D1_CLOCK_SEGS ? c->n : 0;
        crosses = n && (from < c->seg[n - 1].tick || to < c->seg[n - 1].tick);
        if (crosses)
            *sec = d1clock_at(c, n, to) - d1clock_at(c, n, from);
    } while (d1clock_read_retry(c, s));
    return crosses;
}
