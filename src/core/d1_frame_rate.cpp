// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1 (CUSA00219, executable 56578): the game's frame rate, held at a setting while it runs.
//   D1_FPS=N   hold the rate at N (10..1000); D1_FPS=0 is uncapped (the guard finds the level).
// The rate lives in three values the game sets up once (project-tiger-source notes/ps4-56578-frame-
// rate-2026-11-02.md):
//   the cadence table [0x26BCD08]: +0x08 the present period in us (1001000/N), +0x38 the rate N,
//                                  +0x40 the tick step in us (1000000/N), which the scheduler ticks
//                                  on;
//   the engine clock  [0x26BC880]: +0x04 the ticks a second N (an integer: the game's helpers at
//                                  0x591BF0-0x591C80 turn seconds into ticks with it, such as a
//                                  weapon's shot interval), +0x08 the tick period in s (1/N),
//                                  +0x0C the tick count.
// The time scale [0x26BC888] +0x04 (1.0) stays as it is: it paces the engine (0.5 halved the
// ticks). Without +0x04 a weapon kept the start-up rate's ticks: booted at 120, a rifle fired every
// 16 ticks at any rate, 112 rounds a minute at 30 and 900 at 240. Written live they switch the rate
// with no restart. Each tick costs CPU, and the engine simulates only so many a second (in the
// mission on the lab PC about 70; in orbit nearly 1000): past that the game slows down. The guard
// lowers the rate to what the engine achieves (never below 30) and raises it back toward the
// setting after a stretch of real time. The presenter's vblank runs at the target rate while D1_FPS
// is set (500 Hz uncapped), so the vblank never holds the rate back.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "common/d1_serials.h"
#include "common/logging/log.h"
#include "common/memory_patcher.h"
#include "core/cpu_patches.h"
#include "core/d1_clock.h"
#include "core/d1_frame_rate.h"
#include "core/d1_frame_time.h"
#include "core/d1_jump_timing.h"
#include "core/d1_memory.h"
#include "core/d1_native_video.h"
#include "core/d1_playtrace.h"
#include "core/d1_qol.h"
#include "core/d1_throw_timing.h"
#include "core/d1_video.h"
#include "core/d1_weapon_timing.h"
#include "core/memory/kernel.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Core::D1FrameRate {

