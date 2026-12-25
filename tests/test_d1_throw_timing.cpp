// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include "core/d1_throw_timing.h"

int main() {
    using namespace Core::D1FrameRate;
    for (unsigned rate = 30; rate <= 240; ++rate) {
        assert(TicksToSteps(static_cast<int>(std::lround(-1.0f / 30.0f * rate)), rate) == -1);
        for (int ms = 0; ms <= 4200; ms += 10) {
            const int due = TicksToSteps(static_cast<int>(std::lround(ms / 1000.0f * rate)), rate);
            assert(due >= 0 && due <= 127);
            // Counted from any tick, one or two ticks an update, it comes within two PS4 ticks.
            for (unsigned start = 1000; start < 1008; ++start) {
                for (unsigned by = 1; by <= 2; ++by) {
                    unsigned tick = start;
                    unsigned steps = 0;
                    while (steps < static_cast<unsigned>(due)) {
                        tick += by;
                        steps += StepsPassed(tick, by, rate);
                    }
                    const float off = static_cast<float>(tick - start) / rate - ms / 1000.0f;
                    assert(std::abs(off) <= 2.0f / 30.0f + 0.001f);
                }
            }
        }
    }
}
