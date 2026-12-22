#pragma once

#include "core/bot_switch.hpp"
#include "core/mcp_only.hpp"
#include "core/platform.hpp"
#include "core/standdown.hpp"

#include <Geode/Geode.hpp>
#if GB_RAW_SITES
#include <safetyhook.hpp>
#endif
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <deque>
#include <string>
#include <vector>

namespace gucci {

    // The self-check reads these on every platform; off Windows they stay 0
    // (core/platform.hpp: no midhooks or patches there).
    inline int g_midhookAttempts = 0;
    inline int g_midhookFailures = 0;
    inline int g_patchAttempts = 0;
    inline int g_patchFailures = 0;
    // Placed earlier but would not go back in at the last switch-on
    // (setEngineCodeIn below); counted again each time the switch goes on.
    inline int g_midhooksNotBackIn = 0;
    inline int g_patchesNotBackIn = 0;

#if GB_RAW_SITES
    // Every midhook and byte patch GucciBot asks for is written down here,
    // whether or not it went in, so the master switch (core/bot_switch.hpp)
    // can take them all out and put them back. A deque, not a vector: a
    // placed MidHook is never moved once it is live.
    //
    // Launched with the switch saved off, nothing is placed at all -- the
    // site is only recorded, and the first time the switch goes on places it.
    // Standing down for another bot, a site is not even recorded: nothing of
    // GucciBot's goes into the game's code that launch (core/standdown.hpp).
    struct MidhookSite {
        uintptr_t address = 0;
        std::string name;
        safetyhook::MidHookFn fn = nullptr;
        safetyhook::MidHook hook;  // empty until placed
    };
    struct PatchSite {
        uintptr_t address = 0;
        std::vector<uint8_t> bytes;
        std::string name;
        geode::Patch* patch = nullptr;  // null until placed
    };

    // Function-local statics: the $execute blocks that fill these run during
    // static initialisation, in whatever order the linker picked.
    inline std::deque<MidhookSite>& midhookSites() {
        static std::deque<MidhookSite> s;
        return s;
    }
    inline std::deque<PatchSite>& patchSites() {
        static std::deque<PatchSite> s;
        return s;
    }

    // The switch as it was saved. Readable this early: Geode loads a mod's
    // saved values before it loads the mod's binary. An MCP-only test launch
    // (core/mcp_only.hpp) places nothing either, and nothing can put it in.
    inline bool engineCodeWantedAtLaunch() {
        if (mcponly::launch())
            return false;
        return geode::Mod::get()->getSavedValue<bool>(botswitch::kSaveKey, true);
    }

    inline bool placeMidhook(MidhookSite& site) {
        ++g_midhookAttempts;
        site.hook = safetyhook::create_mid(reinterpret_cast<void*>(site.address), site.fn);
        if (!site.hook) {
            ++g_midhookFailures;
            geode::log::error("[GucciBot] Failed to install midhook '{}'", site.name);
            return false;
        }
        geode::log::info("[GucciBot] Installed midhook '{}'", site.name);
        return true;
    }

    inline bool placePatch(PatchSite& site) {
        ++g_patchAttempts;
        auto res = geode::Mod::get()->patch(reinterpret_cast<void*>(site.address), site.bytes);
        if (res.isErr()) {
            ++g_patchFailures;
            geode::log::error("[GucciBot] Failed to apply patch '{}': {}", site.name, res.unwrapErr());
            return false;
        }
        site.patch = res.unwrap();
        return true;
    }

    inline bool util_midhook(uintptr_t address, const std::string& name, safetyhook::MidHookFn fn) {
        // Silicate places these same midhooks; two on one instruction crash
        // the game. Standing down, none go in (core/standdown.hpp).
        if (auto const* bot = standDownBot()) {
            geode::log::warn("[GucciBot] Skipped midhook '{}': {} is enabled", name, bot->name);
            return false;
        }
        auto& site = midhookSites().emplace_back();
        site.address = address;
        site.name = name;
        site.fn = fn;
        if (!engineCodeWantedAtLaunch()) {
            geode::log::info("[GucciBot] Midhook '{}' waits: GucciBot is switched off", name);
            return false;
        }
        return placeMidhook(site);
    }

