// A check's result line (README, "Checks"; checks/grammar.md, "Results"): whatever text the sketch puts into seen (a
// long log line, control characters, characters of several bytes, bytes that aren't UTF-8), each result is valid JSON
// in UTF-8, at most 2,048 bytes, and seen keeps at most 256 characters, cut between characters with an ellipsis.
#include "CheckRun.h"

#include <ArduinoJson.h>

#include <stdio.h>

#include <string>
#include <vector>

namespace
{
int failures = 0;

void require(bool condition, const std::string &what)
{
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

// The number of UTF-8 characters in text, or -1 when it isn't well-formed UTF-8.
long characters(const std::string &text)
{
    long count = 0;
    for (size_t i = 0U; i < text.size(); ++count)
    {
        const unsigned char c = (unsigned char)text[i];
        size_t length = c < 0x80U ? 1U : c >= 0xC2U && c <= 0xDFU ? 2U : c >= 0xE0U && c <= 0xEFU ? 3U : c >= 0xF0U && c <= 0xF4U ? 4U : 0U;
        if (length == 0U || i + length > text.size()) return -1;
        for (size_t k = 1U; k < length; ++k)
            if (((unsigned char)text[i + k] & 0xC0U) != 0x80U) return -1;
        const unsigned char second = length > 1U ? (unsigned char)text[i + 1U] : 0x80U;
        if ((c == 0xE0U && second < 0xA0U) || (c == 0xEDU && second > 0x9FU) || (c == 0xF0U && second < 0x90U) ||
            (c == 0xF4U && second > 0x8FU))
            return -1;
        i += length;
    }
    return count;
}

const char Ellipsis[] = "\xE2\x80\xA6";

struct Case
{
    std::vector<std::string> records;
    std::vector<std::string> seen;
};

// Every record the run emitted: within the limit, valid UTF-8 and valid JSON; the result's seen as decoded.
void inspect(Case &result, const std::string &what)
{
    for (const std::string &record : result.records)
    {
        require(record.size() <= 2048U, what + ": a record of " + std::to_string(record.size()) + " bytes");
        require(characters(record) >= 0, what + ": a record that isn't UTF-8");
        DynamicJsonDocument document(8192);
        require(!deserializeJson(document, record), what + ": a record that isn't JSON: " + record.substr(0, 80));
        if (document.containsKey("seen")) result.seen.push_back(document["seen"].as<std::string>());
    }
}

Case stopWith(const std::string &seen)
{
    Case result;
    nivalo_check::Hooks hooks;
    hooks.emit = [&result](const std::string &line) { result.records.push_back(line); };
    const nivalo_check::File file = nivalo_check::parse("checks 1\nwithin 2s pin 4 is high\nwithin 2s note is \"ok\"\n");
    require(file.ok, "the checks file parses");
    nivalo_check::Run run(file, hooks);
    run.begin();
    run.stop("notChecked", seen, 0U);
    return result;
}

std::string repeat(const std::string &piece, size_t times)
{
    std::string text;
    for (size_t i = 0U; i < times; ++i) text += piece;
    return text;
}
} // namespace

int main()
{
    // A long log line: 255 characters, then the ellipsis.
    Case log = stopWith(repeat("x", 5000U));
    inspect(log, "a long line");
    require(log.seen.size() == 2U, "two results with seen");
    for (const std::string &seen : log.seen)
        require(seen == repeat("x", 255U) + Ellipsis, "a long line is 255 characters and an ellipsis");

    // Control characters, six bytes each in JSON.
    Case control = stopWith(repeat("\x01", 5000U));
    inspect(control, "control characters");
    for (const std::string &seen : control.seen)
        require(seen == repeat("\x01", 255U) + Ellipsis, "control characters are cut at 255 and an ellipsis");

    // Characters of three and four bytes: cut between characters.
    Case wide = stopWith(repeat("\xE2\x82\xAC", 300U) + repeat("\xF0\x9F\x99\x82", 10U));
    inspect(wide, "wide characters");
    for (const std::string &seen : wide.seen)
        require(characters(seen) == 256 && seen == repeat("\xE2\x82\xAC", 255U) + Ellipsis, "wide characters are cut whole");

    // Exactly 256 characters stay as they are; bytes outside a character become U+FFFD.
    Case exact = stopWith(repeat("y", 256U));
    inspect(exact, "256 characters");
    for (const std::string &seen : exact.seen) require(seen == repeat("y", 256U), "256 characters are kept whole");
    Case broken = stopWith(std::string("a\xC3") + "\xFF" + "\xED\xA0\x80" + "b");
    inspect(broken, "bytes that aren't UTF-8");
    for (const std::string &seen : broken.seen)
        require(seen == "a" + repeat("\xEF\xBF\xBD", 5U) + "b", "each byte outside a character is U+FFFD");

    // A reported text of control characters, as a failed value check describes it.
    Case reported;
    nivalo_check::Hooks hooks;
    hooks.emit = [&reported](const std::string &line) { reported.records.push_back(line); };
    const nivalo_check::File file = nivalo_check::parse("checks 1\nwithin 2s note is \"ok\"\n");
    nivalo_check::Run run(file, hooks);
    run.begin();
    nivalo_check::Reported value;
    value.kind = nivalo_check::Reported::Text;
    value.text = repeat("\x02\"", 3000U);
    run.report("note", value, 1000000U, 1000000U);
    run.quiet(2000000U);
    inspect(reported, "a reported text");
    require(reported.seen.size() == 1U && characters(reported.seen[0]) <= 256, "the value check's seen is cut");

    if (failures == 0) printf("check result lines: all within 2,048 bytes and valid JSON\n");
    return failures == 0 ? 0 : 1;
}
