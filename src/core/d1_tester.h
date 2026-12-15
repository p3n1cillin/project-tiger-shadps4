// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1: pure helpers for the F10 panel's Tester tab: the "Mark this moment" line (D1_MARK_FILE), the
// position text, and the check on the item manager URL (D1_ITEMS_URL).

#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace Core::D1Tester {

constexpr size_t MaxNoteChars = 120;

/// The note as written to the mark file: printable ASCII only (tabs, newlines and anything else are
/// dropped), trimmed, at most 120 characters.
inline std::string SanitizeNote(std::string_view note) {
    std::string out;
    for (const char c : note) {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u <= 0x7E) {
            out += c;
        }
    }
    const size_t first = out.find_first_not_of(' ');
    if (first == std::string::npos) {
        return {};
    }
    out.erase(0, first);
    if (out.size() > MaxNoteChars) {
        out.resize(MaxNoteChars);
    }
    out.erase(out.find_last_not_of(' ') + 1);
    return out;
}

using Position = std::array<float, 3>;

inline std::string FormatCoordinate(float v) {
    if (!std::isfinite(v)) {
        return {};
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(v));
    return buf;
}

/// One line for the mark file, with its LF: `v1<TAB>unix_ms<TAB>x<TAB>y<TAB>z<TAB>note`. The
/// position fields are empty when the position could not be read.
inline std::string FormatMarkLine(std::int64_t unix_ms, const std::optional<Position>& position,
                                  std::string_view note) {
    std::string line = "v1\t" + std::to_string(unix_ms);
    for (size_t i = 0; i < 3; ++i) {
        line += '\t';
        if (position) {
            line += FormatCoordinate((*position)[i]);
        }
    }
    line += '\t';
    line += SanitizeNote(note);
    line += '\n';
    return line;
}

/// The position as copied to the clipboard: "x, y, z" in metres, three decimals.
inline std::string FormatPosition(const Position& position) {
    return FormatCoordinate(position[0]) + ", " + FormatCoordinate(position[1]) + ", " +
           FormatCoordinate(position[2]);
}

/// True for `http://127.0.0.1:<port>` or `http://localhost:<port>`, optionally followed by a path,
/// query or fragment. The port is checked so that `http://127.0.0.1:80@other.host/` (whose host is
/// `other.host`) is refused; control characters, spaces and over-long values are refused too.
inline bool IsLocalItemsUrl(std::string_view url) {
    constexpr std::string_view prefixes[] = {"http://127.0.0.1:", "http://localhost:"};
    if (url.size() > 512) {
        return false;
    }
    for (const char c : url) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u >= 0x7F) {
            return false;
        }
    }
    for (const std::string_view prefix : prefixes) {
        if (url.substr(0, prefix.size()) != prefix) {
            continue;
        }
        const std::string_view rest = url.substr(prefix.size());
        size_t digits = 0;
        while (digits < rest.size() && rest[digits] >= '0' && rest[digits] <= '9') {
            ++digits;
        }
        // A port of 1 to 65535 without leading zeros.
        if (digits == 0 || digits > 5 || rest[0] == '0') {
            return false;
        }
        int port = 0;
        for (size_t i = 0; i < digits; ++i) {
            port = port * 10 + (rest[i] - '0');
        }
        if (port < 1 || port > 65535) {
            return false;
        }
        return digits == rest.size() || rest[digits] == '/' || rest[digits] == '?' ||
               rest[digits] == '#';
    }
    return false;
}

} // namespace Core::D1Tester
