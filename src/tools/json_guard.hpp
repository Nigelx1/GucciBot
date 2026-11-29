#pragma once

// GucciBot (2026-11-29): a check a JSON text passes before matjson (Geode's
// JSON library) parses it, for every text a player can hand the mod (a pasted
// or imported settings text, a band pack, a theme, a preset, a shared macro's
// Calculate results). An independent review of the settings import found two
// kinds of text that end the game inside matjson 3.3.1's parser:
//
// - Nesting. It reads each [ or { by calling itself, with no limit, so 100 KB
//   of [ runs out of stack (every platform).
// - A decimal outside a double's range (1e999, 1e-999). Where the standard
//   library has no std::from_chars for double (Android, macOS and iOS: libc++),
//   matjson reads decimals with std::stod inside a noexcept function. stod
//   throws on such a number and the game terminates. Windows reads them with
//   std::from_chars, which reports them, and matjson says it isn't JSON.
//
// check() reads the text once, front to back, without recursion. It follows
// strings and escapes and reads numbers the way matjson does, as far as
// matjson would get, and refuses only those two, plus, where stod reads
// decimals, one too long to read quickly, and a text with more values than a
// phone has memory for (a second review: matjson takes about 100 bytes a
// value, so a band pack zip of about 32 KB, whose list of 16 million zeros
// unpacks to 32 MB, would take gigabytes). Everything else is left for
// matjson to accept or refuse as before. Standard library only, so the
// offline tests check it (tools/run_jsonguard_tests.cpp); json_parse.hpp puts
// it in front of matjson::parse.

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace gucci::jsonguard {

    // Deeper than this is refused. The deepest text the mod reads is a few
    // levels (a settings text is 4: the text, its settings, the bands, a band).
    inline constexpr int kMaxDepth = 64;

    // Whether matjson reads decimals with std::stod here: everywhere but
    // Windows (see above).
#if defined(_WIN32)
    inline constexpr bool kStodDecimals = false;
#else
    inline constexpr bool kStodDecimals = true;
#endif

    // Where stod reads decimals, a longer one is refused. JSON writers write a
    // double in about 25 characters (a "%f" one in at most 316), while the C
    // library's strtod on Android and Apple turns every digit of a long decimal
    // into one big number, which is slow.
    inline constexpr std::size_t kMaxDecimal = 400;

    // More values than this is refused: matjson takes 107 MB for this many (on
    // Windows). The biggest real file checked, the 432 KB .fwac of an extreme
    // demon, has about 16,000. Counted as every [, { and , outside a string:
    // each value after a text's first one comes after one of those, so
    // matjson never makes more values than the count plus one. A macro's
    // Calculate results (.fwac) can pass it for real, so they're read with
    // sized() instead.
    inline constexpr std::size_t kMaxValues = std::size_t{1} << 20;

    // sized()'s limit: one value for every this many bytes of the text.
    inline constexpr std::size_t kBytesPerValue = 8;

    struct Options {
        int maxDepth = kMaxDepth;
        bool stodDecimals = kStodDecimals;
        std::size_t maxValues = kMaxValues;
    };

    // The options for a text that can be big for real: a macro's Calculate
    // results (.fwac), about 41 values and 1,070 bytes a mark, so a long
    // macro's own file passes kMaxValues at about 25,600 marks, 28 MB (found
    // by two independent reviews: the file was refused and the next Save
    // deleted it). Its limit grows with the text, one value for every
    // kBytesPerValue bytes, never under kMaxValues. The mod writes a .fwac at
    // about 26 bytes a value (16 without the spaces), so a real one passes,
    // while a list of zeros (2 bytes a value) still doesn't. matjson's tree
    // then takes at most 107 MB or about 13 times the text, whichever is
    // more (the text is read whole first).
    inline Options sized(std::size_t textSize) {
        Options o;
        o.maxValues = textSize / kBytesPerValue > kMaxValues ? textSize / kBytesPerValue : kMaxValues;
        return o;
    }

    namespace detail {
        inline bool digit(char c) {
            return c >= '0' && c <= '9';
        }

        // What libc++'s std::stod does with a number: strtod with errno at 0
        // first, then out_of_range on ERANGE and invalid_argument when nothing
        // was read. true: it would throw. token is at most kMaxDecimal long.
        inline bool stodThrows(std::string_view token) {
            char buf[kMaxDecimal + 1];
            std::memcpy(buf, token.data(), token.size());
            buf[token.size()] = '\0';
            int const saved = errno;
            errno = 0;
            char* end = nullptr;
            (void)std::strtod(buf, &end);
            bool const range = errno == ERANGE;
            errno = saved;
            return range || end == buf;
        }
    } // namespace detail

    // "" when matjson can be handed the text, otherwise why not, in a few
    // words ("it's nested too deep").
    inline std::string_view check(std::string_view text, Options const& opts = {}) {
        std::size_t const n = text.size();
        char const* const t = text.data();
        int depth = 0;
        std::size_t values = 0;
        std::size_t i = 0;
        while (i < n) {
            char const c = t[i];
            if (c == '"') {
                // A string, to the next quote that isn't escaped. A \u's four
                // hex digits are never a quote or a backslash in a string
                // matjson reads (it stops at the first bad one).
                ++i;
                while (i < n) {
                    char const s = t[i++];
                    if (s == '\\') {
                        if (i < n)
                            ++i;
                    } else if (s == '"') {
                        break;
                    }
                }
                continue;
            }
            if (c == '[' || c == '{') {
                if (++depth > opts.maxDepth)
                    return "it's nested too deep";
                if (++values > opts.maxValues)
                    return "it has too many values in it";
                ++i;
                continue;
            }
            if (c == ',') {
                if (++values > opts.maxValues)
                    return "it has too many values in it";
                ++i;
                continue;
            }
            if (c == ']' || c == '}') {
                if (depth > 0)
                    --depth;
                ++i;
                continue;
            }
            if (c == '-' || detail::digit(c)) {
                // A number, token by token as matjson's parseNumber reads it:
                // -? (0 | digits) (. digits)? ([eE] [+-]? digits)?. One it
                // stops short of (no digits where it needs some) is an error
                // there, before any stod.
                std::size_t const from = i;
                bool complete = true, decimal = false;
                if (t[i] == '-')
                    ++i;
                if (i < n && t[i] == '0') {
                    ++i;
                } else if (i < n && detail::digit(t[i])) {
                    while (i < n && detail::digit(t[i]))
                        ++i;
                } else {
                    complete = false;
                }
                if (complete && i < n && t[i] == '.') {
                    decimal = true;
                    ++i;
                    if (i < n && detail::digit(t[i])) {
                        while (i < n && detail::digit(t[i]))
                            ++i;
                    } else {
                        complete = false;
                    }
                }
                if (complete && i < n && (t[i] == 'e' || t[i] == 'E')) {
                    decimal = true;
                    ++i;
                    if (i < n && (t[i] == '+' || t[i] == '-'))
                        ++i;
                    if (i < n && detail::digit(t[i])) {
                        while (i < n && detail::digit(t[i]))
                            ++i;
                    } else {
                        complete = false;
                    }
                }
                if (complete && decimal && opts.stodDecimals) {
                    std::string_view const token = text.substr(from, i - from);
                    if (token.size() > kMaxDecimal)
                        return "a number in it is too long";
                    if (detail::stodThrows(token))
                        return "a number in it is out of range";
                }
                continue;
            }
            ++i;
        }
        return {};
    }

} // namespace gucci::jsonguard
