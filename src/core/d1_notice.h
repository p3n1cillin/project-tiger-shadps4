// SPDX-FileCopyrightText: Copyright 2026 Project Tiger contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// D1: the server maintenance notice (D1_NOTICE_FILE). Pure logic only: parsing the file, the
// countdown text, and which toast reminders are due. The banner, the file poll and the toasts are
// in d1_notice.cpp. File format (UTF-8, written atomically by the launcher):
//   line 1: v1
//   line 2: unix time in seconds (UTC) at which maintenance starts, or 0 for a notice with no time
//   line 3: the message, at most 200 bytes, one line, no control characters

#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace Core::D1Notice {

constexpr size_t MaxMessageBytes = 200;
constexpr size_t MaxFileBytes = 512;
/// How long a notice stays up after its start time has passed.
constexpr std::int64_t ShowAfterStartSeconds = 5 * 60;
/// Seconds before the start at which a reminder toast is queued, smallest first.
constexpr std::int64_t ReminderSeconds[3] = {60, 5 * 60, 10 * 60};

struct Notice {
    std::int64_t start = 0; // unix seconds; 0 = no time
    std::string message;
    bool operator==(const Notice&) const = default;
};

enum class ParseStatus { Absent, Ok, Invalid };

struct Parsed {
    ParseStatus status = ParseStatus::Absent;
    Notice notice;
};

namespace Detail {
inline std::string_view TakeLine(std::string_view& rest) {
    const size_t end = rest.find('\n');
    std::string_view line = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{} : rest.substr(end + 1);
    if (!line.empty() && line.back() == '\r') {
        line.remove_suffix(1);
    }
    return line;
}
} // namespace Detail

/// Parses the file's content. Empty (or only white space) is Absent; anything that is not exactly
/// the v1 format is Invalid.
inline Parsed Parse(std::string_view content) {
    Parsed result;
    if (content.substr(0, 3) == "\xEF\xBB\xBF") {
        content.remove_prefix(3); // one UTF-8 byte order mark
    }
    if (content.find_first_not_of(" \t\r\n") == std::string_view::npos) {
        return result; // Absent
    }
    result.status = ParseStatus::Invalid;
    if (content.size() > MaxFileBytes) {
        return result;
    }
    std::string_view rest = content;
    if (Detail::TakeLine(rest) != "v1") {
        return result;
    }
    const std::string_view time = Detail::TakeLine(rest);
    if (time.empty() || time.size() > 18 ||
        time.find_first_not_of("0123456789") != std::string_view::npos) {
        return result;
    }
    std::int64_t start = 0;
    if (std::from_chars(time.data(), time.data() + time.size(), start).ec != std::errc{}) {
        return result;
    }
    const std::string_view message = Detail::TakeLine(rest);
    if (message.find_first_not_of(' ') == std::string_view::npos ||
        message.size() > MaxMessageBytes) {
        return result;
    }
    for (const char c : message) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7F) {
            return result;
        }
    }
    // Nothing but blank lines may follow.
    if (rest.find_first_not_of("\r\n") != std::string_view::npos) {
        return result;
    }
    result.status = ParseStatus::Ok;
    result.notice = {start, std::string(message)};
    return result;
}

/// "in 2 h 5 min", "in 12 min", "in 45 s", or "now" (also after the start). Empty for no time.
inline std::string CountdownText(std::int64_t start, std::int64_t now) {
    if (start <= 0) {
        return {};
    }
    const std::int64_t left = start - now;
    if (left <= 0) {
        return "now";
    }
    if (left < 60) {
        return "in " + std::to_string(left) + " s";
    }
    const std::int64_t minutes = left / 60;
    if (minutes < 60) {
        return "in " + std::to_string(minutes) + " min";
    }
    std::string text = "in " + std::to_string(minutes / 60) + " h";
    if (minutes % 60 != 0) {
        text += " " + std::to_string(minutes % 60) + " min";
    }
    return text;
}

/// Whether the banner is shown: always for a notice with no time, otherwise until 5 minutes after
/// the start.
inline bool Visible(const Notice& notice, std::int64_t now) {
    return notice.start <= 0 || now < notice.start + ShowAfterStartSeconds;
}