namespace {

constexpr u64 CadencePtr = 0x26BCD08;
constexpr u64 ClockPtr = 0x26BC880;
constexpr u32 Uncapped = 1000;
// The guard never goes below the PS4's own 30: at 4K the lab PC presents about 40 frames a second,
// and a floor of 60 held the game at 0.72x real time.
constexpr u32 Floor = 30;
constexpr u32 UncappedStart = 60;

std::atomic<int> g_setting{-1}; // -1: off
std::atomic<u64> g_flips{0};
std::atomic<u32> g_present_cap{0}; // D1_INTERP + D1_FPS=N: presents a second, 0 = uncapped
std::atomic<u32> g_applied{0};     // the rate last written to the game, 0 before the first

template <typename T>
T Read(uintptr_t addr) {
    T v;
    std::memcpy(&v, reinterpret_cast<const void*>(addr), sizeof(T));
    return v;
}

template <typename T>
void Write(uintptr_t addr, T v) {
    std::memcpy(reinterpret_cast<void*>(addr), &v, sizeof(T));
}

// Tester build 0.1.9 crashed the host reading through a game global that held -1 (and one that held
// a stale pointer) during a load or teardown. A pointer is used only when the whole span the caller
// reads is in range of guest memory and, on Windows, committed and readable: a freed region inside
// the guest range passes the range check alone.
bool Mapped(uintptr_t addr, u64 size) {
    if (addr == 0 || size > UINTPTR_MAX - addr) {
        return false;
    }
    auto* memory = Core::Memory::Instance();
    if (memory == nullptr || !memory->IsValidMapping(addr, size)) {
        return false;
    }
#ifdef _WIN32
    constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                               PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    uintptr_t at = addr;
    const uintptr_t end = addr + size;
    while (at < end) {
        MEMORY_BASIC_INFORMATION info;
        if (VirtualQuery(reinterpret_cast<const void*>(at), &info, sizeof(info)) == 0) {
            return false;
        }
        if (info.State != MEM_COMMIT || info.Protect == 0 ||
            (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0 || (info.Protect & readable) == 0) {
            return false;
        }
        const uintptr_t next = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (next <= at) {
            return false;
        }
        at = next;
    }
#else
    if (D1Memory::Faults(addr, size)) {
        return false;
    }
#endif
    return true;
}

// The pointer in the eboot global at vaddr, or 0 when it isn't mapped for size bytes. The first bad
// value seen for each kind is logged once.
uintptr_t Pointer(u64 vaddr, u64 size) {
    const uintptr_t p = static_cast<uintptr_t>(Read<u64>(MemoryPatcher::g_eboot_address + vaddr));
    if (p == 0) {
        return 0;
    }
    if (Mapped(p, size)) {
        return p;
    }
    static std::array<std::atomic<bool>, 3> warned{};
    const size_t kind = vaddr == CadencePtr ? 0 : vaddr == ClockPtr ? 1 : 2;
    if (!warned[kind].exchange(true)) {
        LOG_WARNING(Lib_VideoOut,
                    "D1_FPS: game pointer at eboot+{:#x} is {:#x}, not mapped guest memory; "
                    "skipping until it is",
                    vaddr, static_cast<u64>(p));
    }
    return 0;
}

// The spans are what this file reads: the table up to its +0x40 u64, the clock up to its +0x0C u32.
uintptr_t CadenceTable() {
    return Pointer(CadencePtr, 0x40 + sizeof(u64));
}

uintptr_t ClockBlock() {
    return Pointer(ClockPtr, 0x0C + sizeof(u32));
}

// D1_OUTER_CADENCE_FOLLOW=1: the 60 Hz client patch points the present deadline (0x594A3B) at the
// cadence table's +0x28, which stays 16,683 us, so any rate above 60 is held to 60 fps. Following
// the rate there (as +0x08 does) lifts that cap with the 60 Hz patch booted. Default off.
// Only when that patch is in place: 0x594A3B must read add rcx,[rsi+0x28] (48 03 4E 28), so +0x28
// is written only where it is known to be the present deadline.
bool FollowOuterCadence() {
    static const bool on = [] {
        const char* e = std::getenv("D1_OUTER_CADENCE_FOLLOW");
        if (e == nullptr || *e == '\0' || *e == '0') {
            return false;
        }
        constexpr std::array<u8, 4> patched = {0x48, 0x03, 0x4E, 0x28};
        const bool applied =
            std::memcmp(reinterpret_cast<const void*>(MemoryPatcher::g_eboot_address + 0x594A3B),
                        patched.data(), patched.size()) == 0;
        LOG_INFO(Lib_VideoOut, "D1_OUTER_CADENCE_FOLLOW: {}",
                 applied ? "on (60 Hz patch's outer cadence found)"
                         : "ignored: the 60 Hz patch's outer cadence is not applied");
        return applied;
    }();
    return on;
}

D1Clock g_clock;          // the clock across rate changes (d1_clock.h)
std::mutex g_clock_mutex; // serializes g_clock's writers

// The only writer of the clock's ticks a second and tick length: g_clock sees every change.
void SetClockRate(uintptr_t clock, u32 rate) {
    std::scoped_lock lock{g_clock_mutex};
    d1clock_write_begin(&g_clock);
    d1clock_change(&g_clock, Read<s32>(clock + 0x0C), Read<u32>(clock + 0x04), rate);
    Write<u32>(clock + 0x04, rate);
    Write<float>(clock + 0x08, 1.0f / static_cast<float>(rate));
    d1clock_write_end(&g_clock);
}

void Apply(uintptr_t table, uintptr_t clock, u32 rate) {
    SetClockRate(clock, rate);
    Write<u64>(table + 0x08, static_cast<u64>(1001000.0 / rate + 0.5));
    if (FollowOuterCadence()) {
        Write<u64>(table + 0x28, static_cast<u64>(1001000.0 / rate + 0.5));
    }
    Write<u64>(table + 0x38, rate);
    Write<u64>(table + 0x40, static_cast<u64>(1000000.0 / rate + 0.5));
    g_applied.store(rate, std::memory_order_relaxed);
}

void Hold() {
    int setting = g_setting.load();
    u32 target = setting == 0 ? Uncapped : static_cast<u32>(setting);
    uintptr_t table = 0, clock = 0;
    while (table == 0 || clock == 0 || Read<u64>(table + 0x38) == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        table = CadenceTable();
        clock = ClockBlock();
    }
    u32 rate = g_setting == 0 ? UncappedStart : target; // uncapped climbs from 60
    Apply(table, clock, rate);
    LOG_INFO(Lib_VideoOut, "D1_FPS: holding {} (setting {})", rate, setting);
    u32 last_ticks = Read<u32>(clock + 0x0C);
    u64 last_flips = g_flips.load();
    int follow = 0;
    // Uncapped: a rate the follower had to come down from is not probed again for 2 min (it
    // flapped 190 -> 228 -> 190 every 10 s in orbit).
    u32 probe_limit = Uncapped + 1;
    auto probe_limit_set = std::chrono::steady_clock::now();
    auto last = std::chrono::steady_clock::now();
    int slow = 0, real = 0;
    // The lowest rate that ran slow lately: climbing stops 10 below it, until it lapses (5 min), as
    // a scene changes what the PC can hold. Without it the guard climbed past and fell back every
    // 30 s.
    u32 ceiling = target + 1;
    auto ceiling_set = std::chrono::steady_clock::now();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        table = CadenceTable();
        clock = ClockBlock();
        if (table == 0 || clock == 0) {
            continue;
        }
        const auto now = std::chrono::steady_clock::now();
        if (const int requested = g_setting.load(); requested != setting) {
            setting = requested;
            target = setting == 0 ? Uncapped : static_cast<u32>(setting);
            rate = setting == 0 ? UncappedStart : target;
            ceiling = target + 1;
            probe_limit = Uncapped + 1;
            ceiling_set = probe_limit_set = now;
            slow = real = follow = 0;
            Apply(table, clock, rate);
            last_ticks = Read<u32>(clock + 0x0C);
            last_flips = g_flips.load();
            last = now;
            LOG_INFO(Lib_VideoOut, "D1_FPS: live setting {} (holding {})", setting, rate);
            continue;
        }
        const u32 ticks = Read<u32>(clock + 0x0C);
        const double seconds = std::chrono::duration<double>(now - last).count();
        // Game time per second: the ticks taken times each tick's length. 1.0 is real time.
        const double achieved = (ticks - last_ticks) / seconds;
        const double game = achieved * Read<float>(clock + 0x08);
        const u64 flips = g_flips.load();
        const double fps = (flips - last_flips) / seconds;
        last_flips = flips;
        last_ticks = ticks;
        last = now;
        // A loading transition may set the clock up again: put the rate back.
        if (Read<u64>(table + 0x38) != rate ||
            Read<u64>(table + 0x40) != static_cast<u64>(1000000.0 / rate + 0.5) ||
            Read<u32>(clock + 0x04) != rate ||
            Read<float>(clock + 0x08) != 1.0f / static_cast<float>(rate)) {
            Apply(table, clock, rate);
            continue;
        }
        // The clock stands still in loading and menus: judge only while it runs.
        if (achieved < 1.0) {
            continue;
        }
        // 0.97: at 0.9 the guard let a rate of 90 run at 0.95x real time (fps-g-guard).
        // Uncapped: one tick per presented frame, as PC games mean it, not as many ticks as the CPU
        // can run (in orbit 990 ticks a second for 192 frames). Every 5 s: presentation at the
        // rate's cap probes 20% higher; a screen below 80% of the rate brings the rate down to it.
        if (g_setting == 0 && ++follow >= 5) {
            follow = 0;
            u32 next = rate;
            if (now - probe_limit_set > std::chrono::minutes(2)) {
                probe_limit = Uncapped + 1;
            }
            if (fps >= 0.95 * rate) {
                next =
                    std::min<u32>({Uncapped, rate + std::max<u32>(10, rate / 5), probe_limit - 1});
                next = std::max(next, rate); // a probe never lowers
            } else if (fps < 0.80 * rate) {
                probe_limit = rate;
                probe_limit_set = now;
                next = std::max<u32>(Floor, static_cast<u32>(fps) / 10 * 10);
            }
            if (next != rate) {
                LOG_INFO(Lib_VideoOut, "D1_FPS uncapped: {:.0f} frames/s at {}; holding {}", fps,
                         rate, next);
                rate = next;
                Apply(table, clock, rate);
                continue;
            }
        }
        if (game < 0.97) {
            real = 0;
            if (++slow >= 2 && rate > Floor) {
                const u32 lower = std::max<u32>(Floor, static_cast<u32>(achieved) / 10 * 10);
                LOG_INFO(Lib_VideoOut, "D1_FPS: {} ran at {:.0f} ticks/s; holding {}", rate,
                         achieved, lower);
                ceiling = std::min(ceiling, rate);
                ceiling_set = now;
                // Uncapped: the follower doesn't probe past what the engine achieved (at 4K it went
                // 40 -> 50 -> 40 every few seconds, then down one step a probe).
                probe_limit =
                    std::min(probe_limit, std::max<u32>(lower + 1, static_cast<u32>(achieved)));
                probe_limit_set = now;
                rate = lower;
                Apply(table, clock, rate);
                slow = 0;
            }
        } else {
            slow = 0;
            // 30 s of real time before trying higher again: rising sooner would only fall back.
            if (now - ceiling_set > std::chrono::minutes(5)) {
                ceiling = target + 1;
            }
            const u32 top = std::min(target, ceiling > Floor + 10 ? ceiling - 10 : Floor);
            if (g_setting != 0 && rate < top && ++real >= 30) {
                rate = std::min<u32>(top, rate + std::max<u32>(10, rate / 5));
                Apply(table, clock, rate);
                real = 0;
            }
        }
    }
}

// D1 (Platinum Banner): D1_FPS_FAST_GUARD=1, a quicker guard for a fixed D1_FPS setting.
// While the engine takes fewer ticks than the held rate, game time runs slow (ticks taken / rate):
// slow motion. Hold() above looks once a second, waits for two slow seconds, and raises the rate
// again by a fifth every 30 s, so a fight that the PC ran at 40 ticks a second was played in slow
// motion for seconds at each step down from 120, and one stall left the rate low for minutes.
// This guard samples four times a second over a sliding second:
//   * two slow samples in a row (about half a second) lower the rate straight to 96% of what the
//     engine achieved in the last half second, so game time is real time again;
//   * a stall (under 10 ticks a second) is not a measure of what the PC can hold and lowers
//   nothing;
//   * after 8 s at real time the rate is raised by an eighth, up to the setting; a rate that ran
//     slow is not tried again for a minute (the raise stops 5 below it).
// D1_FPS_FLOOR=N (10..60, default 30) is the lowest rate it holds: below it the game slows down
// instead. Uncapped (D1_FPS=0) keeps Hold().
void HoldFast() {
    u32 floor_rate = Floor;
    if (const char* f = std::getenv("D1_FPS_FLOOR"); f != nullptr && *f != '\0') {
        floor_rate = static_cast<u32>(std::clamp(std::atoi(f), 10, 60));
    }
    int setting = g_setting.load();
    u32 target = static_cast<u32>(setting);
    uintptr_t table = 0, clock = 0;
    while (table == 0 || clock == 0 || Read<u64>(table + 0x38) == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        table = CadenceTable();
        clock = ClockBlock();
    }
    u32 rate = std::max(target, floor_rate);
    Apply(table, clock, rate);
    LOG_INFO(Lib_VideoOut, "D1_FPS: holding {} (setting {}, fast guard, floor {})", rate, setting,
             floor_rate);
    using Clock = std::chrono::steady_clock;
    struct Sample {
        Clock::time_point at;
        u32 ticks;
    };
    std::array<Sample, 5> ring; // the last second, a quarter apart; ring[4] is the newest
    const auto restart = [&](Clock::time_point now) { ring.fill({now, Read<u32>(clock + 0x0C)}); };
    restart(Clock::now());
    u32 ceiling = target + 1;
    auto ceiling_set = Clock::now();
    auto real_since = Clock::now();
    int slow = 0;
    double ran_s = 0.0, behind_s = 0.0;
    auto report_at = Clock::now();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        table = CadenceTable();
        clock = ClockBlock();
        if (table == 0 || clock == 0) {
            continue;
        }
        const auto now = Clock::now();
        if (const int requested = g_setting.load(); requested != setting) {
            if (requested == 0) {
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS: live setting uncapped; the standard guard takes over");
                Hold();
                return;
            }
            setting = requested;
            target = static_cast<u32>(setting);
            rate = std::max(target, floor_rate);
            ceiling = target + 1;
            ceiling_set = real_since = now;
            slow = 0;
            Apply(table, clock, rate);
            restart(now);
            LOG_INFO(Lib_VideoOut, "D1_FPS: live setting {} (holding {})", setting, rate);
            continue;
        }
        // A loading transition may set the clock up again: put the rate back.
        if (Read<u64>(table + 0x38) != rate ||
            Read<u64>(table + 0x40) != static_cast<u64>(1000000.0 / rate + 0.5) ||
            Read<u32>(clock + 0x04) != rate ||
            Read<float>(clock + 0x08) != 1.0f / static_cast<float>(rate)) {
            Apply(table, clock, rate);
            restart(now);
            real_since = now;
            continue;
        }
        std::rotate(ring.begin(), ring.begin() + 1, ring.end());
        ring[4] = {now, Read<u32>(clock + 0x0C)};
        // Bookkeeping for the log: how far game time fell behind real time while the clock ran.
        if (const double step = std::chrono::duration<double>(now - ring[3].at).count();
            step > 0.0 && step < 1.0 && ring[4].ticks != ring[3].ticks) {
            const double game_step = (ring[4].ticks - ring[3].ticks) / static_cast<double>(rate);
            ran_s += step;
            behind_s += std::max(0.0, step - game_step);
        }
        if (now - report_at >= std::chrono::seconds(30)) {
            if (ran_s > 1.0) {
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS: in {:.0f} s of play game time fell {:.2f} s behind; holding {}",
                         ran_s, behind_s, rate);
            }
            ran_s = behind_s = 0.0;
            report_at = now;
        }
        const double long_s = std::chrono::duration<double>(now - ring[0].at).count();
        const double short_s = std::chrono::duration<double>(now - ring[2].at).count();
        if (long_s < 0.9 || short_s < 0.4) {
            continue; // the window is still filling after a change
        }
        const double achieved = (ring[4].ticks - ring[0].ticks) / long_s;
        const double recent = (ring[4].ticks - ring[2].ticks) / short_s;
        // The clock stands still in loading and menus: judge only while it runs.
        if (achieved < 1.0) {
            real_since = now;
            slow = 0;
            continue;
        }
        if (achieved < 0.97 * rate && recent < 0.97 * rate) {
            real_since = now;
            if (++slow >= 2 && rate > floor_rate) {
                slow = 0;
                if (recent < 10.0) {
                    continue; // a stall, not a level the PC holds
                }
                const u32 lower = std::max<u32>(floor_rate, static_cast<u32>(recent * 0.96));
                if (lower < rate) {
                    LOG_INFO(Lib_VideoOut, "D1_FPS: {} ran at {:.0f} ticks/s; holding {}", rate,
                             recent, lower);
                    ceiling = std::min(ceiling, rate);
                    ceiling_set = now;
                    rate = lower;
                    Apply(table, clock, rate);
                    restart(now);
                }
            }
            continue;
        }
        slow = 0;
        if (now - ceiling_set > std::chrono::seconds(60)) {
            ceiling = target + 1;
        }
        const u32 top = std::min(target, ceiling > floor_rate + 5 ? ceiling - 5 : floor_rate);
        if (rate < top && now - real_since >= std::chrono::seconds(8)) {
            const u32 higher = std::min<u32>(top, rate + std::max<u32>(4, rate / 8));
            LOG_INFO(Lib_VideoOut, "D1_FPS: real time at {}; trying {}", rate, higher);
            rate = higher;
            Apply(table, clock, rate);
            restart(now);
            real_since = now;
        }
    }
}

