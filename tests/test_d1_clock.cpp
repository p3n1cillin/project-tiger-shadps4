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
    assert(d1clock_saw(&g, &clk, 77, 0.5f) == 77 && d1clock_trigger(&g, &clk, 77, 0.5f) == 77);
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
            fired += (crossed ? d1clock_trigger(&g, &clk, since, 0.5f) : since) % n == 0;
        }
    }
    assert(std::abs(fired - static_cast<int>(elapsed / 0.5)) <= 1);
    std::puts("d1_clock: PASS");
}
