// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <SDL3/SDL_events.h>
#include <fmt/format.h>
#include <imgui.h>

#include "common/elf_info.h"
#include "common/logging/log.h"
#include "core/d1_controls.h"
#include "core/d1_controls_rewrite.h"
#include "core/d1_hotkeys.h"
#include "core/d1_teleport.h"
#include "input/d1_pc_layout.h"
#include "input/input_handler.h"

namespace Core::D1Controls {
namespace {

inline constexpr const auto& Actions = ControlActions;
constexpr size_t SuperIndex = SuperActionIndex;

// The block the page writes in place of the keyboard lines it read.
constexpr std::string_view BlockMarker =
    "# Keyboard and mouse wheel (F10 > Controls rewrites this block)";

std::mutex state_mutex;
bool loaded = false;
std::filesystem::path config_path;
std::vector<std::string> other_lines; ///< every line the page does not edit, kept as written
size_t insert_at = 0;                 ///< where the keyboard block goes among them
std::array<std::vector<std::string>, Actions.size()> keys;
int capture_action = -1;      ///< the row waiting for a key (from Actions.size(): a shortcut)
int capture_slot = -1;        ///< the key it replaces (-1: adds one)
bool dirty = false;           ///< edits to write and apply on the event thread
bool restore = false;         ///< write the built-in PC layout on the event thread
bool confirm_restore = false; ///< two-click confirmation for restoring default keys
std::string notice;
std::chrono::steady_clock::time_point capture_end{};

std::string GameSerial() {
    return std::string(Common::ElfInfo::Instance().GameSerial());
}

bool IsKeyToken(const std::string& token) {
    return token != "unmapped" && Input::string_to_keyboard_key_map.contains(token);
}

bool IsKeyboardToken(const std::string& token) {
    return IsKeyToken(token) && token != "escape" && token.find("button") == std::string::npos &&
           !token.starts_with("mousewheel");
}

SDL_Keycode CodeOf(const std::string& token) {
    return IsKeyboardToken(token) ? Input::string_to_keyboard_key_map.at(token) : SDLK_UNKNOWN;
}

bool IsPanelShortcut(int action) {
    return action >= static_cast<int>(Actions.size()) &&
           D1Hotkeys::Shortcuts[action - Actions.size()].name == D1Hotkeys::Panel;
}

/// The value the panel shows and moves: its own two keys with their fallbacks applied.
std::string InForce(const D1Hotkeys::Lines& lines, std::string_view name) {
    if (name == D1Hotkeys::Panel) {
        return D1Hotkeys::PanelToken(lines, IsKeyboardToken);
    }
    if (name == D1Hotkeys::Teleport) {
        return D1Hotkeys::TeleportToken(lines, IsKeyboardToken);
    }
    return D1Hotkeys::ValueIn(lines, name);
}

/// The ini name of an SDL key (the first of its aliases), empty if the config has none.
std::string TokenOf(SDL_Keycode key) {
    static const std::map<u32, std::string> names = [] {
        std::map<u32, std::string> out;
        for (const auto& [name, code] : Input::string_to_keyboard_key_map) {
            if (name.find("button") == std::string::npos && name.find("mousewheel") != 0) {
                out.emplace(code, name);
            }
        }
        return out;
    }();
    const auto it = names.find(static_cast<u32>(key));
    return it == names.end() ? std::string{} : it->second;
}

std::string Pretty(const std::string& token) {
    static const std::map<std::string, std::string> names{
        {"space", "Space"},
        {"lshift", "L Shift"},
        {"rshift", "R Shift"},
        {"lctrl", "L Ctrl"},
        {"rctrl", "R Ctrl"},
        {"lalt", "L Alt"},
        {"ralt", "R Alt"},
        {"grave", "`"},
        {"tilde", "~"},
        {"minus", "-"},
        {"equals", "="},
        {"lbracket", "["},
        {"rbracket", "]"},
        {"backslash", "\\"},
        {"semicolon", ";"},
        {"apostrophe", "'"},
        {"comma", ","},
        {"period", "."},
        {"slash", "/"},
        {"pgup", "Page Up"},
        {"pgdown", "Page Down"},
        {"capslock", "Caps Lock"},
        {"backspace", "Backspace"},
        {"mousewheelup", "Wheel up"},
        {"mousewheeldown", "Wheel down"},
        {"leftbutton", "Left mouse"},
        {"rightbutton", "Right mouse"},
        {"middlebutton", "Middle mouse"},
        {"sidebuttonback", "Mouse 4"},
        {"sidebuttonforward", "Mouse 5"},
    };
    if (const auto it = names.find(token); it != names.end()) {
        return it->second;
    }
    if (token.size() > 2 && token.starts_with("kp")) {
        return "Num " + token.substr(2);
    }
    std::string out = token;
    out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
    return out;
}

/// An ini value ("lalt,f12") as shown on screen.
std::string PrettyKeys(const std::string& value) {
    if (value.empty() || value == "unmapped") {
        return "Not set";
    }
    std::string out;
    for (size_t start = 0; start < value.size();) {
        const size_t end = std::min(value.find(',', start), value.size());
        if (end > start) {
            out += (out.empty() ? "" : " + ") + Pretty(value.substr(start, end - start));
        }
        start = end + 1;
    }
    return out;
}

/// Reads the active config: the single-key lines of the actions above become the page's keys.
void Load() {
    loaded = true;
    confirm_restore = false;
    config_path = Input::D1ActiveInputConfigFile(GameSerial());
    other_lines.clear();
    for (auto& list : keys) {
        list.clear();
    }
    std::map<std::string, std::vector<std::string>> by_output;
    bool have_block = false;
    std::ifstream in(config_path);
    std::string raw;
    while (std::getline(in, raw)) {
        if (!raw.empty() && raw.back() == '\r') {
            raw.pop_back();
        }
        if (raw == BlockMarker) {
            continue; // written again on save
        }
        std::string line = raw.substr(0, raw.find('#'));
        line.erase(std::remove_if(line.begin(), line.end(),
                                  [](unsigned char c) { return std::isspace(c); }),
                   line.end());
        const size_t eq = line.find('=');
        if (eq != std::string::npos) {
            const std::string output = line.substr(0, eq);
            const std::string input = line.substr(eq + 1);
            const bool ours =
                std::any_of(Actions.begin(), Actions.end(), [&](const ControlAction& a) {
                    return a.outputs[1] == nullptr && output == a.outputs[0];
                });
            if (ours && IsKeyToken(input)) {
                if (!have_block) {
                    insert_at = other_lines.size();
                    have_block = true;
                }
                by_output[output].push_back(input);
                continue;
            }
        }
        other_lines.push_back(raw);
    }
    if (!have_block) {
        // after the file's opening comments
        insert_at = 0;
        while (insert_at < other_lines.size() && other_lines[insert_at].starts_with("#")) {
            ++insert_at;
        }
    }
    // A key on both L1 and R1 is the Super chord.
    auto& l1 = by_output["l1"];
    auto& r1 = by_output["r1"];
    for (auto it = l1.begin(); it != l1.end();) {
        const auto in_r1 = std::find(r1.begin(), r1.end(), *it);
        if (in_r1 != r1.end()) {
            keys[SuperIndex].push_back(*it);
            r1.erase(in_r1);
            it = l1.erase(it);
        } else {
            ++it;
        }
    }
    for (size_t i = 0; i < Actions.size(); ++i) {
        if (Actions[i].outputs[1] == nullptr) {
            keys[i] = by_output[Actions[i].outputs[0]];
        }
    }
}

bool Save() {
    const std::string text = RewriteControlsBlock(other_lines, insert_at, keys, BlockMarker);
    return WriteIniAtomic(config_path, text);
}

/// Event thread: write the edits and reload the bindings the input handler uses.
void Apply() {
    bool ok = true;
    if (restore) {
        ok = WriteIniAtomic(config_path, Input::D1PcLayout::Text);
    } else {
        ok = Save();
    }
    restore = dirty = false;
    if (!ok) {
        notice = "Could not write " + config_path.string();
        LOG_ERROR(Input, "D1 Controls: could not write {}", config_path.string());
        return;
    }
    Input::ParseInputConfig(GameSerial());
    Load();
    LOG_INFO(Input, "D1 Controls: bindings saved to {} and reloaded", config_path.string());
}

/// The active file is this game's own, not default.ini, which every game shares.
bool OwnFile() {
    return config_path.filename() != "default.ini";
}

/// Binding a key moves it: the hotkeys that had it are unmapped, and the notice names them.
void TakeFromShortcuts(const std::string& token, std::string_view keep) {
    // Hotkey lines are only written into the game's own file.
    const std::string lost = OwnFile() ? D1Hotkeys::TakeKey(other_lines, D1Hotkeys::Get(), token,
                                                            Pretty(token), keep, IsKeyboardToken)
                                       : D1Hotkeys::SharedKeyNotice(D1Hotkeys::Get(), token,
                                                                    Pretty(token), IsKeyboardToken);
    if (!lost.empty()) {
        notice += (notice.empty() ? "" : " ") + lost;
    }
}

void Bind(const std::string& token) {
    const size_t action = static_cast<size_t>(capture_action);
    notice.clear();
    for (size_t a = 0; a < Actions.size(); ++a) {
        auto& list = keys[a];
        const auto it = std::find(list.begin(), list.end(), token);
        const int index = static_cast<int>(it - list.begin());
        if (it == list.end() || (a == action && capture_slot == index)) {
            continue;
        }
        list.erase(it);
        if (a == action) {
            // already on this action: moved to the slot being set
            if (capture_slot > index) {
                --capture_slot;
            }
            continue;
        }
        notice = fmt::format("{} was moved from {}.", Pretty(token), Actions[a].label);
    }
    if (action >= Actions.size()) {
        const char* name = D1Hotkeys::Shortcuts[action - Actions.size()].name;
        TakeFromShortcuts(token, name);
        D1Hotkeys::SetLine(other_lines, name, token);
    } else {
        TakeFromShortcuts(token, {});
        auto& list = keys[action];
        if (capture_slot >= 0 && capture_slot < static_cast<int>(list.size())) {
            list[capture_slot] = token;
        } else if (std::find(list.begin(), list.end(), token) == list.end()) {
            list.push_back(token);
        }
    }
    dirty = true;
    capture_action = capture_slot = -1;
    capture_end = std::chrono::steady_clock::now();
}

bool JustCaptured() {
    // the key that ended a capture also reaches ImGui, which would press the focused key button
    return std::chrono::steady_clock::now() - capture_end < std::chrono::milliseconds(300);
}

/// The Shortcuts group of the table: one key per row, rebound like an action's.
void DrawShortcuts(const ImVec4& gold) {
    ImGui::TableNextRow(ImGuiTableRowFlags_None, 30.0f);
    ImGui::TableSetColumnIndex(0);
    ImGui::Dummy(ImVec2(0, 4));
    ImGui::TextColored(gold, "Shortcuts");
    if (!OwnFile()) {
        ImGui::TableSetColumnIndex(1);
        ImGui::Dummy(ImVec2(0, 4));
        ImGui::TextDisabled("Set in global.ini: every game shares default.ini.");
        return;
    }
    const auto lines = D1Hotkeys::Get();
    for (size_t i = 0; i < D1Hotkeys::Shortcuts.size(); ++i) {
        const auto& shortcut = D1Hotkeys::Shortcuts[i];
        if (shortcut.name == D1Hotkeys::Teleport && !D1Teleport::Enabled()) {
            continue;
        }
        const int action = static_cast<int>(Actions.size() + i);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::PushID(action);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(shortcut.label);
        ImGui::TableSetColumnIndex(1);
        const bool waiting = capture_action == action;
        if (waiting) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.93f, 0.74f, 0.33f, 0.70f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.07f, 1.0f));
        }
        const std::string name =
            waiting ? "Press a key..." : PrettyKeys(InForce(lines, shortcut.name));
        if (ImGui::Button(
                name.c_str(),
                ImVec2(std::max(54.0f, ImGui::CalcTextSize(name.c_str()).x + 20.0f), 0)) &&
            !JustCaptured()) {
            capture_action = action;
            capture_slot = -1;
            notice.clear();
        }
        if (waiting) {
            ImGui::PopStyleColor(2);
        }
        const bool removable = !IsPanelShortcut(action);
        if (removable && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
            D1Hotkeys::SetLine(other_lines, shortcut.name, "unmapped");
            capture_action = capture_slot = -1;
            dirty = true;
        }
        if (ImGui::IsItemHovered() && !waiting) {
            ImGui::SetTooltip(removable ? "Click to change, right-click to remove"
                                        : "Click to change");
        }
        ImGui::PopID();
    }
}

} // namespace