// D1 (Platinum Banner): D1_FPS_FAST_GUARD=2, real time without lowering the frame rate.
// Seen on the owner's PC (2026-11-29): in busy scenes the engine takes 10-15% fewer ticks than
// whatever rate is held (50 ran at 38, 36 at 32, 30 at 28, 26 at 22, 21 at 18). The shortfall
// follows the rate down, as stalls would cause, not a ceiling the PC cannot pass, so a guard that
// lowers the rate to what was achieved never catches it: both guards above walked the game down
// to their floor (20 frames a second here) while it still ran slow.
// This guard leaves the pacing alone: the cadence table keeps the setting, so the engine keeps
// trying for it. What follows the engine is the clock: the tick length (clock + 0x08) and the
// ticks a second (clock + 0x04) are set from the ticks actually taken in the last second, so the
// ticks taken times their length is one second of game time per second.
// D1_FPS_FLOOR=N (10..60, default 30) bounds the tick length: under N ticks a second the game
// slows down instead of taking longer steps.
void HoldFollow() {
    u32 floor_rate = Floor;
    if (const char* f = std::getenv("D1_FPS_FLOOR"); f != nullptr && *f != '\0') {
        floor_rate = static_cast<u32>(std::clamp(std::atoi(f), 10, 60));
    }
    int setting = g_setting.load();
    uintptr_t table = 0, clock = 0;
    while (table == 0 || clock == 0 || Read<u64>(table + 0x38) == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        table = CadenceTable();
        clock = ClockBlock();
    }
    u32 cadence = std::max(static_cast<u32>(setting), floor_rate);
    u32 clock_rate = cadence;
    Apply(table, clock, cadence);
    LOG_INFO(Lib_VideoOut, "D1_FPS: pacing {} (setting {}, the clock follows the engine, floor {})",
             cadence, setting, floor_rate);
    using Clock = std::chrono::steady_clock;
    struct Sample {
        Clock::time_point at;
        u32 ticks;
    };
    std::array<Sample, 5> ring; // the last second, a quarter apart; ring[4] is the newest
    const auto restart = [&](Clock::time_point now) { ring.fill({now, Read<u32>(clock + 0x0C)}); };
    const auto set_clock = [&](u32 n) {
        clock_rate = n;
        SetClockRate(clock, n);
    };
    restart(Clock::now());
    double ran_s = 0.0, behind_s = 0.0;
    u32 lowest = cadence;
    auto report_at = Clock::now();
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        table = CadenceTable();
        clock = ClockBlock();
        if (table == 0 || clock == 0) {
            continue;
        }
        const auto now = Clock::now();
        if (const int requested = g_setting.load(); requested != setting) {
            if (requested == 0) {
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS: live setting uncapped; the standard guard takes over");
                Hold();
                return;
            }
            setting = requested;
            cadence = std::max(static_cast<u32>(setting), floor_rate);
            Apply(table, clock, cadence);
            clock_rate = lowest = cadence;
            restart(now);
            LOG_INFO(Lib_VideoOut, "D1_FPS: live setting {} (pacing {})", setting, cadence);
            continue;
        }
        // A loading transition may set the pacing or the clock up again: put both back.
        if (Read<u64>(table + 0x38) != cadence ||
            Read<u64>(table + 0x40) != static_cast<u64>(1000000.0 / cadence + 0.5) ||
            Read<u32>(clock + 0x04) != clock_rate) {
            Apply(table, clock, cadence);
            clock_rate = cadence;
            restart(now);
            continue;
        }
        std::rotate(ring.begin(), ring.begin() + 1, ring.end());
        ring[4] = {now, Read<u32>(clock + 0x0C)};
        if (const double step = std::chrono::duration<double>(now - ring[3].at).count();
            step > 0.0 && step < 1.0 && ring[4].ticks > ring[3].ticks &&
            ring[4].ticks - ring[3].ticks < 1000) { // the counter restarts with a new activity
            const double game_step =
                (ring[4].ticks - ring[3].ticks) / static_cast<double>(clock_rate);
            ran_s += step;
            behind_s += step - game_step; // negative while the clock runs ahead
        }
        if (now - report_at >= std::chrono::seconds(30)) {
            if (ran_s > 1.0) {
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS: in {:.0f} s of play game time was {:+.2f} s from real time; "
                         "pacing {}, clock {} (lowest {})",
                         ran_s, -behind_s, cadence, clock_rate, lowest);
            }
            ran_s = behind_s = 0.0;
            lowest = clock_rate;
            report_at = now;
        }
        const double long_s = std::chrono::duration<double>(now - ring[0].at).count();
        if (long_s < 0.9) {
            continue; // the window is still filling
        }
        if (ring[4].ticks < ring[0].ticks) {
            restart(now); // the counter restarted
            continue;
        }
        const double achieved = (ring[4].ticks - ring[0].ticks) / long_s;
        u32 want = cadence;
        // The clock stands still in loading and menus: follow only while it runs.
        if (achieved >= 1.0 && achieved < 0.97 * cadence) {
            want = std::clamp(static_cast<u32>(achieved + 0.5), floor_rate, cadence);
        }
        // Two ticks of slack, so the clock does not change on every sample's rounding.
        if (want != clock_rate &&
            (want == cadence || want + 2 <= clock_rate || want >= clock_rate + 2)) {
            set_clock(want);
            lowest = std::min(lowest, want);
        }
    }
}

