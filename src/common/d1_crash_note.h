// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

namespace Common {

/// D1: what this thread is asking the graphics driver to do, written into d1_crash.txt when the
/// driver faults inside the call. Empty outside such a call.
inline thread_local char d1_crash_note[320]{};

/// D1: what the graphics driver said about a lost device, kept for d1_crash.txt.
inline char d1_gpu_fault_report[3072]{};

} // namespace Common