SDL_Keycode PanelKey() {
    return CodeOf(D1Hotkeys::PanelToken(D1Hotkeys::Get(), IsKeyboardToken));
}

SDL_Keycode TeleportKey() {
    return CodeOf(D1Hotkeys::TeleportToken(D1Hotkeys::Get(), IsKeyboardToken));
}

std::string KeyName(const char* hotkey) {
    return PrettyKeys(InForce(D1Hotkeys::Get(), hotkey));
}

void Draw() {
    std::lock_guard lock{state_mutex};
    if (!dirty && !restore && (!loaded || ImGui::IsWindowAppearing())) {
        Load();
    }
    constexpr ImVec4 Gold{0.93f, 0.74f, 0.33f, 1.0f};
    ImGui::TextDisabled("Click a key and press the new one. Esc cancels, right-click removes.");
    // room for a notice that wraps
    const float bottom = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y +
                         ImGui::CalcTextSize(notice.empty() ? " " : notice.c_str(), nullptr, false,
                                             ImGui::GetContentRegionAvail().x)
                             .y;
    constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX;
    if (ImGui::BeginTable("binds", 2, flags, ImVec2(0, -bottom))) {
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 200.0f);
        ImGui::TableSetupColumn("Keys", ImGuiTableColumnFlags_WidthStretch);
        const char* group = nullptr;
        for (size_t a = 0; a < Actions.size(); ++a) {
            if (!group || std::strcmp(group, Actions[a].group) != 0) {
                group = Actions[a].group;
                ImGui::TableNextRow(ImGuiTableRowFlags_None, 30.0f);
                ImGui::TableSetColumnIndex(0);
                ImGui::Dummy(ImVec2(0, 4));
                ImGui::TextColored(Gold, "%s", group);
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(static_cast<int>(a));
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(Actions[a].label);
            ImGui::TableSetColumnIndex(1);
            auto& list = keys[a];
            int remove = -1;
            for (size_t k = 0; k < list.size(); ++k) {
                ImGui::PushID(static_cast<int>(k));
                const bool waiting =
                    capture_action == static_cast<int>(a) && capture_slot == static_cast<int>(k);
                if (waiting) {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.93f, 0.74f, 0.33f, 0.70f));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.07f, 1.0f));
                }
                const std::string name = waiting ? "Press a key..." : Pretty(list[k]);
                if (ImGui::Button(
                        name.c_str(),
                        ImVec2(std::max(54.0f, ImGui::CalcTextSize(name.c_str()).x + 20.0f), 0)) &&
                    !JustCaptured()) {
                    capture_action = static_cast<int>(a);
                    capture_slot = static_cast<int>(k);
                    notice.clear();
                }
                if (waiting) {
                    ImGui::PopStyleColor(2);
                }
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    remove = static_cast<int>(k);
                }
                if (ImGui::IsItemHovered() && !waiting) {
                    ImGui::SetTooltip("Click to change, right-click to remove");
                }
                ImGui::PopID();
                ImGui::SameLine();
            }
            const bool adding = capture_action == static_cast<int>(a) && capture_slot == -1;
            if (adding) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.93f, 0.74f, 0.33f, 0.70f));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.05f, 0.05f, 0.07f, 1.0f));
            } else {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.6f, 0.62f, 0.68f, 1.0f));
            }
            if (ImGui::Button(adding ? "Press a key..." : "+ Add") && !JustCaptured()) {
                capture_action = static_cast<int>(a);
                capture_slot = -1;
                notice.clear();
            }
            ImGui::PopStyleColor(2);
            if (remove >= 0) {
                list.erase(list.begin() + remove);
                capture_action = capture_slot = -1;
                dirty = true;
            }
            ImGui::PopID();
        }
        DrawShortcuts(Gold);
        // The mouse buttons belong to the D1 mouse layer (not rebindable here).
        static constexpr std::array<std::array<const char*, 2>, 5> Mouse{{
            {"Fire / confirm", "Left mouse"},
            {"Aim / back", "Right mouse"},
            {"Right stick click (R3)", "Middle mouse"},
            {"Reload / interact", "Mouse 4"},
            {"Crouch", "Mouse 5"},
        }};
        ImGui::TableNextRow(ImGuiTableRowFlags_None, 30.0f);
        ImGui::TableSetColumnIndex(0);
        ImGui::Dummy(ImVec2(0, 4));
        ImGui::TextColored(Gold, "Mouse buttons (fixed)");
        for (const auto& [action, button] : Mouse) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(action);
            ImGui::TableSetColumnIndex(1);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", button);
        }
        ImGui::EndTable();
    }
    if (!notice.empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(Gold, "%s", notice.c_str());
        ImGui::PopTextWrapPos();
    } else {
        ImGui::TextDisabled("Saved to %s", config_path.filename().string().c_str());
    }
    if (Input::D1PcLayout::Enabled()) {
        if (!confirm_restore) {
            ImGui::SameLine(ImGui::GetContentRegionMax().x - 170.0f);
            if (ImGui::Button("Restore default keys", ImVec2(170, 0))) {
                confirm_restore = true;
            }
        } else {
            ImGui::SameLine(ImGui::GetContentRegionMax().x - 240.0f);
            if (ImGui::Button("Confirm restore?", ImVec2(145, 0))) {
                restore = true;
                confirm_restore = false;
                capture_action = capture_slot = -1;
                notice = "Default keys restored.";
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(85, 0))) {
                confirm_restore = false;
            }
        }
    }
}