// The jump's hold boost (0x6F58A0, project-tiger-source notes/ps4-56578-frame-rate-2026-11-02.md):
// while jump is held, each tick adds curve(t) to the vertical velocity, t = ticks held / 15, the
// ticks held counted up to 15 (0x6F4605). A fresh press also arms a 10-tick buffer (0x6F3C9F). All
// of it assumes 30 ticks a second: at 60 the boost came twice as fast, and a 100-200 ms press
// jumped 15-19% higher than on PS4. At N ticks a second the detours count up to 15 N/30 and arm 10
// N/30, take t at the 30 Hz tick the moment falls in (floor(ticks x 30/N) / 15, so the curve is
// sampled as on PS4). Apply that boost once at each 30 Hz boundary: spreading it over subticks
// delays its position contribution and changes short holds. The takeoff impulse is kept.
constexpr u64 JumpTimeTakeoff = 0x6F5A32; // after vdivss xmm1, count, [15.0] (takeoff path)
constexpr u64 JumpTimeHeld = 0x6F5B04;    // the same, held path
constexpr std::array<u8, 6> JumpTimeSpan = {0x81, 0xCA, 0xFF, 0x03, 0x00, 0x00}; // or edx, 0x3ff
constexpr u64 JumpTakeoffAdd = 0x6F5A97; // xmm0 = curve(t); then xmm0 += takeoff impulse
constexpr std::array<u8, 5> JumpTakeoffSpan = {0xC5, 0xFA, 0x10, 0x4D,
                                               0x9C}; // vmovss xmm1,[rbp-0x64]
constexpr u64 JumpStore = 0x6F5AA0; // both paths store xmm0, the tick's boost, at [r14+0x34]
constexpr std::array<u8, 6> JumpStoreSpan = {0xC4, 0xC1, 0x7A, 0x11, 0x46, 0x34};
constexpr u64 JumpCount = 0x6F4619; // mov [r13+0x1c0], ecx: ecx = min(eax = ticks held, 15)
constexpr std::array<u8, 7> JumpCountSpan = {0x41, 0x89, 0x8D, 0xC0, 0x01, 0x00, 0x00};
constexpr u64 JumpBuffer =
    0x6F3CA9; // mov byte [rbx+0x1bc], 1, after a fresh press armed [rbx+0x1b8]
constexpr std::array<u8, 7> JumpBufferSpan = {0xC6, 0x83, 0xBC, 0x01, 0x00, 0x00, 0x01};

bool g_takeoff_scaled = false; // the jump runs on one game thread

// Tick constants written into the code (immediates) for N ticks a second, as ticks_at_30 x N/30.
// The airborne step (0x4DABB0) keeps the ground path while the ticks since leaving the ground are
// <= 4 (also 0x4DAC10): 133 ms on PS4. The controller's set-up (0x4D3BC0) starts the count at 16,
// outside that window, so it scales with it.
struct TickImmediate {
    u64 vaddr; // the immediate's own address
    u8 width;  // 1: a signed imm8; 4: an imm32
    s32 ticks_at_30;
    std::array<u8, 4> code; // the instruction's first bytes, checked before the first write
    u8 code_len;
};
constexpr std::array<TickImmediate, 3> TickImmediates = {{
    {0x4DABCB, 1, 4, {0x83, 0x7F, 0x50, 0x04}, 4},  // cmp dword [rdi+0x50], 4
    {0x4DAC1B, 1, 4, {0x83, 0x7F, 0x50, 0x04}, 4},  // the same, 0x4DAC10
    {0x4D3D61, 4, 16, {0xC7, 0x43, 0x50, 0x10}, 4}, // mov dword [rbx+0x50], 16
}};

float* SavedXmm(D1DetourRegisters* regs, int i) {
    // InstallD1Detour's trampoline saves ymm0-15 below the registers, 32-aligned, and restores
    // them.
    const uintptr_t area = (reinterpret_cast<uintptr_t>(regs) & ~uintptr_t{31}) - 16 * 32;
    return reinterpret_cast<float*>(area + i * 32);
}

float StepScale() {
    const uintptr_t clock = ClockBlock();
    const u32 n = clock != 0 ? Read<u32>(clock + 0x04) : 0;
    return n != 0 ? 30.0f / static_cast<float>(n) : 1.0f;
}

s32 Ticks(s32 ticks_at_30, float step) {
    return static_cast<s32>(std::lround(ticks_at_30 / step));
}

void PS4_SYSV_ABI ScaleJumpTime(D1DetourRegisters* regs, u64) {
    float* t = SavedXmm(regs, 1); // ticks held / 15
    const float step = StepScale();
    *t = std::floor(*t * 15.0f * step + 1e-3f) / 15.0f;
}

void PS4_SYSV_ABI CapJumpCount(D1DetourRegisters* regs, u64) {
    const s32 held = static_cast<s32>(regs->rax);
    regs->rcx = static_cast<u32>(std::min(held, Ticks(15, StepScale())));
}

void PS4_SYSV_ABI ArmJumpBuffer(D1DetourRegisters* regs, u64) {
    const uintptr_t controller = static_cast<uintptr_t>(regs->rbx);
    if (Read<u8>(controller + 0x1BC) == 0 && Read<s32>(controller + 0x1B8) == 10) { // a fresh press
        Write<s32>(controller + 0x1B8, Ticks(10, StepScale()));
    }
}

void PS4_SYSV_ABI ScaleTakeoffBoost(D1DetourRegisters* regs, u64) {
    // D1 56578: preserve the PS4 integrator's initial half-step. For constant gravity a jump
    // integrated at dt has a peak v^2/(2g) + v*dt/2. Advancing the launch velocity by
    // g*(dt30-dt)/2 restores that half-step at higher rates, without accumulating a new force
    // on every airborne tick. Read g from the same native globals as 0x4DAA60 (+0 * +0x10 on
    // ascent), not a measured height or a guessed gravity. Walking, ledge drops, and falls that
    // did not start with a jump never execute this takeoff-only path. At 30 this is exactly zero.
    const uintptr_t clock = ClockBlock();
    const u32 n = clock != 0 ? Read<u32>(clock + 0x04) : 0;
    const uintptr_t gravity = Pointer(0x2647D10, 0x14);
    if (n > 30 && gravity != 0) {
        const float gravity_scale = Read<float>(gravity + 0x10);
        // 0x6F5B88 multiplies the final boost by sqrt(gravity_scale), so account for it here.
        const float g = Read<float>(gravity) * std::sqrt(gravity_scale);
        if (std::isfinite(g) && g >= 0.0f) {
            *SavedXmm(regs, 0) += g * (1.0f / 30.0f - 1.0f / static_cast<float>(n)) * 0.5f;
        }
    }
    g_takeoff_scaled = true;
}

void PS4_SYSV_ABI ScaleHeldBoost(D1DetourRegisters* regs, u64) {
    if (g_takeoff_scaled) { // the takeoff path's curve part, already scaled
        g_takeoff_scaled = false;
        return;
    }
    // r13 is the native controller in 0x6F58A0; +0x1C0 is its held-tick count. The curve has
    // already been sampled at floor(held*30/N), so only its first subtick supplies the impulse.
    const uintptr_t clock = ClockBlock();
    const u32 n = clock != 0 ? Read<u32>(clock + 0x04) : 0;
    const s32 held = Read<s32>(static_cast<uintptr_t>(regs->r13) + 0x1C0);
    if (!JumpImpulseDue(held, n)) {
        *SavedXmm(regs, 0) = 0.0f;
    }
}

