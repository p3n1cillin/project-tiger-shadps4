// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstddef>
#include "common/assert.h"
#include "common/recursive_lock.h"

namespace Common::Detail {

struct RecursiveLockState {
    void* mutex;
    RecursiveLockType type;
    int count;
};

// D1: only the locks this thread holds now, one or two, searched in place. A hash map keyed by the
// mutex cost more than the locking itself (the draw path takes one about a million times a second).
thread_local std::array<RecursiveLockState, 16> g_held_locks{};
thread_local std::size_t g_num_held_locks = 0;

static std::size_t FindHeldLock(const void* mutex) {
    std::size_t i = 0;
    while (i < g_num_held_locks && g_held_locks[i].mutex != mutex) {
        ++i;
    }
    return i;
}

bool IncrementRecursiveLock(void* mutex, RecursiveLockType type) {
    const std::size_t i = FindHeldLock(mutex);
    if (i == g_num_held_locks) {
        ASSERT(i < g_held_locks.size());
        g_held_locks[i] = {mutex, type, 1};
        ++g_num_held_locks;
        return true;
    }
    ASSERT(g_held_locks[i].type == type);
    ++g_held_locks[i].count;
    return false;
}

bool DecrementRecursiveLock(void* mutex, RecursiveLockType type) {
    const std::size_t i = FindHeldLock(mutex);
    ASSERT(i < g_num_held_locks && g_held_locks[i].type == type);
    if (--g_held_locks[i].count == 0) {
        g_held_locks[i] = g_held_locks[--g_num_held_locks];
        return true;
    }
    return false;
}

} // namespace Common::Detail
