#pragma once

// GucciBot (2026-11-29): matjson::parse for a text a player can hand the mod,
// after jsonguard::check (json_guard.hpp says why). A text check refuses comes
// back as matjson's own error for a text with nothing in it, so a caller
// handles it as it handles any bad JSON, and a good text parses as before.
// Only matjson::parse(string_view) is used, which matjson 3 (Geode 5) and
// matjson 4 (Geode 6) both have.

#include "tools/json_guard.hpp"

#include <matjson.hpp>

#include <string_view>

namespace gucci::jsonguard {

    using Parsed = decltype(matjson::parse(std::string_view()));

    // opts: the check's limits (a .fwac's are sized(), json_guard.hpp).
    inline Parsed parse(std::string_view text, Options const& opts = {}) {
        if (!check(text, opts).empty())
            return matjson::parse(std::string_view());
        return matjson::parse(text);
    }

} // namespace gucci::jsonguard