// D1: the 56578 fire gate compares whole elapsed ticks with XMM1's native interval.
// RBX + 0x1440 counts shots in this burst and the first shot bypasses the gate.
constexpr u64 WeaponGate = 0x6FEF7D;
constexpr std::array<u8, 6> WeaponGateSpan = {0x2B, 0x83, 0x34, 0x14, 0x00, 0x00};

void PS4_SYSV_ABI ScaleWeaponInterval(D1DetourRegisters* regs, u64) {
    const uintptr_t clock = ClockBlock();
    const u32 rate = clock != 0 ? Read<u32>(clock + 0x04) : 0;
    if (rate <= 30 || rate % 30 == 0) {
        return;
    }
    const s32 shots = Read<s32>(static_cast<uintptr_t>(regs->rbx) + 0x1440);
    float* interval = SavedXmm(regs, 1);
    *interval = WeaponInterval(*interval, rate, shots);
}

// D1: a grenade throw (0x37D250..0x380DE8, action_impl_grenade). RAX holds a time in ticks that is
// about to be stored in a byte.
struct ThrowSite {
    u64 vaddr;
    std::array<u8, 10> code;
    u8 code_len;
};
constexpr std::array<ThrowSite, 11> ThrowSites = {{
    // mov [r12+0x1E7], al: the start's length
    {0x37DA1E, {0x41, 0x88, 0x84, 0x24, 0xE7, 0x01, 0x00, 0x00}, 8},
    // the whole throw, from the animation, and the moments in it
    {0x37E2C4, {0x41, 0x88, 0x84, 0x24, 0xE9, 0x01, 0x00, 0x00}, 8},
    {0x37E2DC, {0x41, 0x88, 0x84, 0x24, 0xEB, 0x01, 0x00, 0x00}, 8},
    {0x37E2F4, {0x41, 0x88, 0x84, 0x24, 0xE8, 0x01, 0x00, 0x00}, 8},
    {0x37E317, {0x41, 0x88, 0x84, 0x24, 0xEA, 0x01, 0x00, 0x00}, 8},
    {0x37E339, {0x41, 0x88, 0x84, 0x24, 0xEC, 0x01, 0x00, 0x00}, 8},
    // the start's length by kind; 2 s for the whole throw where the animation says nothing
    {0x37E4D5, {0x41, 0x88, 0x84, 0x24, 0xE7, 0x01, 0x00, 0x00}, 8},
    {0x37E4E5, {0x41, 0x88, 0x84, 0x24, 0xE8, 0x01, 0x00, 0x00}, 8},
    {0x37E506, {0x41, 0x88, 0x84, 0x24, 0xE9, 0x01, 0x00, 0x00}, 8},
    // add eax, r14d; mov [r15+0x1ED], al
    {0x380493, {0x44, 0x01, 0xF0, 0x41, 0x88, 0x87, 0xED, 0x01, 0x00, 0x00}, 10},
    // xor ecx, ecx; test eax, eax; cmovns ecx, eax
    {0x38055E, {0x31, 0xC9, 0x85, 0xC0, 0x0F, 0x49, 0xC8}, 7},
}};
// movzx ecx, byte [r12+0x1E6]: the ticks of this update are about to be added to the throw's count
constexpr u64 ThrowCount = 0x3806D0;
constexpr std::array<u8, 9> ThrowCountSpan = {0x41, 0x0F, 0xB6, 0x8C, 0x24, 0xE6, 0x01, 0x00, 0x00};

void PS4_SYSV_ABI ScaleThrowTime(D1DetourRegisters* regs, u64) {
    if (const uintptr_t clock = ClockBlock(); clock != 0) {
        regs->rax =
            static_cast<u32>(TicksToSteps(static_cast<s32>(regs->rax), Read<u32>(clock + 0x04)));
    }
}

void PS4_SYSV_ABI CountThrowSteps(D1DetourRegisters* regs, u64) {
    if (const uintptr_t clock = ClockBlock(); clock != 0) {
        regs->rax = StepsPassed(Read<u32>(clock + 0x0C), static_cast<u32>(regs->rax),
                                Read<u32>(clock + 0x04));
    }
}

// Every site is checked first: a time in steps against a count in ticks would throw too early or
// never.
bool InstallThrowRule() {
    const auto is = [](u64 vaddr, const u8* code, size_t size) {
        return std::memcmp(reinterpret_cast<const void*>(MemoryPatcher::g_eboot_address + vaddr),
                           code, size) == 0;
    };
    if (!is(ThrowCount, ThrowCountSpan.data(), ThrowCountSpan.size())) {
        return false;
    }
    for (const auto& site : ThrowSites) {
        if (!is(site.vaddr, site.code.data(), site.code_len)) {
            return false;
        }
    }
    bool ok = InstallD1Detour(ThrowCount, ThrowCountSpan, CountThrowSteps);
    for (const auto& site : ThrowSites) {
        ok = ok && InstallD1Detour(site.vaddr, {site.code.data(), site.code_len}, ScaleThrowTime);
    }
    return ok;
}

void WriteTickImmediates(u32 n) {
    for (const auto& imm : TickImmediates) {
        const s32 ticks = std::max<s32>(1, Ticks(imm.ticks_at_30, 30.0f / static_cast<float>(n)));
        const uintptr_t at = MemoryPatcher::g_eboot_address + imm.vaddr;
        if (imm.width == 1) {
            Write<s8>(at, static_cast<s8>(std::min(ticks, 127)));
        } else {
            Write<s32>(at, ticks);
        }
    }
}

void FollowTickImmediates() {
    for (const auto& imm : TickImmediates) {
        const auto* start =
            reinterpret_cast<const u8*>(MemoryPatcher::g_eboot_address + imm.vaddr - 3);
        if (std::memcmp(start, imm.code.data(), imm.code_len) != 0) {
            LOG_ERROR(Lib_VideoOut,
                      "D1 rate rules: unexpected code at {:#x}; tick constants left alone",
                      imm.vaddr - 3);
            return;
        }
    }
    u32 written = 30;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const uintptr_t clock = ClockBlock();
        const u32 n = clock != 0 ? Read<u32>(clock + 0x04) : 0;
        if (n != 0 && n != written) {
            WriteTickImmediates(n);
            LOG_INFO(Lib_VideoOut, "D1 rate rules: tick constants for {} ticks a second", n);
            written = n;
        }
    }
}

// Render sizes wider than 2048 (experimental, project-tiger-source
// notes/ps4-56578-resolution-2026-11-03.md): 0x812800 builds a viewport from a view object's width
// [+0x4F6] and height [+0x4F8], and two of those objects stay 2048 wide when the game renders wider
// (d1-res-patch.py), so the picture stops at x = 2048 (and at y = 2048 at 4K). When the render size
// globals (0x18DCC58 / 0x18DCC5C) are larger, a width or height of exactly 2048 there is taken as
// the render width or height.
constexpr u64 ViewportFromView = 0x81280B; // movzx ecx, word [rdi+0x4f8]
constexpr std::array<u8, 7> ViewportFromViewSpan = {0x0F, 0xB7, 0x8F, 0xF8, 0x04, 0x00, 0x00};
constexpr u64 RenderWidth = 0x18DCC58;
constexpr u64 RenderHeight = 0x18DCC5C;

void PS4_SYSV_ABI WidenView(D1DetourRegisters* regs, u64) {
    const u16 width = Read<u16>(MemoryPatcher::g_eboot_address + RenderWidth);
    const u16 height = Read<u16>(MemoryPatcher::g_eboot_address + RenderHeight);
    const uintptr_t view = static_cast<uintptr_t>(regs->rdi);
    if (width > 2048 && Read<u16>(view + 0x4F6) == 2048) {
        Write<u16>(view + 0x4F6, width);
    }
    if (height > 2048 && Read<u16>(view + 0x4F8) == 2048) {
        Write<u16>(view + 0x4F8, height);
    }
}

