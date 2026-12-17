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

    // The report request.
    CHECK(FormatReportRequest(1796352000123, at, "it broke", true) ==
          "{\"schema\":1,\"requested_unix_ms\":1796352000123,\"note\":\"it broke\","
          "\"position\":[12.500,-3.250,100.000],\"screenshot_requested\":true}");
    CHECK(FormatReportRequest(5, std::nullopt, "", false) ==
          "{\"schema\":1,\"requested_unix_ms\":5,\"note\":\"\",\"position\":null,"
          "\"screenshot_requested\":false}");
    // A non-finite coordinate makes the whole position null, never invalid JSON.
    CHECK(FormatReportRequest(5, Position{1.0f, std::nanf(""), 2.0f}, "", false)
              .find("\"position\":null") != std::string::npos);
    // Quotes and backslashes are escaped; tabs, newlines and non-ASCII are dropped first.
    CHECK(FormatReportRequest(1, std::nullopt, "say \"hi\" C:\\x\t\n\xC3\xA9", false) ==
          "{\"schema\":1,\"requested_unix_ms\":1,\"note\":\"say \\\"hi\\\" C:\\\\x\","
          "\"position\":null,\"screenshot_requested\":false}");
    // The note is capped like the mark note.
    CHECK(FormatReportRequest(1, std::nullopt, std::string(500, 'a'), false).size() ==
          FormatReportRequest(1, std::nullopt, "", false).size() + 120);
    CHECK(JsonEscape("a\"b\\c\x01") == "a\\\"b\\\\c\\u0001");
    CHECK(JsonEscape("plain") == "plain");

    // The report result.
    {
        const auto r = ParseReportResult(
            "{\"schema\":1,\"requested_unix_ms\":1796352000123,\"ok\":true,\"id\":\"R-0A1B2C3D\","
            "\"message\":\"sent\"}");
        CHECK(r && r->ok && r->requested_unix_ms == 1796352000123 && r->id == "R-0A1B2C3D" &&
              r->message == "sent");
        CHECK(r && FormatReportStatus(*r) == "Report sent: R-0A1B2C3D");
    }
    {
        const auto r = ParseReportResult(
            " {\n \"schema\" : 1 , \"requested_unix_ms\" : 9 , \"ok\" : false , \"id\" : \"\" , "
            "\"message\" : \"Say \\\"no\\\" \\u00e9\\n\" }\n");
        CHECK(r && !r->ok && r->requested_unix_ms == 9 && r->id.empty() &&
              r->message == "Say \"no\" ? ");
        CHECK(r && FormatReportStatus(*r) == "Report not sent: Say \"no\" ? ");
    }
    // Unknown keys are ignored; id and message are optional; a BOM is tolerated.
    CHECK(ParseReportResult("\xEF\xBB\xBF{\"extra\":null,\"schema\":1,\"requested_unix_ms\":3,"
                            "\"ok\":true}")
              .has_value());
    {
        const auto r = ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3,\"ok\":false}");
        CHECK(r && FormatReportStatus(*r) == "Report not sent: unknown reason");
    }
    // Partial, empty or wrong files give nothing, so the caller keeps waiting.
    CHECK(!ParseReportResult(""));
    CHECK(!ParseReportResult("{}"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3,\"ok\":tr"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3,\"ok\":true"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3,\"ok\":true,\"id\":\"R-0"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3"));
    CHECK(!ParseReportResult("{\"schema\":2,\"requested_unix_ms\":3,\"ok\":true}"));
    CHECK(!ParseReportResult("{\"requested_unix_ms\":3,\"ok\":true}"));
    CHECK(!ParseReportResult("{\"schema\":1,\"ok\":true}"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3}"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3,\"ok\":null}"));
    CHECK(!ParseReportResult("{\"schema\":1,\"requested_unix_ms\":3.5,\"ok\":true}"));
    CHECK(!ParseReportResult(
        "{\"schema\":1,\"requested_unix_ms\":99999999999999999999,\"ok\":true}"));
    CHECK(!ParseReportResult("[1,2]"));
    CHECK(!ParseReportResult("not json"));
    // Matching: the same timestamp, or 0 (the launcher could not read it); anything else is older.
    {
        const auto same = ParseReportResult("{\"schema\":1,\"requested_unix_ms\":42,\"ok\":true}");
        const auto zero = ParseReportResult(
            "{\"schema\":1,\"requested_unix_ms\":0,\"ok\":false,\"id\":\"\",\"message\":\"a report "
            "was sent less than a minute ago\"}");
        CHECK(same && ReportResultMatches(*same, 42) && !ReportResultMatches(*same, 43));
        CHECK(zero && zero->requested_unix_ms == 0 && ReportResultMatches(*zero, 42));
        CHECK(zero && FormatReportStatus(*zero) ==
                          "Report not sent: a report was sent less than a minute ago");
    }
    // A long message is cut for the panel.
    {
        const auto r = ParseReportResult("{\"schema\":1,\"requested_unix_ms\":1,\"ok\":false,"
                                         "\"message\":\"" +
                                         std::string(500, 'm') + "\"}");
        CHECK(r && r->message.size() == MaxResultMessageChars);
    }

    std::cout << "D1 tester: " << checks << " checks, " << failures
              << " failed: " << (failures == 0 ? "PASS" : "FAIL") << "\n";
    return failures == 0 ? 0 : 1;
}
