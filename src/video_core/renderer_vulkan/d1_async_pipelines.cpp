// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common/logging/log.h"
#include "common/thread.h"
#include "video_core/renderer_vulkan/d1_async_pipelines.h"

namespace Vulkan::D1AsyncPipelines {

namespace {

u32 EnvU32(const char* name, u32 fallback) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') {
        return fallback;
    }
    const long parsed = std::strtol(v, nullptr, 10);
    return parsed > 0 ? static_cast<u32>(parsed) : fallback;
}

class Pool {
public:
    ~Pool() {
        {
            std::lock_guard lock{mutex};
            stop = true;
        }
        work_cv.notify_all();
        for (auto& thread : threads) {
            thread.join();
        }
    }

    void Submit(std::function<void()> job) {
        {
            std::lock_guard lock{mutex};
            if (threads.empty()) {
                const u32 default_threads =
                    std::max(1U, std::min(4U, std::thread::hardware_concurrency() / 4));
                const u32 count = EnvU32("D1_ASYNC_PIPELINES_THREADS", default_threads);
                for (u32 i = 0; i < count; ++i) {
                    threads.emplace_back([this, i] { Run(i); });
                }
            }
            jobs.push_back(std::move(job));
            ++pending;
        }
        work_cv.notify_one();
    }

    void Drain() {
        std::unique_lock lock{mutex};
        idle_cv.wait(lock, [this] { return pending == 0; });
    }

private:
    void Run(u32 index) {
        const std::string name = "D1PipelineBuild" + std::to_string(index);
        Common::SetCurrentThreadName(name.c_str());
        Common::SetCurrentThreadPriority(Common::ThreadPriority::Low);
        std::unique_lock lock{mutex};
        while (true) {
            work_cv.wait(lock, [this] { return stop || !jobs.empty(); });
            if (jobs.empty()) {
                return;
            }
            auto job = std::move(jobs.front());
            jobs.pop_front();
            lock.unlock();
            job();
            job = nullptr;
            lock.lock();
            if (--pending == 0) {
                idle_cv.notify_all();
            }
        }
    }

    std::mutex mutex;
    std::condition_variable work_cv;
    std::condition_variable idle_cv;
    std::deque<std::function<void()>> jobs;
    std::vector<std::thread> threads;
    u32 pending{};
    bool stop{};
};

Pool& GetPool() {
    static Pool pool;
    return pool;
}

std::atomic<u64> left_out{};
std::atomic<s64> last_log_ms{};

} // namespace

bool Enabled() {
    static const bool on = [] {
        const char* v = std::getenv("D1_ASYNC_PIPELINES");
        return v && v[0] == '1';
    }();
    return on;
}

u32 WaitMs() {
    static const u32 ms = [] {
        const char* v = std::getenv("D1_ASYNC_PIPELINES_WAIT_MS");
        return (v && v[0] != '\0') ? static_cast<u32>(std::max(0L, std::strtol(v, nullptr, 10)))
                                   : 2U;
    }();
    return ms;
}

void Submit(std::function<void()> job) {
    GetPool().Submit(std::move(job));
}

void Drain() {
    GetPool().Drain();
}

void NoteLeftOut() {
    const u64 total = ++left_out;
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
    s64 last = last_log_ms.load(std::memory_order_relaxed);
    if (now - last >= 10000 &&
        last_log_ms.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
        LOG_INFO(Render_Vulkan, "D1 async pipelines: {} draws left out so far", total);
    }
}

} // namespace Vulkan::D1AsyncPipelines
