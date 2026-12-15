// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// Standalone: clang++ -std=c++20 -Isrc tests/test_d1_notice.cpp
#include <iostream>
#include <string>
#include "core/d1_notice.h"

namespace {
int checks = 0, failures = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        ++checks;                                                                                  \
        if (!(cond)) {                                                                             \
            ++failures;                                                                            \
            std::cerr << "FAIL line " << __LINE__ << ": " #cond "\n";                              \
        }                                                                                          \
    } while (0)
} // namespace

using namespace Core::D1Notice;

static void TestParse() {
    auto ok = Parse("v1\n1796352000\nBack in 20 minutes\n");
    CHECK(ok.status == ParseStatus::Ok);
    CHECK(ok.notice.start == 1796352000);
    CHECK(ok.notice.message == "Back in 20 minutes");
    // CRLF and no final newline.
    ok = Parse("v1\r\n0\r\nNo time given");
    CHECK(ok.status == ParseStatus::Ok && ok.notice.start == 0 &&
          ok.notice.message == "No time given");
    // Absent: empty and blank.
    CHECK(Parse("").status == ParseStatus::Absent);
    CHECK(Parse(" \r\n\n").status == ParseStatus::Absent);
    // Bad version.
    CHECK(Parse("v2\n0\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("V1\n0\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1 \n0\nhi\n").status == ParseStatus::Invalid);
    // Bad time.
    CHECK(Parse("v1\nsoon\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n-5\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n12.5\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n\nhi\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n12345678901234567890\nhi\n").status == ParseStatus::Invalid);
    // Message length: 200 bytes is the limit.
    CHECK(Parse("v1\n0\n" + std::string(200, 'a') + "\n").status == ParseStatus::Ok);
    CHECK(Parse("v1\n0\n" + std::string(201, 'a') + "\n").status == ParseStatus::Invalid);
    // Control characters, empty message, extra lines, missing lines.
    CHECK(Parse(std::string("v1\n0\nbad\ttab\n")).status == ParseStatus::Invalid);
    CHECK(Parse(std::string("v1\n0\nbad\x01") + "x\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n0\n\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n0\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n0\nhi\nsecond line\n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n0\nhi\n\n\n").status == ParseStatus::Ok);
    // One leading byte order mark is tolerated; a BOM-only file is absent; two are invalid.
    CHECK(Parse("\xEF\xBB\xBF"
                "v1\n0\nhi\n")
              .status == ParseStatus::Ok);
    CHECK(Parse("\xEF\xBB\xBF").status == ParseStatus::Absent);
    CHECK(Parse("\xEF\xBB\xBF\xEF\xBB\xBF"
                "v1\n0\nhi\n")
              .status == ParseStatus::Invalid);
    // A message of only spaces is invalid.
    CHECK(Parse("v1\n0\n    \n").status == ParseStatus::Invalid);
    CHECK(Parse("v1\n0\n a \n").status == ParseStatus::Ok);
    // UTF-8 is fine; the file as a whole is capped.
    CHECK(Parse("v1\n0\ncaf\xC3\xA9\n").status == ParseStatus::Ok);
    CHECK(Parse("v1\n0\nhi\n" + std::string(600, '\n')).status == ParseStatus::Invalid);
}

static void TestCountdown() {
    CHECK(CountdownText(0, 1000).empty());
    CHECK(CountdownText(2000, 1000) == "in 16 min");
    CHECK(CountdownText(1000 + 720, 1000) == "in 12 min");
    CHECK(CountdownText(1045, 1000) == "in 45 s");
    CHECK(CountdownText(1060, 1000) == "in 1 min");
    CHECK(CountdownText(1059, 1000) == "in 59 s");
    CHECK(CountdownText(1001, 1000) == "in 1 s");
    CHECK(CountdownText(1000, 1000) == "now");
    CHECK(CountdownText(1000, 1500) == "now"); // already started
    CHECK(CountdownText(1000 + 7500, 1000) == "in 2 h 5 min");
    CHECK(CountdownText(1000 + 7200, 1000) == "in 2 h");
}

static void TestVisible() {
    const Notice timed{10000, "x"};
    CHECK(Visible(timed, 0));
    CHECK(Visible(timed, 10000));
    CHECK(Visible(timed, 10000 + 299));
    CHECK(!Visible(timed, 10000 + 300)); // 5 minutes after the start it goes
    CHECK(!Visible(timed, 10000 + 3000));
    CHECK(Visible(Notice{0, "x"}, 99999999)); // no time: stays until the file goes
}

static void TestReminders() {
    const std::int64_t start = 100000;
    unsigned fired = 0;
    CHECK(DueReminder(start, start - 601, fired) == 0);   // 10:01 left
    CHECK(DueReminder(start, start - 600, fired) == 600); // exactly 10 min
    CHECK(DueReminder(start, start - 599, fired) == 0);   // only once
    CHECK(DueReminder(start, start - 301, fired) == 0);
    CHECK(DueReminder(start, start - 300, fired) == 300);
    CHECK(DueReminder(start, start - 300, fired) == 0);
    CHECK(DueReminder(start, start - 61, fired) == 0);
    CHECK(DueReminder(start, start - 60, fired) == 60);
    CHECK(DueReminder(start, start - 1, fired) == 0);
    CHECK(DueReminder(start, start, fired) == 0); // at the start: none
    CHECK(DueReminder(start, start + 10, fired) == 0);
    // A jump over two thresholds fires the nearer one only.
    fired = 0;
    CHECK(DueReminder(start, start - 250, fired) == 300);
    CHECK(DueReminder(start, start - 100, fired) == 0);
    CHECK(DueReminder(start, start - 50, fired) == 60);
    // No time: no reminders.
    fired = 0;
    CHECK(DueReminder(0, 5, fired) == 0);
}

static void TestTracker() {
    using Sv = std::optional<std::string_view>;
    const std::int64_t start = 100000;
    const std::string file = "v1\n100000\nUpdate\n";
    Tracker t;
    // No file: nothing.
    auto u = t.Step(std::nullopt, start - 1200);
    CHECK(!u.show && !u.announce && u.reminder == 0 && !u.log_invalid);
    // The file appears 20 minutes ahead: shown and announced once.
    u = t.Step(Sv(file), start - 1200);
    CHECK(u.show && u.announce && u.reminder == 0 && u.notice.message == "Update");
    u = t.Step(Sv(file), start - 1199);
    CHECK(u.show && !u.announce && u.reminder == 0);
    // Reminders at 10, 5 and 1 minutes, each once.
    u = t.Step(Sv(file), start - 600);
    CHECK(u.show && !u.announce && u.reminder == 600);
    u = t.Step(Sv(file), start - 599);
    CHECK(u.reminder == 0);
    u = t.Step(Sv(file), start - 300);
    CHECK(u.reminder == 300);
    u = t.Step(Sv(file), start - 60);
    CHECK(u.reminder == 60);
    u = t.Step(Sv(file), start);
    CHECK(u.show && u.reminder == 0);
    // 5 minutes after the start the banner goes, and the same file does not come back.
    u = t.Step(Sv(file), start + 299);
    CHECK(u.show);
    u = t.Step(Sv(file), start + 300);
    CHECK(!u.show && !u.announce);
    u = t.Step(Sv(file), start + 301);
    CHECK(!u.show && !u.announce);
    // A changed time is announced again.
    u = t.Step(Sv("v1\n100900\nUpdate\n"), start + 302);
    CHECK(u.show && u.announce);
    // A changed message too, and the file being removed hides the banner.
    u = t.Step(Sv("v1\n100900\nUpdate, later\n"), start + 303);
    CHECK(u.show && u.announce);
    u = t.Step(std::nullopt, start + 304);
    CHECK(!u.show && !u.announce);
    u = t.Step(Sv(""), start + 305);
    CHECK(!u.show);
    // The same notice written again after removal is announced again.
    u = t.Step(Sv("v1\n100900\nUpdate, later\n"), start + 306);
    CHECK(u.show && u.announce);
}

static void TestTrackerEdges() {
    using Sv = std::optional<std::string_view>;
    // Appears with 3 minutes left: announced, no 10 or 5 minute toast, the 1 minute one still
    // comes.
    Tracker t;
    auto u = t.Step(Sv("v1\n1000\nSoon\n"), 1000 - 180);
    CHECK(u.announce && u.reminder == 0);
    u = t.Step(Sv("v1\n1000\nSoon\n"), 1000 - 100);
    CHECK(u.reminder == 0);
    u = t.Step(Sv("v1\n1000\nSoon\n"), 1000 - 60);
    CHECK(u.reminder == 60);
    // Already expired when first seen: not shown, not announced.
    Tracker late;
    u = late.Step(Sv("v1\n1000\nOld\n"), 1000 + 4000);
    CHECK(!u.show && !u.announce);
    // A notice with no time: shown, announced once, never a reminder.
    Tracker untimed;
    u = untimed.Step(Sv("v1\n0\nMaintenance tonight\n"), 5);
    CHECK(u.show && u.announce);
    u = untimed.Step(Sv("v1\n0\nMaintenance tonight\n"), 999999);
    CHECK(u.show && !u.announce && u.reminder == 0);
    // Invalid files: no banner, logged once per distinct content.
    Tracker bad;
    u = bad.Step(Sv("v9\n0\nhi\n"), 5);
    CHECK(!u.show && u.log_invalid);
    u = bad.Step(Sv("v9\n0\nhi\n"), 6);
    CHECK(!u.show && !u.log_invalid);
    u = bad.Step(Sv("v1\nxx\nhi\n"), 7);
    CHECK(!u.show && u.log_invalid);
    // A good file replaces an invalid one.
    u = bad.Step(Sv("v1\n0\nhi\n"), 8);
    CHECK(u.show && u.announce && !u.log_invalid);
    // Valid then invalid: the banner goes.
    u = bad.Step(Sv("v1\n0\n" + std::string(300, 'z') + "\n"), 9);
    CHECK(!u.show && u.log_invalid);
}

static void TestDebounce() {
    const std::optional<std::string> good = std::string("v1\n0\nhi\n");
    const std::optional<std::string> bad = std::string("v1\nxx\nhi\n");
    const std::optional<std::string> empty = std::string("");
    const std::optional<std::string> missing;
    Debounce d;
    CHECK(d.Accept(good));
    CHECK(!d.Accept(missing)); // one missing read is held back
    CHECK(d.Accept(good));     // and the count restarts
    CHECK(!d.Accept(bad));     // one invalid read is held back too
    CHECK(d.Accept(good));
    CHECK(!d.Accept(bad));
    CHECK(d.Accept(bad)); // two in a row are published
    CHECK(d.Accept(missing));
    CHECK(d.Accept(good));
    CHECK(d.Accept(empty)); // an emptied file is not held back
    CHECK(d.Accept(empty));
}

static void TestTrackerCaching() {
    using Sv = std::optional<std::string_view>;
    Tracker t;
    const std::string file = "v1\n5000\nHello\n";
    const Update* first = &t.Step(Sv(file), 4000);
    CHECK(first->announce && first->show);
    // The same content again: the same result without a new parse (no announce, no log).
    for (int i = 0; i < 5; ++i) {
        const Update& u = t.Step(Sv(std::string_view(file)), 4001 + i);
        CHECK(u.show && !u.announce && !u.log_invalid && u.notice.message == "Hello");
    }
    const std::string bad = "nope";
    CHECK(t.Step(Sv(bad), 4010).log_invalid);
    for (int i = 0; i < 3; ++i) {
        CHECK(!t.Step(Sv(bad), 4011 + i).log_invalid);
    }
}

int main() {
    TestParse();
    TestDebounce();
    TestTrackerCaching();
    TestCountdown();
    TestVisible();
    TestReminders();
    TestTracker();
    TestTrackerEdges();
    std::cout << "D1 notice: " << checks << " checks, " << failures
              << " failed: " << (failures == 0 ? "PASS" : "FAIL") << "\n";
    return failures == 0 ? 0 : 1;
}
