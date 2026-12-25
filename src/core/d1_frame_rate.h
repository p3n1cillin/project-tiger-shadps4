// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/types.h"

namespace Core::D1FrameRate {

/// Starts the frame-rate holder when D1_FPS is set (see d1_frame_rate.cpp). Call once the game's
/// patches are applied.
void Install();

/// The vblank rate the presenter should run at instead of the setting, or 0 to keep the setting.
u32 VblankOverride();

/// The engine rate D1_FPS last wrote to the game (ticks a second), or 0 before it has written one.
/// With D1_FLIP_IMMEDIATE the vblank follows it: Destiny steps some state once per vblank by the
/// engine's tick length, which is real time only while the vblank rate equals the tick rate.
u32 AppliedRate();

/// With D1_INTERP, D1_FPS=N (10..1000) caps presents a second at N; 0 means no cap.
u32 PresentCap();

/// Called once per presented frame (the uncapped mode follows the presented rate).
void NoteFlip();

/// The presented frames so far (the play trace's frame counter).
u64 FlipCount();

// D1: live request from the in-game Video panel; Install starts the single writer.
void SetRate(int fps);

} // namespace Core::D1FrameRate