    // A byte patch, the same way: placed now, or held back while the switch
    // is off (the caller has already checked standDownBot()).
    inline bool util_patch(uintptr_t address, std::vector<uint8_t> bytes, const std::string& name) {
        auto& site = patchSites().emplace_back();
        site.address = address;
        site.bytes = std::move(bytes);
        site.name = name;
        if (!engineCodeWantedAtLaunch())
            return false;
        return placePatch(site);
    }

#if GB_GD2091_SITES  // only the GD 2.2091 build places guarded sites
    // Silicate 1.1.2's guard for its GD 2.2091 sites (util/patch.hpp,
    // expectBytes; GPL-3, credit peony): a site is touched only if GD's code
    // there is exactly what was found when the address was taken, so a GD
    // version or an address that's off is logged and left alone instead of
    // being overwritten. A mismatch counts as a failed attempt, so the launch
    // self-check (Settings > Diagnostics) shows it.
    inline bool util_expect_bytes(uintptr_t address, std::initializer_list<uint8_t> expect, char const* name,
                                  bool isPatch) {
        if (std::memcmp(reinterpret_cast<void const*>(address), expect.begin(), expect.size()) == 0)
            return true;
        ++(isPatch ? g_patchAttempts : g_midhookAttempts);
        ++(isPatch ? g_patchFailures : g_midhookFailures);
        geode::log::error("[GucciBot] Left '{}' alone: GD's code at {:#x} isn't what it should be "
                          "(another GD version, or the address is wrong)",
                          name, address - geode::base::get());
        return false;
    }

    // A byte patch whose original bytes are checked first; `write` empty
    // means NOP them all. Registered with the master switch like util_patch.
    inline bool util_guarded_patch(uintptr_t address, std::initializer_list<uint8_t> expect,
                                   std::initializer_list<uint8_t> write, char const* name) {
        if (!util_expect_bytes(address, expect, name, true))
            return false;
        std::vector<uint8_t> bytes = write.size() ? std::vector<uint8_t>(write)
                                                  : std::vector<uint8_t>(expect.size(), 0x90);
        return util_patch(address, std::move(bytes), name);
    }

    // The same, for a patch whose bytes are made at launch (one that holds an
    // address: the tick loop's step count, core/tick2209.hpp).
    inline bool util_guarded_patch(uintptr_t address, std::initializer_list<uint8_t> expect,
                                   std::vector<uint8_t> write, char const* name) {
        if (!util_expect_bytes(address, expect, name, true))
            return false;
        return util_patch(address, std::move(write), name);
    }

    // The patch site util_patch registered at `address`, or null (its bytes
    // didn't match, so it never was). Sites live in a deque: the pointer stays
    // good.
    inline PatchSite const* patchSiteAt(uintptr_t address) {
        for (auto const& site : patchSites())
            if (site.address == address)
                return &site;
        return nullptr;
    }

    // A midhook whose spot is checked first.
    inline bool util_guarded_midhook(uintptr_t address, std::initializer_list<uint8_t> expect, char const* name,
                                     safetyhook::MidHookFn fn) {
        if (standDownBot())
            return util_midhook(address, name, fn);  // logs the skip
        if (!util_expect_bytes(address, expect, name, false))
            return false;
        return util_midhook(address, name, fn);
    }

    // Whether the midhook of this name is in GD's code right now (placed and
    // not taken out by the master switch). A stand-in hook that does the same
    // job by other means asks this so the two never both act
    // (hooks/portable_teleport.cpp on GD 2.2091).
    inline bool midhookLive(char const* name) {
        for (auto& site : midhookSites())
            if (site.name == name)
                return site.hook && site.hook.enabled();
        return false;
    }

#endif // GB_GD2091_SITES

    // The master switch's half of this file: every midhook and patch out
    // (`in` false) or back in. Out goes midhooks first, then patches; in, the
    // reverse. Called from the ImGui draw, where nothing that runs through
    // these addresses (GJBaseGameLayer::update and below) is on the stack.
    inline void setEngineCodeIn(bool in) {
        if (in && mcponly::launch())
            return;  // an MCP-only test launch: nothing goes in (core/mcp_only.hpp)
        if (in) {
            g_midhooksNotBackIn = 0;
            g_patchesNotBackIn = 0;
            for (auto& site : patchSites()) {
                if (!site.patch) {
                    placePatch(site);
                } else if (!site.patch->isEnabled()) {
                    if (auto res = site.patch->enable(); res.isErr()) {
                        ++g_patchesNotBackIn;
                        geode::log::error("[GucciBot] Patch '{}' would not go back in: {}", site.name,
                                          res.unwrapErr());
                    }
                }
            }
            for (auto& site : midhookSites()) {
                if (!site.hook) {
                    placeMidhook(site);
                } else if (!site.hook.enabled()) {
                    if (!site.hook.enable()) {
                        ++g_midhooksNotBackIn;
                        geode::log::error("[GucciBot] Midhook '{}' would not go back in", site.name);
                    }
                }
            }
            return;
        }
        for (auto& site : midhookSites()) {
            if (site.hook && site.hook.enabled() && !site.hook.disable())
                geode::log::error("[GucciBot] Midhook '{}' would not come out", site.name);
        }
        for (auto& site : patchSites()) {
            if (site.patch && site.patch->isEnabled()) {
                if (auto res = site.patch->disable(); res.isErr())
                    geode::log::error("[GucciBot] Patch '{}' would not come out: {}", site.name, res.unwrapErr());
            }
        }
    }
#endif

} // namespace gucci
