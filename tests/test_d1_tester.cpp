// SPDX-FileCopyrightText: Copyright 2026 D1 Reimagined contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// Standalone: clang++ -std=c++20 -Isrc tests/test_d1_tester.cpp
#include <cmath>
#include <iostream>
#include <string>
#include "core/d1_tester.h"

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

using namespace Core::D1Tester;

int main() {
    // Mark line with a position.
    const Position at{12.5f, -3.25f, 100.0f};
    CHECK(FormatMarkLine(1796352000123, at, "bad spawn") ==
          "v1\t1796352000123\t12.500\t-3.250\t100.000\tbad spawn\n");
    // No position: three empty fields.
    CHECK(FormatMarkLine(5, std::nullopt, "x") == "v1\t5\t\t\t\tx\n");
    CHECK(FormatMarkLine(5, std::nullopt, "") == "v1\t5\t\t\t\t\n");
    // A non-finite coordinate is an empty field, not "nan".
    CHECK(FormatMarkLine(5, Position{std::nanf(""), 1.0f, INFINITY}, "") == "v1\t5\t\t1.000\t\t\n");
    // Tabs, newlines and non-ASCII are stripped from the note.
    CHECK(SanitizeNote("a\tb\r\nc\xC3\xA9") == "abc");
    CHECK(SanitizeNote("  padded  ") == "padded");
    CHECK(SanitizeNote("\t\n").empty());
    CHECK(FormatMarkLine(1, std::nullopt, "one\ttwo\nthree") == "v1\t1\t\t\t\tonetwothree\n");
    // At most 120 characters.
    CHECK(SanitizeNote(std::string(120, 'a')).size() == 120);
    CHECK(SanitizeNote(std::string(500, 'a')).size() == 120);
    // The line always has exactly 5 tabs and one LF at the end, whatever the note holds.
    const std::string line = FormatMarkLine(7, at, "x\ty\tz\n\n");
    int tabs = 0, lfs = 0;
    for (const char c : line) {
        tabs += c == '\t';
        lfs += c == '\n';
    }
    CHECK(tabs == 5 && lfs == 1 && line.back() == '\n');
    // Position text.
    CHECK(FormatPosition(at) == "12.500, -3.250, 100.000");

    // The item manager URL.
    CHECK(IsLocalItemsUrl("http://127.0.0.1:8080"));
    CHECK(IsLocalItemsUrl("http://127.0.0.1:8080/items?x=1#top"));
    CHECK(IsLocalItemsUrl("http://localhost:31316/"));
    CHECK(!IsLocalItemsUrl(""));
    CHECK(!IsLocalItemsUrl("https://127.0.0.1:8080/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1/"));                 // no port
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:/"));                // empty port
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:80@evil.example/")); // the host would be evil.example
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:80.evil.example/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:123456/"));
    CHECK(IsLocalItemsUrl("http://127.0.0.1:1/"));
    CHECK(IsLocalItemsUrl("http://127.0.0.1:65535/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:65536/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:99999/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:0/"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:08080/"));
    CHECK(!IsLocalItemsUrl("http://localhost:0"));
    CHECK(!IsLocalItemsUrl("http://localhost.evil.example:80/"));
    CHECK(!IsLocalItemsUrl("http://example.com/"));
    CHECK(!IsLocalItemsUrl("file:///C:/Windows/System32/calc.exe"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:8080/a b"));
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:8080/\r\nx"));
    CHECK(!IsLocalItemsUrl("HTTP://127.0.0.1:8080/")); // exact prefix only
    CHECK(!IsLocalItemsUrl("http://127.0.0.1:8080/" + std::string(600, 'a')));

    std::cout << "D1 tester: " << checks << " checks, " << failures
              << " failed: " << (failures == 0 ? "PASS" : "FAIL") << "\n";
    return failures == 0 ? 0 : 1;
}
