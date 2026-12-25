// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1_ASYNC_PIPELINES=1: the driver call that builds an eligible graphics pipeline runs on a worker
// pool, and the draw that wanted it is left out until the pipeline is ready.

#pragma once

#include <functional>

#include "common/types.h"

namespace Vulkan::D1AsyncPipelines {

bool Enabled();

/// D1_ASYNC_PIPELINES_WAIT_MS: how long a first creation holds the frame before the draw is left
/// out.
u32 WaitMs();

/// Runs the job on a pool thread. The pool is started on the first call.
void Submit(std::function<void()> job);

/// Returns once every submitted job has finished.
void Drain();

/// Counts a draw left out because its pipeline was not ready; logs the total at most every 10 s.
void NoteLeftOut();

} // namespace Vulkan::D1AsyncPipelines
