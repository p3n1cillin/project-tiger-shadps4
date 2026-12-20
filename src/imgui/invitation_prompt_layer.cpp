// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include "common/types.h"
#include "core/emulator_settings.h"
#include "core/libraries/np/np_handler/np_handler.h"
#include "imgui/imgui_layer.h"
#include "imgui/invitation_prompt_layer.h"
#include "imgui/shadnet_notifications_layer.h"

namespace ImGui::InvitationPrompt {

namespace {

enum class State {
    Waiting,  // shown, awaiting user choice
    InFlight, // Accept/Decline running on a worker thread; buttons disabled
};

struct Prompt {
    s32 user_id;
    std::string invitation_id;
    std::string session_id;
    std::string from_npid;
    State state = State::Waiting;
    double since = 0.0; // ImGui time it was first drawn
};

constexpr std::size_t kMaxPrompts = 4; // oldest dropped beyond this
constexpr float kHoldSeconds = 0.6f;   // hold a key or Share/Back this long to answer
constexpr double kShownSeconds = 60.0; // then it goes, unanswered, as a console's notification does

std::mutex g_mutex;
std::deque<Prompt> g_prompts;

float g_answer_held_secs = 0.0f;

class InvitationPromptUI final : public ImGui::Layer {
public:
    void Draw() override;
    bool ShouldKeepDrawing() override {
        std::lock_guard lock(g_mutex);
        return !g_prompts.empty();
    }
};

InvitationPromptUI g_layer;

void SetState(const std::string& invitation_id, State state) {
    std::lock_guard lock(g_mutex);
    for (auto& p : g_prompts) {
        if (p.invitation_id == invitation_id) {
            p.state = state;
        }
    }
}

void Remove(const std::string& invitation_id) {
    std::lock_guard lock(g_mutex);
    g_prompts.erase(
        std::remove_if(g_prompts.begin(), g_prompts.end(),
                       [&](const Prompt& p) { return p.invitation_id == invitation_id; }),
        g_prompts.end());
}

// Accept/Decline hit the shadNet server (blocking HTTP inside NpHandler), so they run on a
// detached worker thread rather than the render thread. The prompt is marked InFlight until the
// worker finishes, then removed,the outcome is surfaced as a shadNet toast.
void RunAccept(Prompt prompt) {
    SetState(prompt.invitation_id, State::InFlight);
    std::thread([prompt = std::move(prompt)] {
        const bool ok = Libraries::Np::NpHandler::GetInstance().AcceptSessionInvitation(
            prompt.user_id, prompt.invitation_id);
        Remove(prompt.invitation_id);
        if (!ok) {
            ImGui::ShadNetNotify::Push(ImGui::ShadNetNotify::Kind::Info,
                                       "Could not accept " + prompt.from_npid +
                                           "'s invitation (expired or already used)");
        }
    }).detach();
}

void RunDecline(Prompt prompt) {
    SetState(prompt.invitation_id, State::InFlight);
    std::thread([prompt = std::move(prompt)] {
        Libraries::Np::NpHandler::GetInstance().DeclineSessionInvitation(prompt.user_id,
                                                                         prompt.invitation_id);
        Remove(prompt.invitation_id);
    }).detach();
}

} // namespace

void Push(s32 user_id, std::string invitation_id, std::string session_id, std::string from_npid) {
    std::lock_guard lock(g_mutex);
    // A re-sent invite replaces the older prompt rather than stacking a duplicate.
    g_prompts.erase(
        std::remove_if(g_prompts.begin(), g_prompts.end(),
                       [&](const Prompt& p) { return p.invitation_id == invitation_id; }),
        g_prompts.end());
    g_prompts.push_back(
        {user_id, std::move(invitation_id), std::move(session_id), std::move(from_npid)});
    while (g_prompts.size() > kMaxPrompts) {
        g_prompts.pop_front();
    }
}

void Dismiss(const std::string& invitation_id) {
    Remove(invitation_id);
}

void Register() {
    ImGui::Layer::AddLayer(&g_layer);
}

void Unregister() {
    ImGui::Layer::RemoveLayer(&g_layer);
}

// The console's part only: a notification in the corner. What follows an accepted invitation (the
// fireteam, or the question whether to leave the current activity) is the game's own dialog.
void InvitationPromptUI::Draw() {
    Prompt prompt;
    {
        std::lock_guard lock(g_mutex);
        const double now = ImGui::GetTime();
        while (!g_prompts.empty()) {
            auto& p = g_prompts.front();
            if (p.since == 0.0) {
                p.since = now;
            }
            if (p.state == State::InFlight || now - p.since < kShownSeconds) {
                break;
            }
            g_prompts.pop_front();
        }
        if (g_prompts.empty()) {
            g_answer_held_secs = 0.0f;
            return;
        }
        prompt = g_prompts.front();
    }

    const bool yes = ImGui::IsKeyDown(ImGuiKey_Y) || ImGui::IsKeyDown(ImGuiKey_GamepadBack);
    if (yes != ImGui::IsKeyDown(ImGuiKey_N) && prompt.state == State::Waiting) {
        const float before = g_answer_held_secs;
        g_answer_held_secs += ImGui::GetIO().DeltaTime;
        if (before < kHoldSeconds && g_answer_held_secs >= kHoldSeconds) {
            yes ? RunAccept(prompt) : RunDecline(prompt);
        }
    } else {
        g_answer_held_secs = 0.0f;
    }

    const auto& io = ImGui::GetIO();
    const float scale = io.DisplaySize.y / 1080.0f;
    ImGui::SetNextWindowPos(ImVec2(40.0f * scale, 40.0f * scale), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(480.0f * scale, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.85f);
    if (ImGui::Begin("##invitation_prompts", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(prompt.from_npid.c_str());
        ImGui::TextUnformatted("invited you to a fireteam.");
        ImGui::TextDisabled("%s", prompt.state == State::InFlight
                                      ? "Joining..."
                                      : "Hold Y to join, N to ignore (controller: hold Share)");
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

} // namespace ImGui::InvitationPrompt
