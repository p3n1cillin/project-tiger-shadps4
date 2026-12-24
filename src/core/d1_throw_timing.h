// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cmath>
#include <cstdint>

namespace Core::D1FrameRate {
// D1: the 56578 grenade action counts its throw, and the moments in it, in ticks of the engine's
// clock in signed bytes. At the PS4's 30 ticks a second a byte holds 4.2 s; at 144 only 0.88 s,
// less than a throw takes, so the game refused the throw. Counted in steps of whole ticks, at most
// 30 a second, everything fits as it did on PS4.

// Ticks in one step: 1 up to 30 a second, 2 at 60, 5 at 144.
inline std::uint32_t StepTicks(std::uint32_t rate) {
    return rate > 30 ? (rate + 29) / 30 : 1;
}

// A time in ticks, in steps. The game's "none" (-1 tick on PS4) stays -1.
inline std::int32_t TicksToSteps(std::int32_t ticks, std::uint32_t rate) {
    return static_cast<std::int32_t>(
        std::lround(static_cast<float>(ticks) / static_cast<float>(StepTicks(rate))));
}

// The steps that end in the last `ticks` ticks of the clock.
inline std::uint32_t StepsPassed(std::uint32_t clock_tick, std::uint32_t ticks,
                                 std::uint32_t rate) {
    const std::uint32_t n = StepTicks(rate);
    return clock_tick / n - (clock_tick - ticks) / n;
}
} // namespace Core::D1FrameRate
