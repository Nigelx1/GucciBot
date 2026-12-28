#pragma once

// What GucciBot tells Discord's desktop app, as text. Pure, so
// tools/run_discord_tests.cpp checks it without a game. The other half, the
// line to the app itself, is discord_status.cpp.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace gucci::discord {

    struct Doing {
        std::string what;  // "Recording a macro"
        std::string level; // the level's name, or nothing
        int64_t since = 0; // unix seconds, for "12:34 elapsed"
        bool operator==(Doing const&) const = default;
    };

    // A JSON string. Discord takes 128 bytes of one line, so a longer name is
    // cut, never in the middle of a letter.
    inline std::string jsonText(std::string_view s, size_t most = 128) {
        if (s.size() > most) {
            while (most > 0 && (static_cast<unsigned char>(s[most]) & 0xC0) == 0x80)
                --most;
            s = s.substr(0, most);
        }
        std::string out = "\"";
        for (char const c : s) {
            if (c == '"' || c == '\\') {
                out += '\\';
                out += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char text[8];
                std::snprintf(text, sizeof text, "\\u%04x", static_cast<unsigned>(c));
                out += text;
            } else {
                out += c;
            }
        }
        return out + '"';
    }

    // The first thing to say: which application this is.
    inline std::string hello(std::string_view application) {
        return "{\"v\":1,\"client_id\":" + jsonText(application) + "}";
    }

    // `doing` on the profile; nullptr takes it off again. `number` only has to
    // be another one each time.
    inline std::string activity(Doing const* doing, uint32_t process, uint32_t number) {
        std::string out = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(process);
        if (doing) {
            out += ",\"activity\":{\"details\":" + jsonText(doing->what);
            // One letter alone is refused.
            if (!doing->level.empty())
                out += ",\"state\":" +
                       jsonText(doing->level.size() < 2 ? "Level " + doing->level : doing->level);
            if (doing->since > 0)
                out += ",\"timestamps\":{\"start\":" + std::to_string(doing->since) + "}";
            out += ",\"assets\":{\"large_image\":\"https://guccibot.net/"
                   "icon-512.png\",\"large_text\":\"GucciBot\"}}";
        }
        return out + "},\"nonce\":\"" + std::to_string(number) + "\"}";
    }

    // Eight bytes in front of every message: its kind and its length, lowest
    // byte first. 0 says hello, 1 is everything after that.
    inline std::string frame(uint32_t kind, std::string_view body) {
        std::string out;
        out.reserve(8 + body.size());
        for (uint32_t const v : {kind, static_cast<uint32_t>(body.size())})
            for (int i = 0; i < 4; ++i)
                out += static_cast<char>(v >> (8 * i) & 0xFF);
        return out.append(body);
    }

} // namespace gucci::discord