bool ProcessEvent(const SDL_Event& event, bool panel_open) {
    std::lock_guard lock{state_mutex};
    if (dirty || restore) {
        Apply();
    }
    if (!panel_open || capture_action < 0) {
        capture_action = capture_slot = -1;
        return false;
    }
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        if (event.key.repeat) {
            return true;
        }
        if (event.key.key == SDLK_ESCAPE) {
            capture_action = capture_slot = -1;
            capture_end = std::chrono::steady_clock::now();
            return true;
        }
        if (event.key.key == PanelKey() && !IsPanelShortcut(capture_action)) {
            capture_action = capture_slot = -1;
            return false; // closes the panel
        }
        const std::string token = TokenOf(event.key.key);
        if (token.empty()) {
            notice = "That key cannot be bound.";
            return true;
        }
        Bind(token);
        Apply();
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (event.wheel.y != 0.0f) {
            if (capture_action >= static_cast<int>(Actions.size())) {
                notice = "That key cannot be bound."; // a shortcut takes a keyboard key
                return true;
            }
            Bind(event.wheel.y > 0.0f ? "mousewheelup" : "mousewheeldown");
            Apply();
        }
        return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        capture_action = capture_slot = -1; // a click elsewhere cancels
        return false;
    default:
        return false;
    }
}

} // namespace Core::D1Controls
