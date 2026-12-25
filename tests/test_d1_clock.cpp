// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// The engine clock's phases across live rate changes (src/core/d1_clock.h). The full test of the
// header is in project-tiger-source (native/tools/clock_test.c).
#include <cassert>
#include <cmath>
#include <cstdio>
#include <initializer_list>

#include "core/d1_clock.h"

static D1Clock g;
static struct {
    uint32_t live, rate;
    float period;
    int32_t tick;
} clk;

static void SetRate(uint32_t n) {
    d1clock_write_begin(&g);
    d1clock_change(&g, clk.tick, clk.rate, n);
    clk.rate = n;
    clk.period = 1.0f / static_cast<float>(n);
    d1clock_write_end(&g);
}

// the game's own: (tick % lroundf(period x rate)) x tick length
static float GamePhase(float period) {
    const auto ticks = static_cast<int32_t>(std::lroundf(period * static_cast<float>(clk.rate)));
    return static_cast<float>(clk.tick % ticks) * clk.period;
}

static float Phase(float period) {
    return d1clock_phase(&g, &clk, period, GamePhase(period));
}

// The rate changes on the tick a trigger has just fired on: the next firing is one period later.
static void ChangeOnFiringTick() {
    for (const float p : {0.1f, 0.5f, 1.0f, 5.0f, 7.0f}) {
        for (const uint32_t a : {30u, 60u, 120u}) {
            for (const uint32_t b : {30u, 49u, 60u, 120u, 144u, 240u}) {
                if (a == b) {
                    continue; // no change: the game's own rule
                }
                const auto n = static_cast<int32_t>(std::lroundf(p * static_cast<float>(a)));
                const auto period =
                    static_cast<int32_t>(std::ceil(static_cast<double>(p) * b - 1e-3));
                for (int32_t k = 1; k <= 400; ++k) {
                    const int32_t from = k % 7;
                    d1clock_write_begin(&g);
                    d1clock_restart(&g);
                    d1clock_write_end(&g);
                    clk = {1, a, 1.0f / static_cast<float>(a), from + k * n};
                    SetRate(b);
                    int32_t first = 0;
                    for (int32_t s = 1; s <= period && first == 0; ++s) {
                        ++clk.tick;
                        if (d1clock_trigger(&g, clk.tick - from, from, clk.tick, p, 0) == 0) {
                            first = s;
                        }
                    }
                    assert(first == period);
                }
            }
        }
    }
}

int main() {
    clk = {1, 60, 1.0f / 60, 1727993}; // 0.1 s short of 8 h
    const float periods[] = {28800, 420, 1};
    for (const float p : periods) {
        assert(Phase(p) == GamePhase(p));
    }
    double seconds = clk.tick / 60.0;
    for (const uint32_t rate : {49u, 60u, 30u, 144u}) {
        float before[3];
        for (int i = 0; i < 3; ++i) {
            before[i] = Phase(periods[i]);
        }
        SetRate(rate);
        for (int i = 0; i < 3; ++i) {
            assert(std::fabs(std::remainder(Phase(periods[i]) - before[i], periods[i])) < 0.005);
        }
        clk.tick += static_cast<int32_t>(10 * rate);
        seconds += 10;
        for (const float p : periods) {
            assert(std::fabs(std::remainder(Phase(p) - seconds, static_cast<double>(p))) < 0.005);
        }
        assert(Phase(28800) < 100); // wrapped
    }

    // a saw and a trigger started now: the trigger once per 0.5 s over the changes
    const int32_t from = clk.tick;
    assert(d1clock_saw(&g, &clk, 77, 0.5f) == 77);
    assert(d1clock_trigger(&g, 77, from - 77, from, 0.5f, 0) == 77);
    double elapsed = 0;
    int fired = 0;
    const uint32_t rates[] = {49, 60, 30, 144};
    for (int i = 0; i < 40; ++i) {
        SetRate(rates[i % 4]);
        for (int k = 0; k < 13; ++k) {
            ++clk.tick;
            elapsed += 1.0 / clk.rate;
            const int32_t since = clk.tick - from;
            const auto n = static_cast<int32_t>(std::lroundf(0.5f * static_cast<float>(clk.rate)));
            const bool crossed = from < g.seg[g.n - 1].tick;
            const int32_t saw = d1clock_saw(&g, &clk, since, 0.5f);
            if (crossed) {
                assert(std::fabs(std::remainder(saw % n * clk.period - elapsed, 0.5)) <
                       1.5 * clk.period);
            } else {
                assert(saw == since);
            }
            fired += d1clock_trigger(&g, since, from, clk.tick, 0.5f, 0) % n == 0;
        }
    }
    assert(std::abs(fired - static_cast<int>(elapsed / 0.5)) <= 1);
    ChangeOnFiringTick();
    // a 1.5 s clip: the division by the rate gives the elapsed time modulo its duration
    assert(std::fabs(std::remainder(
               d1clock_clip(&g, &clk, 45, 30) / 30 - d1clock_at(&g, g.n, clk.tick), 1.5)) < 0.001);
    // at 30 with no change it is the game's own remainder
    clk.rate = 30;
    d1clock_restart(&g);
    for (clk.tick = 0; clk.tick < 20000; clk.tick++) {
        assert(d1clock_clip(&g, &clk, 2, 30) == static_cast<float>(clk.tick % 2));
    }
    std::puts("d1_clock: PASS");
}