void InstallWideViews() {
    if (!Core::IsSupportedD1Build()) {
        return;
    }
    if (Read<u16>(MemoryPatcher::g_eboot_address + RenderWidth) <= 2048 &&
        Read<u16>(MemoryPatcher::g_eboot_address + RenderHeight) <= 2048) {
        return; // only with a render-size patch larger than 2048
    }
    if (InstallD1Detour(ViewportFromView, ViewportFromViewSpan, WidenView)) {
        LOG_INFO(Lib_VideoOut, "D1 wide views: 2048-wide view objects follow the render width");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 wide views: the detour was refused");
    }
}

// The cloth solve (capes, robes) loads a constant 0.0333 s step at 0x7F2585 and 0x7F258F (56578;
// d1_frame_time.cpp has the same sites). It was written for the 30 Hz tick: at a held rate above 30
// each tick (one frame) still advanced the cloth by 1/30 s, so it ran at N/30 of real speed and
// broke. D1_CLOTH_FIX=0 turns this off. D1_INTERP installs its own detours on these two loads and
// this one is then skipped.
constexpr u64 ClothLoadA = 0x7F2585;
constexpr std::array<u8, 8> ClothSpanA = {0xC5, 0xFA, 0x10, 0x05, 0x03, 0xE2, 0xE6, 0x00};
constexpr u64 ClothLoadB = 0x7F258F;
constexpr std::array<u8, 8> ClothSpanB = {0xC5, 0xFA, 0x10, 0x05, 0xF9, 0xE1, 0xE6, 0x00};

void PS4_SYSV_ABI ClothStep(D1DetourRegisters* regs, u64) {
    const uintptr_t clock = ClockBlock();
    if (clock == 0) {
        return;
    }
    // The tick length (1/N s). Only a step shorter than the engine's own is written, so a held
    // rate of 30 or below keeps the game's value.
    const float h = Read<float>(clock + 0x08);
    float* xmm0 = SavedXmm(regs, 0);
    if (h > 0.001f && h < xmm0[0]) {
        xmm0[0] = h;
    }
}

void InstallClothFix() {
    if (const char* s = std::getenv("D1_CLOTH_FIX"); s != nullptr && std::strcmp(s, "0") == 0) {
        return;
    }
    if (D1FrameTime::Enabled()) {
        return;
    }
    if (InstallD1Detour(ClothLoadA, ClothSpanA, ClothStep, true) &&
        InstallD1Detour(ClothLoadB, ClothSpanB, ClothStep, true)) {
        LOG_INFO(Lib_VideoOut, "D1 cloth fix: the cloth step follows the held tick length");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 cloth fix: a cloth detour was refused");
    }
}

// The loading spinner (0x7E2CB0) takes a 30 Hz frame counter in xmm0 from two callers: the boot
// heartbeat (every 28 ms) and the main loop's overlay (every frame, so 2x at 60 and 4x at 120).
// It gets 30 a second of wall time instead. Both run with or without D1_INTERP.
constexpr u64 SpinnerDraw = 0x7E2CB0;
constexpr std::array<u8, 6> SpinnerSpan = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57};

void PS4_SYSV_ABI SpinnerPhase(D1DetourRegisters* regs, u64) {
    static std::mutex mutex;
    static std::chrono::steady_clock::time_point start{}, last{};
    const auto now = std::chrono::steady_clock::now();
    std::scoped_lock lock{mutex};
    if (now - last > std::chrono::seconds(1)) {
        start = now; // a new spinner
    }
    last = now;
    SavedXmm(regs, 0)[0] =
        static_cast<float>(std::chrono::duration<double>(now - start).count() * 30.0);
}

// The gamepad menu cursor's smoothing (0xA7E166) keeps the frame's dt at [rbp-0xA0] (capped at
// 0.034 s) and a per-30Hz-frame weight k at [rbp-0xC4], then applies it once per rendered frame.
// k is converted so the decay a second matches the stock 30 Hz.
constexpr u64 CursorDrag = 0xA7E166;
constexpr std::array<u8, 5> CursorDragSpan = {0xC5, 0xF9, 0x70, 0xE1, 0x01};

void PS4_SYSV_ABI CursorWeight(D1DetourRegisters* regs, u64) {
    const float dt = Read<float>(regs->rbp - 0xA0);
    const float k = Read<float>(regs->rbp - 0xC4);
    if (k > 0.0f && k < 1.0f && dt > 0.0f) {
        Write<float>(regs->rbp - 0xC4, 1.0f - std::pow(1.0f - k, std::min(dt, 0.034f) * 30.0f));
    }
}

void InstallRateRules() {
    if (!Core::IsSupportedD1Build()) {
        return; // some of these sites start with bytes any title could have
    }
    InstallClothFix();
    if (const char* s = std::getenv("D1_RATE_RULES"); s != nullptr && std::strcmp(s, "0") == 0) {
        return;
    }
    if (InstallD1Detour(SpinnerDraw, SpinnerSpan, SpinnerPhase)) {
        LOG_INFO(Lib_VideoOut, "D1 rate rules: the loading spinner runs at 30 Hz wall time");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 rate rules: the loading spinner detour was refused");
    }
    if (InstallD1Detour(CursorDrag, CursorDragSpan, CursorWeight)) {
        LOG_INFO(Lib_VideoOut, "D1 rate rules: menu cursor smoothing follows real time");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 rate rules: the menu cursor detour was refused");
    }
    std::thread(FollowTickImmediates).detach();
    if (InstallD1Detour(WeaponGate, WeaponGateSpan, ScaleWeaponInterval)) {
        LOG_INFO(Lib_VideoOut, "D1 rate rules: weapon interval rounding follows burst boundaries");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 rate rules: weapon interval detour was refused");
    }
    if (InstallThrowRule()) {
        LOG_INFO(Lib_VideoOut, "D1 rate rules: a grenade throw's times fit at any rate");
    } else {
        LOG_ERROR(Lib_VideoOut,
                  "D1 rate rules: the grenade throw rule was refused or is only partly in");
    }
    const bool ok = InstallD1Detour(JumpTimeTakeoff, JumpTimeSpan, ScaleJumpTime) &&
                    InstallD1Detour(JumpTimeHeld, JumpTimeSpan, ScaleJumpTime) &&
                    InstallD1Detour(JumpTakeoffAdd, JumpTakeoffSpan, ScaleTakeoffBoost) &&
                    InstallD1Detour(JumpStore, JumpStoreSpan, ScaleHeldBoost) &&
                    InstallD1Detour(JumpCount, JumpCountSpan, CapJumpCount) &&
                    InstallD1Detour(JumpBuffer, JumpBufferSpan, ArmJumpBuffer);
    if (ok) {
        LOG_INFO(Lib_VideoOut,
                 "D1 rate rules: the jump's hold boost follows the clock's ticks a second");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 rate rules: a jump detour was refused");
    }
}

// Engine clock continuity across live rate changes (#1744): the game's elapsed time is ticks x the
// current tick length, so a new rate moves time of day and running timers. d1_clock.h keeps what
// each stretch of ticks lasted; these hooks give the game that. On by default,
// D1_CLOCK_CONTINUITY=0 off.
constexpr u64 ClockReset = 0x591632; // vmovss [rbx+8], xmm0: the clock is set up
constexpr std::array<u8, 5> ClockResetSpan = {0xC5, 0xFA, 0x11, 0x43, 0x08};
constexpr u64 ClockSetTick = 0x591707; // mov rax,[rax]; mov [rax+0xc],edi
constexpr std::array<u8, 6> ClockSetTickSpan = {0x48, 0x8B, 0x00, 0x89, 0x78, 0x0C};
constexpr u64 ClockSeconds = 0x5916CD; // the vmulss of game_time_seconds()
constexpr std::array<u8, 5> ClockSecondsSpan = {0xC5, 0xFA, 0x59, 0x40, 0x08};
constexpr u64 WorldElapsed = 0x2A2F6F; // vroundss: xmm0 = an activity's elapsed periods
constexpr std::array<u8, 6> WorldElapsedSpan = {0xC4, 0xE3, 0x79, 0x0A, 0xC0, 0x01};

// The game's clock as its own helpers reach it: no validity probe, they run hundreds of times a
// frame.
uintptr_t EngineClock() {
    return static_cast<uintptr_t>(Read<u64>(MemoryPatcher::g_eboot_address + ClockPtr));
}

