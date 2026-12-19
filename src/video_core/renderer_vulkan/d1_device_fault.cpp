// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <fmt/format.h>
#include "common/d1_crash_note.h"
#include "common/io_file.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "video_core/renderer_vulkan/d1_device_fault.h"
#include "video_core/renderer_vulkan/vk_instance.h"

namespace Vulkan::D1Fault {

namespace {

constexpr u32 RingSize = 1u << 16;
std::array<Record, RingSize> ring;
std::atomic<u32> ring_next{0};
std::atomic<bool> reported{false};

const char* KindName(u32 kind) {
    switch (static_cast<Kind>(kind)) {
    case Kind::Draw:
        return "draw";
    case Kind::DrawIndexed:
        return "draw indexed";
    case Kind::DrawIndirect:
        return "draw indirect";
    case Kind::DrawIndexedIndirect:
        return "draw indexed indirect";
    case Kind::Dispatch:
        return "dispatch";
    case Kind::DispatchIndirect:
        return "dispatch indirect";
    }
    return "?";
}

void Describe(std::string& out, const char* prefix, const Record& r) {
    out += fmt::format("{}{} submit {} pipeline {:#x} vs {:#x} fs/cs {:#x} count {} instances {}",
                       prefix, KindName(r.kind), r.submit, r.pipeline, r.vs_hash, r.fs_cs_hash,
                       r.count, r.instances);
    if (r.kind == static_cast<u32>(Kind::DrawIndexed) ||
        r.kind == static_cast<u32>(Kind::DrawIndexedIndirect)) {
        out += fmt::format(" index buffer {:#x} type {} offset {}", r.index_address, r.index_type,
                           r.index_offset);
    }
    for (u32 i = 0; i < r.vertex_buffers && i < MaxVertexBuffers; ++i) {
        out +=
            fmt::format(" vertex[{}] {:#x} size {:#x}", i, r.vertex_address[i], r.vertex_size[i]);
    }
    out += '\n';
}

} // namespace

Record* NewRecord() {
    Record* record = &ring[ring_next.fetch_add(1, std::memory_order_relaxed) % RingSize];
    *record = {};
    record->vertex_address = pending_vertices.address;
    record->vertex_size = pending_vertices.size;
    record->vertex_buffers = pending_vertices.count;
    return record;
}

void OnResult(vk::Result result, const Instance& instance) {
    if (result != vk::Result::eErrorDeviceLost || reported.exchange(true)) {
        return;
    }
    std::string text = "gpu fault:\n";
    const vk::Device device = instance.GetDevice();
    if (instance.IsDeviceFaultSupported()) {
        vk::DeviceFaultCountsEXT counts{};
        if (device.getFaultInfoEXT(&counts, nullptr) == vk::Result::eSuccess) {
            std::vector<vk::DeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<vk::DeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
            vk::DeviceFaultInfoEXT info{};
            info.pAddressInfos = addresses.data();
            info.pVendorInfos = vendors.data();
            counts.vendorBinarySize = 0;
            if (device.getFaultInfoEXT(&counts, &info) == vk::Result::eSuccess) {
                text += fmt::format("  description: {}\n", info.description.data());
                for (const auto& a : addresses) {
                    text += fmt::format("  address: {} {:#x} precision {:#x}\n",
                                        vk::to_string(a.addressType), a.reportedAddress,
                                        a.addressPrecision);
                }
                for (const auto& v : vendors) {
                    text += fmt::format("  vendor: {} code {:#x} data {:#x}\n",
                                        v.description.data(), v.vendorFaultCode, v.vendorFaultData);
                }
            }
        }
    }
    if (checkpoints_supported.load(std::memory_order_relaxed)) {
        u32 count = 0;
        const vk::Queue queue = instance.GetGraphicsQueue();
        queue.getCheckpointDataNV(&count, nullptr);
        std::vector<vk::CheckpointDataNV> data(count);
        queue.getCheckpointDataNV(&count, data.data());
        data.resize(count);
        for (const auto& c : data) {
            text += fmt::format("  reached stage {}:\n", vk::to_string(c.stage));
            const auto* record = static_cast<const Record*>(c.pCheckpointMarker);
            if (record >= ring.data() && record < ring.data() + RingSize) {
                Describe(text, "    last marked ", *record);
                const Record* next =
                    record + 1 == ring.data() + RingSize ? ring.data() : record + 1;
                Describe(text, "    next marked ", *next);
            }
        }
    }
    const u32 made = ring_next.load(std::memory_order_relaxed);
    for (u32 i = 1; i <= 3 && i <= made; ++i) {
        Describe(text, i == 1 ? "  newest " : "  before that ", ring[(made - i) % RingSize]);
    }
    text += upload.empty() ? bindings : upload;
    for (const auto& range : guest_ranges) {
        const auto path = Common::FS::GetUserPath(Common::FS::PathType::LogDir) /
                          fmt::format("d1_fault_{}_{:x}.bin", range.name, range.address);
        Common::FS::IOFile file{path, Common::FS::FileAccessMode::Create};
        file.WriteRaw<u8>(reinterpret_cast<const void*>(range.address), range.size);
    }
    LOG_CRITICAL(Render_Vulkan, "Device lost.\n{}", text);
    std::strncpy(Common::d1_gpu_fault_report, text.c_str(),
                 sizeof(Common::d1_gpu_fault_report) - 1);
}

} // namespace Vulkan::D1Fault
