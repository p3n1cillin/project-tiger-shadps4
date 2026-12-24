// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

// D1: reading the game's memory where a pointer may be stale, on Linux and macOS (the Windows
// code asks VirtualQuery and ReadProcessMemory where it needs to). The guest runs inside this
// process, so the OS is asked about our own addresses: no lock, no cache that could go stale,
// and safe in a signal handler.

#ifndef _WIN32

#include <cstddef>

#include "common/types.h"

namespace Core::D1Memory {

/// Copies size bytes from address; false instead of a fault when they can't all be read.
bool Copy(u64 address, void* out, size_t size);

/// Copies size bytes to address; false instead of a fault when they can't all be written.
bool Paste(u64 address, const void* value, size_t size);

/// True only when the OS says a page of the range is unmapped or unreadable. A system that refuses
/// the question (a seccomp profile) answers false, so a guard never replaces a good pointer.
bool Faults(u64 address, size_t size);

/// Whether the byte at address can be written (it is written back unchanged).
bool Writable(u64 address);

} // namespace Core::D1Memory

#endif