float TicksNow(float ticks) {
    const uintptr_t clock = EngineClock();
    return clock != 0 ? d1clock_ticks(&g_clock, reinterpret_cast<const void*>(clock), ticks)
                      : ticks;
}

void PS4_SYSV_ABI RestartClock(D1DetourRegisters* regs, u64 site) {
    std::scoped_lock lock{g_clock_mutex};
    d1clock_write_begin(&g_clock);
    d1clock_restart(&g_clock);
    // set_tick stores edi after this callback, outside the lock: store it here too, so that a rate
    // change in between starts from the new tick.
    if (const uintptr_t clock = EngineClock(); site == ClockSetTick && clock != 0) {
        Write<u32>(clock + 0x0C, static_cast<u32>(regs->rdi));
    }
    d1clock_write_end(&g_clock);
}

void PS4_SYSV_ABI GameSeconds(D1DetourRegisters* regs, u64) {
    *SavedXmm(regs, 0) = d1clock_now(&g_clock, reinterpret_cast<const void*>(regs->rax));
}

void PS4_SYSV_ABI WorldPeriods(D1DetourRegisters* regs, u64) {
    const float period_ms = Read<float>(regs->rbx + 0x18);
    const auto anchor = static_cast<s32>(regs->r15);
    double seconds;
    if (period_ms > 0.0f &&
        d1clock_span(&g_clock, anchor, static_cast<s32>(anchor + static_cast<s32>(regs->r14)),
                     &seconds)) {
        *SavedXmm(regs, 0) = static_cast<float>(seconds * 1000.0 / period_ms);
    }
}

// A site of d1_clock.h: xmm0 holds the ticks the game is about to turn into seconds.
void PS4_SYSV_ABI TicksSince(D1DetourRegisters* regs, u64) {
    float* ticks = SavedXmm(regs, 0);
    *ticks = TicksNow(*ticks);
}

void PS4_SYSV_ABI RoundTicksSince(D1DetourRegisters* regs, u64) {
    const auto ticks = static_cast<float>(static_cast<s32>(regs->rdi));
    regs->rdi = static_cast<u32>(std::lround(TicksNow(ticks)));
}

// The phases of d1_clock.h. The day one is turned back into ticks: the tail call multiplies.
void PS4_SYSV_ABI DayPhase(D1DetourRegisters* regs, u64) {
    const auto* clock = reinterpret_cast<const void*>(EngineClock());
    if (clock == nullptr) {
        return;
    }
    float* ticks = SavedXmm(regs, 0);
    const float period = d1clock_period(clock);
    const float own = *ticks * period;
    const float phase = d1clock_phase(&g_clock, clock, D1_CLOCK_DAY, own);
    if (phase != own && period > 0.0f) {
        *ticks = phase / period;
    }
}

void PS4_SYSV_ABI FramePhases(D1DetourRegisters* regs, u64) {
    const auto* clock = reinterpret_cast<const void*>(EngineClock());
    if (clock == nullptr) {
        return;
    }
    auto* record = reinterpret_cast<float*>(regs->rbx);
    record[3] = d1clock_phase(&g_clock, clock, D1_CLOCK_DAY, record[3]);
    record[4] = d1clock_phase(&g_clock, clock, 420.0, record[4]);
    float* second = SavedXmm(regs, 0);
    *second = d1clock_phase(&g_clock, clock, 1.0, *second);
}

void PS4_SYSV_ABI EffectSaw(D1DetourRegisters* regs, u64) {
    if (const auto* clock = reinterpret_cast<const void*>(EngineClock()); clock != nullptr) {
        regs->rax = static_cast<u32>(d1clock_saw(&g_clock, clock, static_cast<s32>(regs->rax),
                                                 Read<float>(regs->rbx + 0x48)));
    }
}

// Triggers at remainder 0. At all but the first and last, the dividend (rax) is the tick.
void PS4_SYSV_ABI PeriodicTrigger(D1DetourRegisters* regs, u64 site) {
    const auto* clock = reinterpret_cast<const void*>(EngineClock());
    if (clock == nullptr) {
        return;
    }
    const s32 tick = d1clock_tick(clock);
    const double dt = d1clock_period(clock);
    if (site == D1_CLOCK_TRIGGER_SITE) {
        const auto since = static_cast<s32>(regs->rbx);
        regs->rbx = static_cast<u32>(
            d1clock_trigger(&g_clock, since, tick - since, tick, Read<float>(regs->r14 + 0x48), 0));
        return;
    }
    const auto own = static_cast<s32>(regs->rax);
    if (site == D1_CLOCK_STAGGER_SITE) {
        regs->rax = static_cast<u32>(
            d1clock_trigger(&g_clock, own, 0, tick, D1_CLOCK_STAGGER_PERIOD, (own - tick) * dt));
        return;
    }
    const double period = site == D1_CLOCK_EVERY_SITE   ? Read<float>(regs->r12 + 0x3B0)
                          : site == D1_CLOCK_EMIT_LOCAL ? Read<float>(regs->r12 + regs->r13 + 0x60)
                                                        : *SavedXmm(regs, 0) * dt;
    regs->rax = static_cast<u32>(d1clock_trigger(&g_clock, own, 0, own, period, 0));
}

void PS4_SYSV_ABI ClipPhase(D1DetourRegisters* regs, u64) {
    if (const auto* clock = reinterpret_cast<const void*>(EngineClock()); clock != nullptr) {
        SavedXmm(regs, 1)[0] =
            d1clock_clip(&g_clock, clock, Read<s32>(regs->rbp - 0x3C), SavedXmm(regs, 0)[0]);
    }
}

// The target of the call or jmp rel32 at an eboot address, or 0.
u64 BranchTarget(u64 vaddr) {
    const uintptr_t at = MemoryPatcher::g_eboot_address + vaddr;
    const u8 opcode = Read<u8>(at);
    return opcode == 0xE8 || opcode == 0xE9 ? vaddr + 5 + Read<s32>(at + 1) : 0;
}

bool DetourBranch(u64 vaddr, D1DetourCallback callback) {
    std::array<u8, 5> span;
    std::memcpy(span.data(), reinterpret_cast<const void*>(MemoryPatcher::g_eboot_address + vaddr),
                span.size());
    return InstallD1Detour(vaddr, span, callback);
}