/// The reminder due now (10 min, 5 min or 1 min before the start), as its length in seconds, or 0.
/// `fired` is one bit per ReminderSeconds entry; a reminder fires once, and one that fires also
/// marks the longer ones as done (a notice that appears with 3 minutes left gets no 10 or 5 min
/// toast).
inline std::int64_t DueReminder(std::int64_t start, std::int64_t now, unsigned& fired) {
    const std::int64_t left = start - now;
    if (start <= 0 || left <= 0) {
        return 0;
    }
    for (unsigned i = 0; i < 3; ++i) {
        if (left <= ReminderSeconds[i]) {
            if (fired & (1u << i)) {
                return 0;
            }
            for (unsigned j = i; j < 3; ++j) {
                fired |= 1u << j; // this one and the longer ones
            }
            return ReminderSeconds[i];
        }
    }
    return 0;
}

/// What the banner and toasts should do this frame.
struct Update {
    bool show = false;         // the banner is up
    bool announce = false;     // queue a toast: the notice appeared or its text or time changed
    std::int64_t reminder = 0; // queue a reminder toast for this many seconds before the start
    bool log_invalid = false;  // the file is new and invalid: log it once
    Notice notice;
};

/// Decides, for the poll thread, which reads to publish. A read that is missing or invalid is
/// kept back once (the previous content stays), because a replace-by-rename can leave the file
/// unreadable or half seen for a moment; two in a row are published.
class Debounce {
public:
    bool Accept(const std::optional<std::string>& read) {
        if (read && Parse(*read).status != ParseStatus::Invalid) {
            misses_ = 0;
            return true;
        }
        return ++misses_ >= 2;
    }

private:
    int misses_ = 0;
};

/// Follows the file's content from poll to poll. `content` is nullopt when the file is missing.
/// Nothing is parsed or allocated while the content is unchanged.
class Tracker {
public:
    /// The returned reference is valid until the next Step.
    const Update& Step(const std::optional<std::string_view>& content, std::int64_t now) {
        update_.announce = false;
        update_.reminder = 0;
        update_.log_invalid = false;
        const bool same = seen_ && content.has_value() == last_content_.has_value() &&
                          (!content || *content == *last_content_);
        if (!same) {
            seen_ = true;
            if (content) {
                last_content_ = std::string(*content);
            } else {
                last_content_.reset();
            }
            Parsed parsed;
            if (content) {
                parsed = Parse(*content);
            }
            update_.log_invalid = parsed.status == ParseStatus::Invalid;
            if (parsed.status != ParseStatus::Ok) {
                current_.reset();
            } else if (!current_ || *current_ != parsed.notice) {
                current_ = parsed.notice;
                update_.notice = parsed.notice;
                fired_ = 0;
                // Reminders for times that are already behind are covered by the announcement.
                for (unsigned i = 0; i < 3; ++i) {
                    if (current_->start > 0 && current_->start - now <= ReminderSeconds[i]) {
                        fired_ |= 1u << i;
                    }
                }
                announce_pending_ = true;
            }
        }
        update_.show = false;
        if (current_) {
            update_.show = Visible(*current_, now);
            if (announce_pending_) {
                update_.announce = update_.show;
                announce_pending_ = false;
            } else if (update_.show) {
                update_.reminder = DueReminder(current_->start, now, fired_);
            }
        }
        return update_;
    }

private:
    Update update_;
    std::optional<Notice> current_;
    std::optional<std::string> last_content_;
    bool seen_ = false;
    bool announce_pending_ = false;
    unsigned fired_ = 0;
};

} // namespace Core::D1Notice

namespace Core::D1Notice {

/// Once a frame from the render thread: follows D1_NOTICE_FILE (read by a background thread, once a
/// second), queues the toasts, and draws the banner at the top centre. Inert when it is unset.
void Draw();

/// One wrapped line for the F10 panel's header while a notice is up; nothing otherwise.
void DrawPanelLine();

} // namespace Core::D1Notice
