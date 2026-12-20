// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1: using an Ammo Synthesis fills that ammunition. The game only sends the use to the server
// (service 402), and no server message is known that reaches its add-ammo function, so the use is
// noted here and that function is called from the Guardian's own tick, as a picked-up brick does.

#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "common/d1_serials.h"
#include "common/logging/log.h"
#include "common/memory_patcher.h"
#include "common/types.h"
#include "core/cpu_patches.h"
#include "core/d1_ammo_synthesis.h"
#include "core/d1_teleport.h"

namespace Core::D1AmmoSynthesis {
namespace {

// Build 56578. SendItemAction(bool instanced, u64 instance, s32 content, s32 held, dest) sends 402.
// PlayerTick(component, ...) runs each tick; the component's +0x2C is the Guardian's entity handle.
constexpr u64 SendItemAction = 0x5525E0, PlayerTick = 0x6B3AA0;
// Both start with push rbp; mov rbp, rsp; push r15.
constexpr std::array<u8, 6> Prologue = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57};
// The steps of 0x62F610, which tops up a Guardian's weapons: the entity's weapon holder
// (FindComponent), the weapon that takes an ammunition kind (WeaponForAmmo: 0 primary, 1 special,
// 2 heavy), and AddAmmo(weapon, in rounds, amount, in clips, source: 0 = a brick).
constexpr u64 FindComponent = 0x337FE0, WeaponForAmmo = 0x353640, AddAmmo = 0x630930;
constexpr u64 Entities = 0x2692220, HolderType = 0x19B2430, HandlePages = 0x1A238A0;

constexpr float Full = 9999.0f; // the weapon's own limit caps it

std::atomic<u32> pending{0}; // one bit per ammunition kind

template <typename T>
T At(u64 address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
    return value;
}

u64 Eboot(u64 va) {
    return MemoryPatcher::g_eboot_address + va;
}

/// Heavy, Primary and Special Ammo Synthesis by content index; -1 for any other item.
int AmmoKind(u16 content) {
    switch (content) {
    case 714:
        return 2;
    case 716:
        return 0;
    case 718:
        return 1;
    default:
        return -1;
    }
}

u64 Resolve(u32 handle) {
    const s32 high = static_cast<s32>(handle) >> 13;
    const u32 page = ((static_cast<u32>(high) >> 18) | 0x3FF) & static_cast<u32>(high);
    const u64 entry = At<u64>(At<u64>(At<u64>(Eboot(HandlePages)))) + (static_cast<u64>(page) << 6);
    const u64 slot = At<u64>(entry + 0x10) + (handle & 0x1FFF) * At<u32>(entry + 0x30);
    const u64 mask = static_cast<u64>(static_cast<s64>(At<s32>(entry + 0x34)));
    return slot - (mask & At<u64>(slot + 8));
}

struct Found {
    u64 unused[2];
    u32 instance, pad;
    u64 holder; // the low half is a handle
    u64 offset;
    u32 extra;
    u32 room[21];
};
static_assert(offsetof(Found, instance) == 0x10 && offsetof(Found, extra) == 0x28);

struct Holder {
    u64 instance, data, holder, offset;
    u32 extra, pad;
    u8 flag;
    u8 room[23];
};
static_assert(offsetof(Holder, flag) == 0x28);

bool Fill(u32 entity, u32 kind) {
    const u64 slot =
        At<u64>(Eboot(Entities) + 8) + (entity & 0x1FFF) * At<u32>(Eboot(Entities) + 0x10);
    alignas(16) Found found{};
    const auto find =
        reinterpret_cast<bool(PS4_SYSV_ABI*)(u64, u32, Found*, u32)>(Eboot(FindComponent));
    if (!find(slot, At<u32>(At<u64>(Eboot(HolderType))), &found, 0)) {
        return false;
    }
    alignas(16) Holder holder{};
    holder.instance = Resolve(found.instance);
    holder.data = Resolve(static_cast<u32>(found.holder)) + found.offset;
    holder.holder = found.holder;
    holder.offset = found.offset;
    holder.extra = found.extra;
    const u32 weapon =
        reinterpret_cast<u32(PS4_SYSV_ABI*)(Holder*, u32)>(Eboot(WeaponForAmmo))(&holder, kind);
    if (weapon == 0xFFFFFFFF) {
        return false;
    }
    const auto add =
        reinterpret_cast<float(PS4_SYSV_ABI*)(u32, u32, float, u32, u32)>(Eboot(AddAmmo));
    const float added = add(weapon, 1, Full, 0, 0);
    LOG_INFO(Core, "D1 ammo synthesis: kind {} filled ({})", kind, added);
    return true;
}

void PS4_SYSV_ABI OnItemAction(D1DetourRegisters* regs, u64) {
    const int kind = AmmoKind(static_cast<u16>(regs->rdx));
    if ((regs->rdi & 0xFF) == 0 && regs->rsi == 0 && kind >= 0) {
        pending.fetch_or(1u << kind);
    }
}

void PS4_SYSV_ABI OnPlayerTick(D1DetourRegisters* regs, u64) {
    if (pending.load(std::memory_order_relaxed) == 0) {
        return;
    }
    u32 local;
    const u32 entity = At<u32>(regs->rdi + 0x2C);
    if (!D1Teleport::LocalEntity(local) || entity != local) {
        return;
    }
    const u32 kinds = pending.exchange(0);
    for (u32 kind = 0; kind < 3; ++kind) {
        if ((kinds & (1u << kind)) != 0 && !Fill(entity, kind)) {
            LOG_WARNING(Core, "D1 ammo synthesis: no weapon takes kind {}", kind);
        }
    }
}

} // namespace

void Install() {
    const char* opt = std::getenv("D1_AMMO_SYNTHESIS");
    if ((opt != nullptr && std::strcmp(opt, "0") == 0) || !IsSupportedD1Build()) {
        return;
    }
    if (!InstallD1Detour(PlayerTick, Prologue, OnPlayerTick) ||
        !InstallD1Detour(SendItemAction, Prologue, OnItemAction)) {
        LOG_ERROR(Core, "D1 ammo synthesis: a detour was refused");
    }
}

} // namespace Core::D1AmmoSynthesis