void InstallClockContinuity() {
    if (const char* s = std::getenv("D1_CLOCK_CONTINUITY");
        !Core::IsSupportedD1Build() || (s != nullptr && std::strcmp(s, "0") == 0)) {
        return;
    }
    const auto same = [](u64 vaddr, const u8* code, size_t size) {
        return std::memcmp(reinterpret_cast<const void*>(MemoryPatcher::g_eboot_address + vaddr),
                           code, size) == 0;
    };
    bool ok =
        same(ClockReset, ClockResetSpan.data(), ClockResetSpan.size()) &&
        same(ClockSetTick, ClockSetTickSpan.data(), ClockSetTickSpan.size()) &&
        same(ClockSeconds, ClockSecondsSpan.data(), ClockSecondsSpan.size()) &&
        same(WorldElapsed, WorldElapsedSpan.data(), WorldElapsedSpan.size()) &&
        BranchTarget(D1_CLOCK_MUL_THUNK) == D1_CLOCK_MUL &&
        BranchTarget(D1_CLOCK_ROUND_SITE) == D1_CLOCK_ROUND &&
        BranchTarget(D1_CLOCK_DAY_JMP) == D1_CLOCK_MUL_THUNK &&
        same(D1_CLOCK_FRAME_SITE, k_d1clock_frame_code, sizeof(k_d1clock_frame_code)) &&
        same(D1_CLOCK_SAW_SITE, k_d1clock_saw_code, sizeof(k_d1clock_saw_code)) &&
        same(D1_CLOCK_TRIGGER_SITE, k_d1clock_trigger_code, sizeof(k_d1clock_trigger_code)) &&
        same(D1_CLOCK_EMIT_LOCAL, k_d1clock_emit_local_code, sizeof(k_d1clock_emit_local_code)) &&
        same(D1_CLOCK_EVERY_SITE, k_d1clock_every_code, sizeof(k_d1clock_every_code)) &&
        same(D1_CLOCK_STAGGER_SITE, k_d1clock_emit_code, sizeof(k_d1clock_emit_code)) &&
        same(D1_CLOCK_CLIP_SITE, k_d1clock_clip_code, sizeof(k_d1clock_clip_code));
    for (const u32 site : k_d1clock_emit) {
        ok = ok && same(site, k_d1clock_emit_code, sizeof(k_d1clock_emit_code));
    }
    for (const u32 site : k_d1clock_since) {
        const u64 to = ok ? BranchTarget(site) : 0;
        ok = to == D1_CLOCK_MUL || to == D1_CLOCK_MUL_THUNK;
    }
    for (const auto& site : k_d1clock_inline) {
        ok = ok && same(site.va, site.code, site.len);
    }
    if (!ok) {
        LOG_ERROR(Lib_VideoOut, "D1 clock continuity: unexpected code; not installed");
        return;
    }
    ok = InstallD1Detour(ClockReset, ClockResetSpan, RestartClock) &&
         InstallD1Detour(ClockSetTick, ClockSetTickSpan, RestartClock) &&
         InstallD1Detour(ClockSeconds, ClockSecondsSpan, GameSeconds, true) &&
         InstallD1Detour(WorldElapsed, WorldElapsedSpan, WorldPeriods) &&
         DetourBranch(D1_CLOCK_ROUND_SITE, RoundTicksSince) &&
         DetourBranch(D1_CLOCK_DAY_JMP, DayPhase) &&
         InstallD1Detour(D1_CLOCK_FRAME_SITE, k_d1clock_frame_code, FramePhases) &&
         InstallD1Detour(D1_CLOCK_SAW_SITE, k_d1clock_saw_code, EffectSaw) &&
         InstallD1Detour(D1_CLOCK_TRIGGER_SITE, k_d1clock_trigger_code, PeriodicTrigger) &&
         InstallD1Detour(D1_CLOCK_EMIT_LOCAL, k_d1clock_emit_local_code, PeriodicTrigger) &&
         InstallD1Detour(D1_CLOCK_EVERY_SITE, k_d1clock_every_code, PeriodicTrigger) &&
         InstallD1Detour(D1_CLOCK_STAGGER_SITE, k_d1clock_emit_code, PeriodicTrigger) &&
         InstallD1Detour(D1_CLOCK_CLIP_SITE, k_d1clock_clip_code, ClipPhase);
    for (const u32 site : k_d1clock_emit) {
        ok = ok && InstallD1Detour(site, k_d1clock_emit_code, PeriodicTrigger);
    }
    for (const u32 site : k_d1clock_since) {
        ok = ok && DetourBranch(site, TicksSince);
    }
    for (const auto& site : k_d1clock_inline) {
        ok = ok && InstallD1Detour(site.va, {site.code, site.len}, TicksSince);
    }
    if (ok) {
        LOG_INFO(Lib_VideoOut, "D1 clock continuity: elapsed time stays put across rate changes "
                               "(D1_CLOCK_CONTINUITY=0 to leave it)");
    } else {
        LOG_ERROR(Lib_VideoOut, "D1 clock continuity: a detour was refused (partly installed)");
    }
}

} // namespace

void Install() {
    D1Video::Install();       // before wide-view checks and before any guest renderer allocations
    D1NativeVideo::Install(); // opt-in, exact decoded-content comparison before changing root
                              // arrays
    InstallRateRules();
    InstallWideViews();
    if (g_setting.load() < 0) {
        const char* s = std::getenv("D1_FPS");
        if (s != nullptr && *s != '\0' && D1FrameTime::Enabled()) {
            // D1_INTERP keeps the simulation at the patch's fixed rate; a live rate breaks
            // animations (they keep the tick length they started with).
            // D1_FPS=N then only caps how often frames are presented (PresentThread).
            const int n = std::atoi(s);
            if (n >= 10 && n <= 1000) {
                g_present_cap.store(static_cast<u32>(n));
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS={} caps presents; D1_INTERP keeps the fixed simulation rate", n);
            }
        } else if (s != nullptr && *s != '\0') {
            SetRate(std::atoi(s));
        }
    }
    if (g_setting.load() >= 0) {
        InstallClockContinuity(); // before the guest runs and before a guard changes the rate
        // D1 (Platinum Banner): the quicker guard for a fixed setting (see HoldFast).
        const char* fast = std::getenv("D1_FPS_FAST_GUARD");
        if (fast != nullptr && fast[0] == '2' && g_setting.load() > 0) {
            std::thread(HoldFollow).detach();
        } else if (fast != nullptr && fast[0] == '1' && g_setting.load() > 0) {
            std::thread(HoldFast).detach();
        } else {
            std::thread(Hold).detach();
        }
    }
}

// D1_FPS_SNAP=1: a held rate that is not a divisor of the display's refresh is shown as 2 and 3
// refresh periods in turn (60 on 144 Hz: 13.9 and 20.8 ms), which reads as stutter. The game's
// time stays real at any held rate, so a rate from 45 up moves to the nearest divisor of the
// refresh at or above it, within 25% (60 on 144 Hz becomes 72). Left alone: rates under 45 (a
// period of the frame is small), rates with no such divisor, and an unknown refresh.
static int SnapToRefresh(int fps) {
    const char* s = std::getenv("D1_FPS_SNAP");
    const int refresh = D1Qol::DisplayRefresh();
    if (s == nullptr || std::strcmp(s, "1") != 0 || fps < 45 || refresh <= fps) {
        return fps;
    }
    for (int k = refresh / fps; k >= 1; --k) {
        if (refresh % k == 0) {
            const int rate = refresh / k;
            if (rate * 4 > fps * 5) {
                break;
            }
            if (rate != fps) {
                LOG_INFO(Lib_VideoOut,
                         "D1_FPS_SNAP: {} is not a divisor of the {} Hz display; "
                         "holding {}",
                         fps, refresh, rate);
            }
            return rate;
        }
    }
    return fps;
}

void SetRate(int fps) {
    // D1: with D1_INTERP the simulation stays at the patch's fixed rate and only rendering goes
    // faster, so a Frame Rate choice (F10 or Settings -> Display) is kept but not applied: a live
    // rate breaks animations. Resolution choices are unaffected.
    if (D1FrameTime::Enabled()) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true)) {
            LOG_INFO(Lib_VideoOut, "D1 frame rate {} not applied: D1_INTERP keeps the fixed rate",
                     fps);
        }
        return;
    }
    if (fps == 0 || (fps >= 10 && fps <= 1000)) {
        g_setting.store(SnapToRefresh(fps));
    }
}

u32 PresentCap() {
    return g_present_cap.load(std::memory_order_relaxed);
}

u32 AppliedRate() {
    return g_applied.load(std::memory_order_relaxed);
}

void NoteFlip() {
    g_flips.fetch_add(1, std::memory_order_relaxed);
    if (D1PlayTrace::Enabled()) {
        D1PlayTrace::NoteFlip();
    }
}

u64 FlipCount() {
    return g_flips.load(std::memory_order_relaxed);
}

u32 VblankOverride() {
    // D1_FLIP_IMMEDIATE presents flips without waiting for a vblank, so the vblank keeps the
    // configured rate (the game times its loading and menu animations by it).
    if (const char* immediate = std::getenv("D1_FLIP_IMMEDIATE");
        (immediate != nullptr && std::strcmp(immediate, "1") == 0) || D1FrameTime::Enabled()) {
        return 0;
    }
    // The presenter starts before patches are installed. D1 Video needs headroom for every live
    // choice; its game cadence still limits presentation. D1_VIDEO=0 retains the env-only mode.
    const char* video = std::getenv("D1_VIDEO");
    // This runs before the executable is loaded, so it cannot check the build signature: it trusts
    // the title id alone (only a vblank rate; D1 Video's own Install checks the signature).
    if (Core::IsDestiny1Serial(MemoryPatcher::g_game_serial) &&
        !(video && std::strcmp(video, "0") == 0)) {
        return 500;
    }
    // The vblank at the target rate (500 uncapped): fast enough never to hold the rate back,
    // without running the presenter at 1000 Hz for nothing.
    const char* s = std::getenv("D1_FPS");
    if (s == nullptr || *s == '\0') {
        return 0;
    }
    const int n = std::atoi(s);
    return n == 0 ? 500 : static_cast<u32>(std::clamp(n, 60, 1000));
}

} // namespace Core::D1FrameRate
