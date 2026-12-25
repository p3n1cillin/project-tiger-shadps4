// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1: pure helpers for the F10 panel's Tester tab: the "Mark this moment" line (D1_MARK_FILE), the
// position text, the check on the item manager URL (D1_ITEMS_URL), and the request and result files
// of "Report a problem" (D1_REPORT_REQUEST, D1_REPORT_RESULT).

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

// ---- "Report a problem": the request and result files shared with the launcher ----

/// The text as the inside of a JSON string (no quotes): `"` `\` and control characters escaped.
inline std::string JsonEscape(std::string_view text) {
    std::string out;
    for (const char c : text) {
        const auto u = static_cast<unsigned char>(c);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (u < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", u);
                out += buf;
            } else {
                out += c;
            }
        }
    }
    return out;
}

/// The request file's content: one JSON object, UTF-8, no BOM, no trailing newline. The note takes
/// the same filter and limit as the mark note. The position is null unless all three coordinates
/// are finite.
inline std::string FormatReportRequest(std::int64_t unix_ms,
                                       const std::optional<Position>& position,
                                       std::string_view note, bool screenshot_requested) {
    std::string json = "{\"schema\":1,\"requested_unix_ms\":" + std::to_string(unix_ms) +
                       ",\"note\":\"" + JsonEscape(SanitizeNote(note)) + "\",\"position\":";
    bool finite = position.has_value();
    if (position) {
        for (const float v : *position) {
            finite = finite && std::isfinite(v);
        }
    }
    if (finite) {
        json += '[' + FormatCoordinate((*position)[0]) + ',' + FormatCoordinate((*position)[1]) +
                ',' + FormatCoordinate((*position)[2]) + ']';
    } else {
        json += "null";
    }
    json += ",\"screenshot_requested\":";
    json += screenshot_requested ? "true" : "false";
    json += '}';
    return json;
}

struct ReportResult {
    std::int64_t requested_unix_ms = 0;
    bool ok = false;
    std::string id;
    std::string message; // printable ASCII, at most MaxResultMessageChars
};

constexpr size_t MaxResultMessageChars = 160;

namespace Detail {

inline void SkipSpace(std::string_view s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
}

inline int HexValue(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/// Reads a JSON string at s[i] (which must be `"`). Anything outside printable ASCII, including
/// non-ASCII text and \u escapes, becomes '?', since the panel font cannot show it.
inline bool ParseString(std::string_view s, size_t& i, std::string& out) {
    out.clear();
    if (i >= s.size() || s[i] != '"') {
        return false;
    }
    ++i;
    while (i < s.size()) {
        const char c = s[i++];
        if (c == '"') {
            return true;
        }
        if (c != '\\') {
            const auto u = static_cast<unsigned char>(c);
            if (u < 0x20) {
                return false;
            }
            out += (u <= 0x7E) ? c : '?';
            continue;
        }
        if (i >= s.size()) {
            return false;
        }
        const char e = s[i++];
        switch (e) {
        case '"':
        case '\\':
        case '/':
            out += e;
            break;
        case 'b':
        case 'f':
        case 'n':
        case 'r':
        case 't':
            out += ' ';
            break;
        case 'u': {
            if (i + 4 > s.size()) {
                return false;
            }
            int code = 0;
            for (int k = 0; k < 4; ++k) {
                const int h = HexValue(s[i + k]);
                if (h < 0) {
                    return false;
                }
                code = code * 16 + h;
            }
            i += 4;
            out += (code >= 0x20 && code <= 0x7E) ? static_cast<char>(code) : '?';
            break;
        }
        default:
            return false;
        }
    }
    return false; // unterminated: a file that is still being written
}

} // namespace Detail

/// Parses the launcher's result file: a flat JSON object with schema 1, requested_unix_ms and ok
/// (id and message are optional). Returns nothing for anything incomplete or malformed, so the
/// caller keeps waiting.
inline std::optional<ReportResult> ParseReportResult(std::string_view json) {
    size_t i = 0;
    if (json.size() >= 3 && json.substr(0, 3) == "\xEF\xBB\xBF") {
        i = 3;
    }
    Detail::SkipSpace(json, i);
    if (i >= json.size() || json[i] != '{') {
        return std::nullopt;
    }
    ++i;
    ReportResult result;
    bool have_schema = false, have_ms = false, have_ok = false;
    Detail::SkipSpace(json, i);
    if (i < json.size() && json[i] == '}') {
        return std::nullopt;
    }
    while (true) {
        std::string key;
        Detail::SkipSpace(json, i);
        if (!Detail::ParseString(json, i, key)) {
            return std::nullopt;
        }
        Detail::SkipSpace(json, i);
        if (i >= json.size() || json[i] != ':') {
            return std::nullopt;
        }
        ++i;
        Detail::SkipSpace(json, i);
        if (i >= json.size()) {
            return std::nullopt;
        }
        if (json[i] == '"') {
            std::string value;
            if (!Detail::ParseString(json, i, value)) {
                return std::nullopt;
            }
            if (key == "id") {
                result.id = value.substr(0, 32);
            } else if (key == "message") {
                result.message = value.substr(0, MaxResultMessageChars);
            }
        } else if (json.substr(i, 4) == "true" || json.substr(i, 5) == "false" ||
                   json.substr(i, 4) == "null") {
            const bool is_true = json.substr(i, 4) == "true";
            const bool is_bool = is_true || json[i] == 'f';
            i += is_true ? 4 : (json[i] == 'f' ? 5 : 4);
            if (key == "ok" && is_bool) { // null is not an answer
                result.ok = is_true;
                have_ok = true;
            }
        } else if (json[i] == '-' || (json[i] >= '0' && json[i] <= '9')) {
            const size_t start = i;
            if (json[i] == '-') {
                ++i;
            }
            const size_t digits_start = i;
            std::int64_t n = 0;
            while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
                const int d = json[i] - '0';
                if (n > (INT64_MAX - d) / 10) {
                    return std::nullopt;
                }
                n = n * 10 + d;
                ++i;
            }
            if (i == digits_start || i >= json.size() || json[i] == '.' || json[i] == 'e' ||
                json[i] == 'E') {
                return std::nullopt; // no digits, truncated, or not an integer
            }
            if (json[start] == '-') {
                n = -n;
            }
            if (key == "schema") {
                if (n != 1) {
                    return std::nullopt;
                }
                have_schema = true;
            } else if (key == "requested_unix_ms") {
                result.requested_unix_ms = n;
                have_ms = true;
            }
        } else {
            return std::nullopt;
        }
        Detail::SkipSpace(json, i);
        if (i >= json.size()) {
            return std::nullopt;
        }
        if (json[i] == ',') {
            ++i;
            continue;
        }
        if (json[i] == '}') {
            break;
        }
        return std::nullopt;
    }
    if (!have_schema || !have_ms || !have_ok) {
        return std::nullopt;
    }
    return result;
}

/// Whether a result answers the request sent at `requested_unix_ms`. The launcher answers with 0
/// when it could not read the request's timestamp: that counts as the answer to the latest request.
inline bool ReportResultMatches(const ReportResult& result, std::int64_t requested_unix_ms) {
    return result.requested_unix_ms == requested_unix_ms || result.requested_unix_ms == 0;
}

/// The status line for a result: "Report sent: R-..." or "Report not sent: <message>".
inline std::string FormatReportStatus(const ReportResult& result) {
    if (result.ok) {
        return "Report sent: " + result.id;
    }
    return "Report not sent: " +
           (result.message.empty() ? std::string("unknown reason") : result.message);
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
