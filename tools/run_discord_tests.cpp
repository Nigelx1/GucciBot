// The Discord status' words and envelopes (src/core/discord_say.hpp).

#include "core/discord_say.hpp"

#include <cstdio>

using namespace gucci::discord;

static int g_failed = 0;
static void check(bool ok, char const* what) {
    if (!ok)
        ++g_failed;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

int main() {
    check(jsonText("Stereo Madness") == "\"Stereo Madness\"", "a plain name");
    check(jsonText("a\"b\\c\n") == "\"a\\\"b\\\\c\\u000a\"", "quotes, backslashes and line breaks");
    check(jsonText(std::string(300, 'x')).size() == 130, "a long name is cut to 128");
    // 127 letters and one of two bytes: it doesn't fit whole, so it goes.
    check(jsonText(std::string(127, 'x') + "\xC3\xA9").size() == 129,
          "never cut in the middle of a letter");
    check(jsonText(std::string(126, 'x') + "\xC3\xA9") ==
              "\"" + std::string(126, 'x') + "\xC3\xA9\"",
          "one that just fits stays");

    check(hello("123") == "{\"v\":1,\"client_id\":\"123\"}", "hello");
    Doing doing{"Recording a macro", "Bloodbath", 1000};
    check(
        activity(&doing, 7, 3) ==
            "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":7,\"activity\":{\"details\":\"Recording a "
            "macro\","
            "\"state\":\"Bloodbath\",\"timestamps\":{\"start\":1000},\"assets\":{\"large_image\":"
            "\"https://guccibot.net/icon-512.png\",\"large_text\":\"GucciBot\"}}},\"nonce\":\"3\"}",
        "all of it");
    doing.level = "X";
    check(activity(&doing, 7, 3).find("\"state\":\"Level X\"") != std::string::npos,
          "a name of one letter");
    doing.level.clear();
    check(activity(&doing, 7, 3).find("state") == std::string::npos, "no level, no line for it");
    check(activity(nullptr, 7, 4) ==
              "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":7},\"nonce\":\"4\"}",
          "taken off");

    std::string const f = frame(1, std::string(258, 'a'));
    check(f.size() == 266 && f.substr(0, 8) == std::string("\1\0\0\0\2\1\0\0", 8),
          "kind and length, lowest byte first");

    std::printf(g_failed ? "%d failed\n" : "ALL TESTS PASSED\n", g_failed);
    return g_failed ? 1 : 0;
}
