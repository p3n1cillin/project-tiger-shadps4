// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/d1_memory.h"

#ifndef _WIN32

#include <cerrno>
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#elif defined(__linux__)
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace Core::D1Memory {
namespace {

enum class Result { Done, Bad, Refused };

Result Read(u64 address, void* out, size_t size) {
#ifdef __APPLE__
    mach_vm_size_t done = 0;
    const kern_return_t kr = mach_vm_read_overwrite(
        mach_task_self(), address, size, reinterpret_cast<mach_vm_address_t>(out), &done);
    if (kr == KERN_INVALID_ADDRESS || kr == KERN_PROTECTION_FAILURE) {
        return Result::Bad;
    }
    return kr == KERN_SUCCESS && done == size ? Result::Done : Result::Refused;
#elif defined(__linux__)
    // Fails with EFAULT, or copies short, on an unmapped or unreadable page instead of crashing.
    iovec local{out, size};
    iovec remote{reinterpret_cast<void*>(address), size};
    const ssize_t done = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
    if (done == static_cast<ssize_t>(size)) {
        return Result::Done;
    }
    return done >= 0 || errno == EFAULT ? Result::Bad : Result::Refused;
#else
    return Result::Refused;
#endif
}

} // namespace

bool Copy(u64 address, void* out, size_t size) {
    return Read(address, out, size) == Result::Done;
}

bool Paste(u64 address, const void* value, size_t size) {
#ifdef __APPLE__
    return mach_vm_write(mach_task_self(), address, reinterpret_cast<vm_offset_t>(value),
                         static_cast<mach_msg_type_number_t>(size)) == KERN_SUCCESS;
#elif defined(__linux__)
    iovec local{const_cast<void*>(value), size};
    iovec remote{reinterpret_cast<void*>(address), size};
    return process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
#else
    return false;
#endif
}

bool Faults(u64 address, size_t size) {
    if (address + size < address) {
        return true;
    }
    // One byte of each page.
    constexpr u64 Page = 0x1000;
    for (u64 at = address; at < address + size; at = (at & ~(Page - 1)) + Page) {
        u8 byte;
        if (Read(at, &byte, 1) == Result::Bad) {
            return true;
        }
    }
    return false;
}

bool Writable(u64 address) {
    u8 byte;
    return Copy(address, &byte, 1) && Paste(address, &byte, 1);
}

} // namespace Core::D1Memory

#endif
