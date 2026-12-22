#pragma once

// GucciBot (2026-12-22): a path as text, and text as a path: both UTF-8, on
// every platform, and neither throws. The one pair for every name that
// becomes a file and every file that becomes a name (a macro's above all).
//
// Not std::filesystem's own way: on Windows a path made from a std::string,
// and path::string(), go through the PC's ANSI code page. The menu's text is
// UTF-8, so a macro with an accent, or in Cyrillic or Japanese, was saved
// under a garbled name, and path::string() throws for letters that code page
// doesn't have (Japanese on an English PC), which closes the game where
// nothing catches it. tools/macro_names.hpp puts the files saved garbled
// right.
//
// Text that isn't UTF-8 doesn't throw either: each bad byte becomes U+FFFD,
// so the path names a file that isn't there. Off Windows a path is the text's
// own bytes, both ways.
//
// Standard library only: the offline tests use it (run_macronames_tests.cpp).

#include "tools/utf8.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace gucci {

#if defined(_WIN32)
    namespace detail {

        inline void appendUtf8(std::string& out, std::uint32_t cp) {
            if (cp < 0x80) {
                out += static_cast<char>(cp);
            } else if (cp < 0x800) {
                out += static_cast<char>(0xC0 | cp >> 6);
                out += static_cast<char>(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out += static_cast<char>(0xE0 | cp >> 12);
                out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | cp >> 18);
                out += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
                out += static_cast<char>(0x80 | (cp >> 6 & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
        }

        // UTF-16 to UTF-8. Half a pair on its own, which a file's name can
        // hold, isn't a character: U+FFFD.
        inline std::string narrow(std::wstring_view w) {
            std::string out;
            out.reserve(w.size());
            for (std::size_t i = 0; i < w.size(); ++i) {
                std::uint32_t cp = w[i];
                if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < w.size() && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000)
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<std::uint32_t>(w[++i]) - 0xDC00);
                else if (cp >= 0xD800 && cp < 0xE000)
                    cp = 0xFFFD;
                appendUtf8(out, cp);
            }
            return out;
        }

        // UTF-8 to UTF-16. A byte that isn't UTF-8 becomes U+FFFD.
        inline std::wstring widen(std::string_view s) {
            std::wstring out;
            out.reserve(s.size());
            for (std::size_t i = 0; i < s.size();) {
                std::uint32_t cp = 0;
                std::size_t const n = utf8::decode(s, i, cp);
                if (n == 0)
                    cp = 0xFFFD;
                i += n == 0 ? 1 : n;
                if (cp >= 0x10000) {
                    out += static_cast<wchar_t>(0xD800 + ((cp - 0x10000) >> 10));
                    out += static_cast<wchar_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
                } else {
                    out += static_cast<wchar_t>(cp);
                }
            }
            return out;
        }

    } // namespace detail
#endif

    // A path (or a part of one: p.stem(), p.filename()...) as UTF-8 text.
    inline std::string pathToString(std::filesystem::path const& path) {
#if defined(_WIN32)
        return detail::narrow(path.native());
#else
        return path.string();
#endif
    }

    // A name, or a whole path, given as UTF-8 text.
    inline std::filesystem::path pathFromUtf8(std::string_view text) {
#if defined(_WIN32)
        return std::filesystem::path(detail::widen(text));
#else
        return std::filesystem::path(std::string(text));
#endif
    }

} // namespace gucci
