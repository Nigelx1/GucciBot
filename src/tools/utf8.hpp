#pragma once

// GucciBot (2026-11-29): whether a string is UTF-8, and cutting one short
// without splitting a character. Standard library only, so the offline tests
// check it (tools/run_fwio_tests.cpp).
//
// A file name the mod gets as text is made into a path from UTF-8
// (std::filesystem::path of a std::u8string). On Windows that path converts
// the text with MultiByteToWideChar and MB_ERR_INVALID_CHARS, and throws
// std::system_error on anything that isn't UTF-8, which closes the game where
// nothing catches it. JSON can carry such text: matjson writes the escape for
// a lone low surrogate (backslash, u, DC00) as the bytes ED B0 80, and passes
// on any byte of a file as it is. So text from a player's file is checked with
// valid() before it can become a path. (Share my windows' files had this
// check first, in share_bundle.cpp; it moved here.)

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace gucci::utf8 {

    // Strict UTF-8: no overlong forms, no surrogates (U+D800 to U+DFFF),
    // nothing past U+10FFFF, no cut-off character. What Windows converts.
    inline bool valid(std::string_view s) {
        std::size_t i = 0;
        while (i < s.size()) {
            unsigned char const c = static_cast<unsigned char>(s[i]);
            std::size_t const n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
            if (n == 0 || i + n > s.size())
                return false;
            std::uint32_t cp = n == 1 ? c : n == 2 ? (c & 0x1F) : n == 3 ? (c & 0x0F) : (c & 0x07);
            for (std::size_t k = 1; k < n; ++k) {
                unsigned char const d = static_cast<unsigned char>(s[i + k]);
                if ((d & 0xC0) != 0x80)
                    return false;
                cp = cp << 6 | (d & 0x3F);
            }
            // Overlong forms, surrogates and past U+10FFFF aren't UTF-8.
            if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) || cp > 0x10FFFF ||
                (cp >= 0xD800 && cp <= 0xDFFF))
                return false;
            i += n;
        }
        return true;
    }

    // s cut to at most `bytes` bytes, at the start of a character, so cutting
    // valid UTF-8 leaves valid UTF-8.
    inline void cut(std::string& s, std::size_t bytes) {
        if (s.size() <= bytes)
            return;
        std::size_t end = bytes;
        while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80)
            --end;
        s.resize(end);
    }

} // namespace gucci::utf8
