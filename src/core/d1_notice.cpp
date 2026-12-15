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
    unsigned generation = 0;            // counts publishes, so the render thread copies only news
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
    Debounce debounce;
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
        // A replace-by-rename can leave the file unreadable or half seen for a moment: a single
        // missing or invalid read keeps the previous content.
        if (debounce.Accept(read)) {
            auto& s = SharedState();
            std::lock_guard lock{s.mutex};
            if (s.content != read) {
                s.content = std::move(read);
                ++s.generation;
            }
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

Tracker tracker;
Update current; // a copy of the tracker's last update, taken only when something changes
bool show = false;
std::int64_t current_now = 0;
std::optional<std::string> content; // the last published content
unsigned seen_generation = ~0u;
// Text for the banner, rebuilt at most once a second (and when the notice changes).
std::string countdown_text, panel_text;
std::int64_t text_now = -1;
Notice text_notice;

std::int64_t NowSeconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void RebuildText() {
    countdown_text = CountdownText(current.notice.start, current_now);
    panel_text = current.notice.message;
    if (!countdown_text.empty()) {
        panel_text += " (" + countdown_text + ")";
    }
    text_now = current_now;
    text_notice = current.notice;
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
    {
        auto& s = SharedState();
        std::lock_guard lock{s.mutex};
        if (s.generation != seen_generation) {
            seen_generation = s.generation;
            content = s.content;
        }
    }
    current_now = NowSeconds();
    const Update& update = tracker.Step(
        content ? std::optional<std::string_view>(*content) : std::nullopt, current_now);
    show = update.show;
    if (update.log_invalid) {
        LOG_WARNING(Config, "D1 notice: ignoring {}: not a valid v1 notice file", path);
    }
    if (!show) {
        return;
    }
    if (current.notice != update.notice) {
        current.notice = update.notice;
    }
    if (text_now != current_now || text_notice != current.notice) {
        RebuildText();
    }
    if (update.announce) {
        Toast("Server maintenance: " + panel_text);
    } else if (update.reminder > 0) {
        Toast("Server maintenance " + countdown_text + ": " + current.notice.message);
    }
}

} // namespace

void Draw() {
    Step();
    if (!show) {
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
        if (!countdown_text.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1.0f), "%s", countdown_text.c_str());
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
    if (!show) {
        return;
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(ImVec4(0.93f, 0.74f, 0.33f, 1.0f), "Server maintenance: %s",
                       panel_text.c_str());
    ImGui::PopTextWrapPos();
}

} // namespace Core::D1Notice
