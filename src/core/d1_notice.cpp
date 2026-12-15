// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1: shows the server maintenance notice that the launcher writes to D1_NOTICE_FILE (format and
// rules in d1_notice.h and d1/README.md). A background thread reads the file once a second; the
// render thread only copies the last read, so no file I/O happens per frame.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <imgui.h>

#include "common/logging/log.h"
#include "core/d1_notice.h"
#include "imgui/notifications_layer.h"

namespace Core::D1Notice {
namespace {

struct Shared {
    std::mutex mutex;
    std::optional<std::string> content; // nullopt: the file is missing
};

Shared& SharedState() {
    static Shared* state = new Shared; // read by a thread that never ends: never destroyed
    return *state;
}

const std::string& FilePath() {
    static const std::string path = [] {
        const char* v = std::getenv("D1_NOTICE_FILE");
        return std::string(v ? v : "");
    }();
    return path;
}

void PollLoop(std::string path) {
    int misses = 0;
    for (;;) {
        std::error_code ec;
        std::optional<std::string> read;
        if (std::filesystem::exists(path, ec) && !ec) {
            std::ifstream in(path, std::ios::binary);
            if (in) {
                std::string buffer(MaxFileBytes + 1, '\0');
                in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
                buffer.resize(static_cast<size_t>(in.gcount()));
                read = std::move(buffer);
            }
        }
        // A replace-by-rename can make the file unreadable for a moment: only two polls in a row
        // without it remove the notice.
        if (read) {
            misses = 0;
        } else if (++misses < 2) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }
        {
            auto& s = SharedState();
            std::lock_guard lock{s.mutex};
            s.content = std::move(read);
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

Tracker tracker;
Update current;
std::int64_t current_now = 0;

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string Line(const Notice& notice, std::int64_t now) {
    std::string text = notice.message;
    const std::string countdown = CountdownText(notice.start, now);
    if (!countdown.empty()) {
        text += " (" + countdown + ")";
    }
    return text;
}

void Toast(const std::string& text) {
    shadNotifications::QueueNotification(text, 8.0f, shadNotifications::position::TopRight);
}

void Step() {
    const std::string& path = FilePath();
    if (path.empty()) {
        return;
    }
    static std::once_flag started;
    std::call_once(started, [&] { std::thread(PollLoop, path).detach(); });
    std::optional<std::string> content;
    {
        auto& s = SharedState();
        std::lock_guard lock{s.mutex};
        content = s.content;
    }
    current_now = NowSeconds();
    current = tracker.Step(content ? std::optional<std::string_view>(*content) : std::nullopt,
                           current_now);
    if (current.log_invalid) {
        LOG_WARNING(Config, "D1 notice: ignoring {}: not a valid v1 notice file", path);
    }
    if (current.announce) {
        Toast("Server maintenance: " + Line(current.notice, current_now));
    } else if (current.reminder > 0) {
        Toast("Server maintenance " + CountdownText(current.notice.start, current_now) + ": " +
              current.notice.message);
    }
}

} // namespace

void Draw() {
    Step();
    if (!current.show) {
        return;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float width = std::min(io.DisplaySize.x * 0.6f, 640.0f);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, 14.0f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.93f, 0.74f, 0.33f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f);
    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("D1 Maintenance Notice", nullptr, flags)) {
        ImGui::TextColored(ImVec4(0.93f, 0.74f, 0.33f, 1.0f), "Server maintenance");
        const std::string countdown = CountdownText(current.notice.start, current_now);
        if (!countdown.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1.0f), "%s", countdown.c_str());
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(current.notice.message.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void DrawPanelLine() {
    if (!current.show) {
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4(0.93f, 0.74f, 0.33f, 1.0f), "Server maintenance: %s",
                       Line(current.notice, current_now).c_str());
    ImGui::PopTextWrapPos();
}

} // namespace Core::D1Notice
