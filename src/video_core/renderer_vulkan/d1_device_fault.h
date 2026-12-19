// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <vector>
#include <array>
#include <atomic>
#include <cstdlib>
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {
class Instance;
}

namespace Vulkan::D1Fault {

enum class Kind : u32 {
    Draw,
    DrawIndexed,
    DrawIndirect,
    DrawIndexedIndirect,
    Dispatch,
    DispatchIndirect,
};

constexpr u32 MaxVertexBuffers = 4;

/// What one marked draw or dispatch was: the device reports a pointer to one of these.
struct Record {
    u64 pipeline;
    u64 vs_hash;
    u64 fs_cs_hash;
    u64 submit;
    u64 index_address;
    std::array<u64, MaxVertexBuffers> vertex_address;
    std::array<u32, MaxVertexBuffers> vertex_size;
    u32 kind;
    u32 count;
    u32 instances;
    u32 index_type;
    u32 index_offset;
    u32 vertex_buffers;
};

/// Set once the device was made with VK_NV_device_diagnostic_checkpoints.
inline std::atomic<bool> checkpoints_supported{false};

/// D1_GPU_FAULT=1 (with VK_NV_device_diagnostic_checkpoints): each draw and dispatch sets a
/// checkpoint naming it, and a lost device reports the last ones the GPU reached.
inline bool Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("D1_GPU_FAULT");
        return v && (v[0] == '1' || v[0] == '2');
    }();
    return on && checkpoints_supported.load(std::memory_order_relaxed);
}

/// D1_GPU_FAULT=2: wait for the GPU before every draw and dispatch, so the newest record is the one
/// that lost the device. Very slow.
inline bool Step() {
    static const bool on = [] {
        const char* v = std::getenv("D1_GPU_FAULT");
        return v && v[0] == '2';
    }();
    return on;
}

/// With Step(): what the newest graphics draw was given, one resource a line.
inline std::string bindings;
/// With Step(): the guest memory that draw reads, written beside the log when the device is lost.
struct GuestRange {
    std::string name;
    u64 address;
    u64 size;
};
inline std::vector<GuestRange> guest_ranges;
/// With Step(): the texture upload the GPU is being waited for, empty once it is done.
inline std::string upload;

/// The vertex buffers the next Record takes (set by the draw's vertex buffer binding).
struct PendingVertices {
    u32 count{};
    std::array<u64, MaxVertexBuffers> address{};
    std::array<u32, MaxVertexBuffers> size{};
};
inline thread_local PendingVertices pending_vertices;

inline void NoteVertexBuffer(u64 address, u32 size) {
    const u32 index = pending_vertices.count;
    if (index < MaxVertexBuffers) {
        pending_vertices.address[index] = address;
        pending_vertices.size[index] = size;
        pending_vertices.count = index + 1;
    }
}

/// Next record of a fixed ring, far larger than the draws a few frames hold, so the ones the
/// GPU may still be running stay intact.
Record* NewRecord();

/// When `result` is a lost device: logs the device's fault information and the checkpoints it
/// reached, and keeps the text for d1_crash.txt.
void OnResult(vk::Result result, const Instance& instance);

} // namespace Vulkan::D1Fault
